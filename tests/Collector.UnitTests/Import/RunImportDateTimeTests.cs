using System.Text.Json.Nodes;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Import;
using MentorRecorder.Collector.Storage.Repositories;
using MentorRecorder.Collector.Contracts.Errors;
using static MentorRecorder.Collector.UnitTests.ImportPreviews;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Dates and times in imported records: dates at either end of the calendar, game times read in
/// the region the user picks, and timestamps that lack a calendar date.
/// </summary>
public sealed class RunImportDateTimeTests
{
    private static JsonObject Candidate(string entered) => new()
    {
        ["duty_name"] = "边界日期副本", ["entered_at_utc"] = entered, ["region"] = "CN",
    };

    // ---------------------------------------- dates at either end of the calendar ----

    [Theory]
    [InlineData("0001-01-01T00:00:00.000Z")]
    [InlineData("9999-12-31T23:59:59.999Z")]
    public void ExtremeDateDoesNotAbortPreviewOrCommitOfOtherRows(string entered)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(
            Candidate(entered), Candidate("2026-10-23T12:00:00.000Z")));
        var rows = preview["rows"]!.AsArray();
        Assert.Equal(2, rows.Count);
        Assert.All(rows, row => Assert.Equal("new", row!["status"]!.GetValue<string>()));
        Assert.Equal(entered, rows[0]!["run"]!["entered_at_utc"]!.GetValue<string>());

        var committed = service.Commit(preview["preview_id"]!.GetValue<string>(),
            new[] { 1, 2 }, true, Guid.NewGuid().ToString("D"));
        var ids = committed["run_ids"]!.AsArray();
        Assert.Equal(2, ids.Count);
        var repository = new RunRepository(fixture.Database);
        Assert.Contains(ids, id => repository.Get(id!.GetValue<string>())!.EnteredAtUtc == UtcTimestamp.Parse(entered));
    }

    [Theory]
    [InlineData("0001-01-01T00:00:00.000Z", "0001-01-01T00:00:00.000Z", true)]
    [InlineData("0001-01-01T00:00:00.000Z", "0001-01-01T00:01:00.000Z", true)]
    [InlineData("0001-01-01T00:00:00.000Z", "0001-01-01T00:01:00.001Z", false)]
    [InlineData("9999-12-31T23:59:59.999Z", "9999-12-31T23:59:59.999Z", true)]
    [InlineData("9999-12-31T23:59:59.999Z", "9999-12-31T23:58:59.999Z", true)]
    [InlineData("9999-12-31T23:59:59.999Z", "9999-12-31T23:58:59.998Z", false)]
    public void ExtremeDateKeepsTheInclusiveOneMinuteDuplicateWindow(string entered, string localTime, bool nearby)
    {
        using var fixture = new TestDatabase();
        var local = TestDatabase.Run() with
        {
            ContentId = null, TerritoryId = null, DutyName = "边界日期副本",
            EnteredAtUtc = UtcTimestamp.Parse(localTime), MatchedAtUtc = null, EndedAtUtc = null, DurationMs = null,
        };
        fixture.InsertRuns(local);
        var preview = new RunImportService(fixture.Database, fixture.Clock)
            .PreviewSource("ROWS", rows: new JsonArray(Candidate(entered)));
        var row = Row(preview);
        Assert.Equal(nearby ? "possible_duplicate" : "new", row["status"]!.GetValue<string>());
        Assert.Equal(nearby ? local.RunId : null, row["matching_run_id"]?.GetValue<string>());
    }

    [Fact]
    public void NearbyEntryLookupSearchesTheEntryTimeIndex()
    {
        using var fixture = new TestDatabase();
        using var command = fixture.Database.CreateCommand();
        command.CommandText = "EXPLAIN QUERY PLAN " + RunImportService.NearbyEntrySql;
        command.Parameters.AddWithValue("$from", "2026-09-10T00:00:00.000Z");
        command.Parameters.AddWithValue("$to", "2026-09-10T00:02:00.000Z");
        using var reader = command.ExecuteReader();
        var steps = new List<string>();
        while (reader.Read()) steps.Add(reader.GetString(3));
        Assert.Contains(steps, step => step.Contains("SEARCH r USING INDEX ix_runs_entered", StringComparison.Ordinal));
        Assert.DoesNotContain(steps, step => step.Contains("TEMP B-TREE", StringComparison.Ordinal));
    }

    [Fact]
    public void MillisecondEntryWindowsKeepInclusiveMinimaAndOriginalRowOrder()
    {
        using var fixture = new TestDatabase();
        var start = fixture.Clock.UtcNow;
        static string Id(int id) => $"00000000-0000-0000-0000-{id:D12}";
        MentorRun Stored(int id, int offset) => TestDatabase.Run(Id(id), enteredAt: start.AddMilliseconds(offset),
            contentId: null) with { Region = Region.Unknown, TerritoryId = 1037 };
        fixture.InsertRuns(Enumerable.Range(0, 192).Select(i => Stored(1000 + i, i - 60000)).ToArray());
        fixture.InsertRuns(Stored(1, 0) with { Region = Region.Tc }, Stored(2, 0) with { TerritoryId = 792 },
            Stored(3, 0) with { ContentId = 4 }, Stored(6, 60064), Stored(5, 60064), Stored(4, 60128), Stored(7, 300000));

        var offsets = Enumerable.Range(0, 192).Reverse().Concat(new[] { 120129, 300000 }).ToArray();
        var rows = new JsonArray(offsets.Select(offset => new JsonObject
        {
            ["region"] = "CN", ["content_id"] = 2, ["entered_at_utc"] = UtcTimestamp.ToText(start.AddMilliseconds(offset)),
        }).ToArray());
        var preview = new RunImportService(fixture.Database, fixture.Clock).PreviewSource("ROWS", rows: rows);
        for (var i = 0; i < offsets.Length; i++)
        {
            var expected = offsets[i] switch
            {
                < 64 => Id(1000 + offsets[i]), < 128 => Id(5), < 192 => Id(4),
                120129 => null, _ => Id(7),
            };
            Assert.Equal(expected, Row(preview, i)["matching_run_id"]?.GetValue<string>());
        }
    }

    [Theory]
    [InlineData(2, 3, 4)]
    [InlineData(3, 2, 4)]
    [InlineData(4, 3, 2)]
    public void NearbySuggestionsKeepTheFirstRunIdAcrossEntryClockAndSourceDay(int byEntry, int byClock, int byDay)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        const string entry = "2026-09-10T00:01:00.000Z";
        const string clock = "2026-09-10T00:30:00+08:00";
        static string Id(int id) => $"00000000-0000-0000-0000-{id:D12}";
        static JsonObject Record(int id, string? entered, string? source, int job = 19, string region = "CN") => new()
        {
            ["run_id"] = Id(id), ["region"] = region, ["content_id"] = 2, ["job_id"] = job,
            ["entered_at_utc"] = entered, ["source_recorded_at"] = source,
        };
        var history = service.PreviewSource("ROWS", rows: new JsonArray(
            Record(1, entry, clock, region: "TC"), Record(byDay, null, "2026.9.10"),
            Record(byClock, null, "2026-09-09T16:30:00Z", job: 21), Record(byEntry, entry, null)));
        Assert.Equal(4, CommitAll(service, history)["imported_count"]!.GetValue<int>());

        var preview = service.PreviewSource("ROWS", rows: new JsonArray(
            Record(5, entry, clock), Record(6, null, clock, job: 23), Record(7, null, "2026/9/10", job: 23)));
        Assert.Equal("possible_duplicate", Status(preview));
        Assert.Equal(Id(2), Row(preview)["matching_run_id"]!.GetValue<string>());
        Assert.Equal(Id(byClock), Row(preview, 1)["matching_run_id"]!.GetValue<string>());
        Assert.Equal("new", Status(preview, 2));
        Assert.Equal(3, CommitAll(service, preview)["imported_count"]!.GetValue<int>());
    }

    [Fact]
    public void DenseSourceDayKeepsRegionJobClockAndTerritoryMatchesIndependent()
    {
        using var fixture = new TestDatabase();
        const string date = "2026-09-10";
        const string clock = "2026-09-10T11:00:00.000Z";
        const string later = "2026-09-10T12:00:00.000Z";
        static string Id(int id) => $"00000000-0000-0000-0000-{id:D12}";
        MentorRun Stored(int id, int? job, Region region = Region.Unknown, int territory = 1037, string? time = null) =>
            TestDatabase.Run(Id(id), source: RunSource.Import, contentId: null, jobId: job) with
            {
                Region = region, TerritoryId = territory, DutyName = "历史副本别名",
                MatchedAtUtc = null, EnteredAtUtc = null, EndedAtUtc = null, DurationMs = null,
                ImportMetadata = new RunImportMetadata("ROWS", null, time ?? date, UtcTimestamp.ParseOrNull(time),
                    fixture.Clock.UtcNow, RunImportCandidateNormalizer.Hash(Id(id))),
            };
        fixture.InsertImported(Enumerable.Range(5, 128).Select(i => Stored(i, 19)).ToArray());
        fixture.InsertImported(Stored(4, null), Stored(3, 21), Stored(2, 19, time: clock),
            Stored(1, 19, Region.Tc), Stored(0, null, territory: 792));

        static JsonObject Incoming(int? job, string source = date, string region = "CN") => new()
        {
            ["content_id"] = 2, ["region"] = region, ["job_id"] = job, ["source_recorded_at"] = source,
        };
        var rows = new JsonArray(Enumerable.Range(0, 128).Select(_ => Incoming(19)).ToArray());
        rows.Add(Incoming(21));
        rows.Add(Incoming(23));
        rows.Add(Incoming(null, region: "UNKNOWN"));
        rows.Add(Incoming(null, later));
        rows.Add(Incoming(19, later));
        rows.Add(Incoming(23, clock));
        rows.Add(new JsonObject { ["duty_name"] = "历史副本别名", ["region"] = "CN", ["source_recorded_at"] = date });
        var preview = new RunImportService(fixture.Database, fixture.Clock).PreviewSource("ROWS", rows: rows);
        var expected = Enumerable.Repeat(2, 128).Concat(new[] { 3, 4, 1, 3, 4, 2, 0 }).Select(Id);
        Assert.Equal(expected, preview["rows"]!.AsArray().Select(row => row!["matching_run_id"]!.GetValue<string>()));
    }

    // --------------------------------------------- the region of local game times ----
    // Audit 2026-10-20 H2-4: game times written without a zone are read in the region the user picks. The
    // candidate keeps them as written, so choosing another region and checking again reads them again.

    [Fact]
    public void ChangingTheRegionRereadsLocalGameTimes()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var first = service.PreviewSource("PASTE", text: "副本\t进本时间\t结束时间\tmatched_at\n合成副本\t2026-10-10 20:00\t2026-10-10 20:30\t2026-10-10 19:59",
            timeZone: "+08:00", sourceName: "粘贴的表格");
        Assert.Equal("2026-10-10T12:00:00.000Z", Row(first)["run"]!["entered_at_utc"]!.GetValue<string>());
        var candidate = Row(first)["candidate"]!.DeepClone().AsObject();
        Assert.Equal("2026-10-10 20:00", candidate["entered_at_utc"]!.GetValue<string>());
        Assert.Equal("2026-10-10 20:30", candidate["ended_at_utc"]!.GetValue<string>());
        Assert.Equal("2026-10-10 19:59", candidate["matched_at_utc"]!.GetValue<string>());

        var rechecked = service.PreviewSource("PASTE", rows: new JsonArray(candidate), timeZone: "+09:00", sourceName: "粘贴的表格");
        var run = Row(rechecked)["run"]!;
        Assert.Equal("2026-10-10T11:00:00.000Z", run["entered_at_utc"]!.GetValue<string>());
        Assert.Equal("2026-10-10T11:30:00.000Z", run["ended_at_utc"]!.GetValue<string>());
        Assert.Equal("2026-10-10T10:59:00.000Z", run["matched_at_utc"]!.GetValue<string>());
        Assert.Equal(1_800_000, run["duration_ms"]!.GetValue<long>());
        Assert.Equal(candidate["source_key"]!.GetValue<string>(), Row(rechecked)["candidate"]!["source_key"]!.GetValue<string>());
    }

    /// <summary>
    /// Audit 2026-10-20 H2-7: a file the import will not read because it is not on a local disk is refused
    /// as an import request, about the file_path field and in import words, not as a failed export.
    /// </summary>
    [Theory]
    [InlineData(@"\\synthetic-server\share\personal-records.csv")]
    [InlineData(@"\\?\UNC\synthetic-server\share\personal-records.csv")]
    public void AFileOffTheLocalDiskIsRefusedInImportWords(string path)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var refusal = Assert.Throws<CollectorException>(() => service.PreviewSource("CSV", filePath: path));
        Assert.Equal(ErrorCodes.BadRequest, refusal.Code);
        Assert.Equal("file_path", refusal.Field);
        Assert.Equal("import.preview.path_not_local", refusal.Text?.Key);
        Assert.DoesNotContain("导出", refusal.Message, StringComparison.Ordinal);
    }

    [Fact]
    public void TimesWithTheirOwnOffsetIgnoreTheRegionAndStayCanonical()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var first = service.PreviewSource("ROWS", rows: new JsonArray(new JsonObject
        {
            ["duty_name"] = "合成副本", ["entered_at_utc"] = "2026-10-10T20:00:00+08:00",
        }), timeZone: "+08:00");
        var candidate = Row(first)["candidate"]!.DeepClone().AsObject();
        Assert.Equal("2026-10-10T12:00:00.000Z", candidate["entered_at_utc"]!.GetValue<string>());
        var rechecked = service.PreviewSource("ROWS", rows: new JsonArray(candidate), timeZone: "+09:00");
        Assert.Equal("2026-10-10T12:00:00.000Z", Row(rechecked)["run"]!["entered_at_utc"]!.GetValue<string>());
    }

    // ----------------------------------------- timestamps without a calendar date ----

    public static IEnumerable<object[]> IncompleteTimestamps()
    {
        foreach (var source in new[] { "ROWS", "CSV" })
        foreach (var timestamp in new[] { "09:00Z", "09:00+08:00", "09:00-05:30", "10-11 09:00Z", "10/11 09:00+08:00", "2026-10 09:00Z" })
            yield return new object[] { source, "entered_at_utc", timestamp };
        foreach (var field in new[] { "ended_at_utc", "matched_at_utc", "created_at_utc", "source_recorded_at", "source_recorded_at_utc" })
            yield return new object[] { "ROWS", field, "09:00Z" };
    }

    [Theory]
    [MemberData(nameof(IncompleteTimestamps))]
    public void MissingCalendarDateIsRejectedBeforeCommitAndCannotContributeToStatistics(string source, string field, string timestamp)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var input = new JsonObject
        {
            ["duty_name"] = "日期缺失回归", ["result"] = "COMPLETED",
            ["entered_at_utc"] = "2026-10-11T09:00:00Z", ["ended_at_utc"] = "2026-10-11T09:30:00Z",
        };
        input[field] = timestamp;
        var preview = source == "CSV"
            ? service.PreviewSource("CSV", text: string.Join(',', input.Select(pair => pair.Key)) + "\n" + string.Join(',', input.Select(pair => pair.Value!.GetValue<string>())) + "\n")
            : service.PreviewSource("ROWS", rows: new JsonArray(input));
        var row = Row(preview);
        Assert.False(row["can_import"]!.GetValue<bool>());
        Assert.NotEmpty(row["errors"]!.AsArray());
        Assert.Null(row["run"]);
        Assert.Throws<CollectorException>(() => service.Commit(preview["preview_id"]!.GetValue<string>(),
            new[] { row["row_number"]!.GetValue<int>() }, true, Guid.NewGuid().ToString("D")));
        var stats = new StatisticsRepository(fixture.Database, fixture.Settings()).GetDashboard();
        Assert.Equal(0, stats.CompletedCount);
        Assert.Equal(0, stats.AchievementProgress);
    }

    [Theory]
    [InlineData("+08:60")]
    [InlineData("-25:00")]
    [InlineData("+14:01")]
    [InlineData("-14:01")]
    public void InvalidOffsetOnlyRejectsRowsThatNeedLocalTime(string zone)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(
            Candidate("2026-01-02 12:00"), Candidate("2026-01-03T12:00:00Z")), timeZone: zone);
        Assert.False(Row(preview)["can_import"]!.GetValue<bool>());
        Assert.NotEmpty(Row(preview)["errors"]!.AsArray());
        Assert.True(Row(preview, 1)["can_import"]!.GetValue<bool>());
        var result = service.Commit(preview["preview_id"]!.GetValue<string>(),
            new[] { Row(preview, 1)["row_number"]!.GetValue<int>() }, true, Guid.NewGuid().ToString("D"));
        Assert.Equal(1, result["imported_count"]!.GetValue<int>());
    }

    [Theory]
    [InlineData("+14:00", "2026-01-01T22:00:00.000Z")]
    [InlineData("-14:00", "2026-01-03T02:00:00.000Z")]
    public void MaximumLocalOffsetIsInclusive(string zone, string expected)
    {
        using var fixture = new TestDatabase();
        var preview = new RunImportService(fixture.Database, fixture.Clock)
            .PreviewSource("ROWS", rows: new JsonArray(Candidate("2026-01-02 12:00")), timeZone: zone);
        Assert.Equal(expected, Row(preview)["run"]!["entered_at_utc"]!.GetValue<string>());
    }

    [Theory]
    [InlineData("2026-01-02 00:00 +08:00", "2026-01-01T16:00:00.000Z")]
    [InlineData("2026-10-11T09:00:00Z", "2026-10-11T09:00:00.000Z")]
    [InlineData("2026-10-11 09:00Z", "2026-10-11T09:00:00.000Z")]
    [InlineData("2026-10-11T09:00:00.1234567+08:00", "2026-10-11T01:00:00.123Z")]
    [InlineData("2026/10/11 9:00+08:00", "2026-10-11T01:00:00.000Z")]
    [InlineData("2026-10-11T09:00:00-05:30", "2026-10-11T14:30:00.000Z")]
    public void CompleteDateAndOffsetKeepTheirExplicitInstant(string timestamp, string expected)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(new JsonObject
        {
            ["duty_name"] = "明确日期回归", ["result"] = "UNKNOWN", ["entered_at_utc"] = timestamp,
        }));
        var row = Row(preview);
        Assert.True(row["can_import"]!.GetValue<bool>());
        Assert.Empty(row["errors"]!.AsArray());
        Assert.Equal(expected, row["run"]!["entered_at_utc"]!.GetValue<string>());
    }
}
