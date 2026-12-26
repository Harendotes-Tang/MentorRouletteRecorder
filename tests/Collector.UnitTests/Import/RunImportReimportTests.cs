using System.Text.Json.Nodes;
using MentorRecorder.Collector.Import;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Storage.Repositories;
using static MentorRecorder.Collector.UnitTests.ImportPreviews;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Audit 2026-10-20 H2-1 and I3-1: importing the same personal records again must not import them twice.
/// A row's identity is its own content, not the whole file, so appending rows to a spreadsheet leaves the
/// earlier rows recognisable; rows that may be the same run are offered as possible duplicates, never as new.
/// </summary>
public sealed class RunImportReimportTests
{
    [Theory]
    [InlineData(false, false)]
    [InlineData(false, true)]
    [InlineData(true, false)]
    [InlineData(true, true)]
    public void LegacySourceWithBuildKeepsItsFingerprintAndPurgedRecordsStayBlocked(bool stable, bool purged)
    {
        using var fixture = new TestDatabase();
        var input = new JsonObject
        {
            ["region"] = "CN", ["game_build"] = "legacy-supplied-build",
            ["content_id"] = 900001, ["duty_name"] = "旧来源副本", ["result"] = "COMPLETED",
            ["entered_at_utc"] = "2026-09-01T00:00:00.000Z", ["ended_at_utc"] = "2026-09-01T00:30:00.000Z",
        };
        if (stable) input["run_id"] = Guid.NewGuid().ToString("D");
        var parsed = Assert.Single(RunImportSourceParser.Parse("JSON", text: new JsonArray(input.DeepClone()).ToJsonString()));
        if (!stable) parsed.Values["source_key"] = EarlierImports.RowKey(parsed);
        var normalized = RunImportCandidateNormalizer.Normalize(parsed, "JSON", "legacy-source", null, fixture.Clock.UtcNow);
        var current = normalized.Run!;
        var old = current with { GameBuild = null }; // Earlier normalizer discarded this supplied metadata.
        var identity = stable ? old.RunId : parsed.Values["source_key"]!.GetValue<string>();
        var fingerprint = EarlierImports.Fingerprint("JSON", "legacy-source", identity, old);
        Assert.Equal(fingerprint, current.ImportMetadata!.SourceFingerprint);
        old = old with { ImportMetadata = old.ImportMetadata! with { SourceFingerprint = fingerprint } };
        if (purged) EarlierImports.Tombstone(fixture, old.RunId, fingerprint);
        else fixture.InsertImported(old);
        var preview = new RunImportService(fixture.Database, fixture.Clock).PreviewSource("JSON",
            text: new JsonArray(input.DeepClone()).ToJsonString(), sourceName: "legacy-source");
        Assert.Equal(purged ? "conflict" : "duplicate", Status(preview, 0));
        Assert.False(Row(preview, 0)["can_import"]!.GetValue<bool>());
        Assert.Equal("legacy-supplied-build", Row(preview, 0)["run"]!["game_build"]!.GetValue<string>());
    }

    private const string Duty = "异界孤城特罗亚宫廷";

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void SourceKeyConfirmationConflictSurvivesReorderingAndCommitRecheck(bool original)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var row = new JsonObject { ["source_key"] = "t1", ["duty_name"] = Duty, ["region"] = "CN", ["result"] = "COMPLETED" };
        var first = row.DeepClone().AsObject();
        first["mentor_confirmed"] = original;
        var opposite = row.DeepClone().AsObject();
        opposite["mentor_confirmed"] = !original;
        var before = service.PreviewSource("JSON", rows: new JsonArray(opposite.DeepClone()));
        Assert.Equal("new", Status(before));

        var batch = service.PreviewSource("JSON", rows: new JsonArray(first.DeepClone(), opposite.DeepClone(), row.DeepClone()));
        var id = Row(batch)["run"]!["run_id"]!.GetValue<string>();
        Assert.Equal("new", Status(batch));
        Assert.Equal("conflict", Status(batch, 1));
        Assert.False(Row(batch, 1)["can_import"]!.GetValue<bool>());
        Assert.Equal(id, Row(batch, 1)["matching_run_id"]!.GetValue<string>());
        Assert.Equal("duplicate", Status(batch, 2));
        var result = CommitAll(service, batch);
        Assert.Equal(1, result["imported_count"]!.GetValue<int>());
        Assert.Equal("conflict", Status(result, 1));
        Assert.Equal("duplicate", Status(result, 2));

        Assert.Equal(1, CommitAll(service, before)["conflict_count"]!.GetValue<int>());
        var repeated = service.PreviewSource("JSON", rows: new JsonArray(opposite, first, row));
        Assert.Equal("conflict", Status(repeated));
        Assert.Equal(id, Row(repeated)["matching_run_id"]!.GetValue<string>());
        Assert.Equal("duplicate", Status(repeated, 1));
        Assert.Equal("duplicate", Status(repeated, 2));
        var stored = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Equal(original, stored.ImportMetadata!.MentorConfirmed);
        Assert.Equal(original ? 1 : 0, new StatisticsRepository(fixture.Database, fixture.Settings()).GetDashboard().CompletedCount);
    }

    [Fact]
    public void ChangingMentorConfirmationCannotReviveAPurgedSourceKey()
    {
        using var fixture = new TestDatabase();
        var row = new JsonObject { ["source_key"] = "t1", ["duty_name"] = Duty, ["mentor_confirmed"] = false };
        var parsed = Assert.Single(RunImportSourceParser.Parse("JSON", rows: new JsonArray(row)));
        var prior = RunImportCandidateNormalizer.Normalize(parsed, "JSON", null, null, fixture.Clock.UtcNow).Run!;
        EarlierImports.Tombstone(fixture, prior.RunId, prior.ImportMetadata!.SourceFingerprint);
        row["mentor_confirmed"] = true;
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("JSON", rows: new JsonArray(row.DeepClone()));
        Assert.Equal("conflict", Status(preview));
        Assert.Equal(1, CommitAll(service, preview)["conflict_count"]!.GetValue<int>());
        Assert.Equal(0, fixture.Count("mentor_runs"));
    }

    [Fact]
    public void RecheckingLegacyMetadataDoesNotTurnAnOmittedConfirmationIntoAnExplicitOne()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var row = new JsonObject { ["source_key"] = "t1", ["duty_name"] = Duty, ["mentor_confirmed"] = false };
        CommitAll(service, service.PreviewSource("JSON", rows: new JsonArray(row.DeepClone())));
        row.Remove("mentor_confirmed");
        row["import_metadata"] = new JsonObject();
        var preview = service.PreviewSource("JSON", rows: new JsonArray(row));
        Assert.Equal("duplicate", Status(preview));
        var rechecked = service.PreviewSource("JSON", rows: new JsonArray(Row(preview)["candidate"]!.DeepClone()));
        Assert.Equal("duplicate", Status(rechecked));
        Assert.Equal(1, CommitAll(service, rechecked)["duplicate_count"]!.GetValue<int>());
    }

    [Fact]
    public void HistoricalBlankIdentityKeepsItsOriginalDuplicateRule()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        const string csv = "source_key,duty_name,mentor_confirmed\n," + Duty + ",false";
        var parsed = Assert.Single(RunImportSourceParser.Parse("CSV", text: csv));
        var old = RunImportCandidateNormalizer.Normalize(parsed, "CSV", null, null, fixture.Clock.UtcNow).Run!;
        fixture.InsertImported(old);
        var preview = service.PreviewSource("CSV", text: "source_key,duty_name,mentor_confirmed\n," + Duty + ",true");
        Assert.Equal("duplicate", Status(preview));
        var rechecked = service.PreviewSource("CSV", rows: new JsonArray(Row(preview)["candidate"]!.DeepClone()));
        Assert.Equal("duplicate", Status(rechecked));
        Assert.Equal(1, CommitAll(service, rechecked)["duplicate_count"]!.GetValue<int>());
    }

    private static JsonObject PreviewCsv(RunImportService service, string path, string text)
    {
        File.WriteAllText(path, text);
        return service.PreviewSource("CSV", filePath: path, timeZone: "+08:00", sourceName: Path.GetFileName(path));
    }

    private static string CsvPath(TestDatabase fixture, string name = "personal-records.csv") =>
        Path.Combine(Path.GetDirectoryName(fixture.Path)!, name);

    [Fact]
    public void ReimportingASpreadsheetWithAppendedRowsSkipsTheRowsAlreadyImported()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var path = CsvPath(fixture);
        const string header = "副本,职业,开始时间,结果\n";
        var first = PreviewCsv(service, path, header + Duty + ",战士,2026/9/1,通关\n" + Duty + ",战士,2026/9/2,通关\n");
        Assert.Equal(new[] { "new", "new" }, new[] { Status(first, 0), Status(first, 1) });
        Assert.Equal(2, CommitAll(service, first)["imported_count"]!.GetValue<int>());

        var appended = PreviewCsv(service, path, header + Duty + ",战士,2026/9/1,通关\n" + Duty + ",战士,2026/9/2,通关\n"
            + Duty + ",战士,2026/9/3,通关\n");
        Assert.Equal("duplicate", Status(appended, 0));
        Assert.Equal("duplicate", Status(appended, 1));
        Assert.Equal("new", Status(appended, 2));
        Assert.False(Row(appended, 0)["can_import"]!.GetValue<bool>());
    }

    [Theory]
    [InlineData("run_id", "")]
    [InlineData("source_key", "   ")]
    public void BlankIdentityCellsGiveEachOccurrenceItsOwnRepeatableKey(string header, string blank)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var csv = $"{header},副本,职业,开始时间,结果\n{blank},{Duty},战士,2026/9/1,通关\n{blank},{Duty},战士,2026/9/1,通关";
        var preview = service.PreviewSource("CSV", text: csv);
        Assert.Equal("new", Status(preview, 0));
        Assert.Equal("new", Status(preview, 1));
        Assert.Equal(2, CommitAll(service, preview)["imported_count"]!.GetValue<int>());
        var repeat = service.PreviewSource("CSV", text: csv);
        Assert.Equal("duplicate", Status(repeat, 0));
        Assert.Equal("duplicate", Status(repeat, 1));
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void OnlyOneBlankIdOccurrenceMatchesTheOldFingerprintAcrossARecheck(bool purged)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        const string csv = "run_id,副本,职业,开始时间,结果\n," + Duty + ",战士,2026/9/1,通关\n," + Duty + ",战士,2026/9/1,通关";
        var source = RunImportSourceParser.Parse("CSV", text: csv)[0];
        var old = RunImportCandidateNormalizer.Normalize(source, "CSV", "test.csv", null, fixture.Clock.UtcNow).Run!;
        Assert.Equal(EarlierImports.Fingerprint("CSV", "test.csv", "", old), old.ImportMetadata!.SourceFingerprint);
        if (purged) EarlierImports.Tombstone(fixture, old.RunId, old.ImportMetadata.SourceFingerprint);
        else fixture.InsertImported(old);
        var initial = service.PreviewSource("CSV", text: csv, sourceName: "test.csv");
        var candidates = new JsonArray(initial["rows"]!.AsArray().Select(row => row!["candidate"]!.DeepClone()).ToArray());
        var checkedAgain = service.PreviewSource("CSV", rows: candidates, sourceName: "test.csv");
        foreach (var preview in new[] { initial, checkedAgain })
        {
            Assert.Equal(purged ? "conflict" : "duplicate", Status(preview, 0));
            Assert.True(Row(preview, 1)["can_import"]!.GetValue<bool>());
        }
        Assert.Equal(1, CommitAll(service, checkedAgain)["imported_count"]!.GetValue<int>());
    }

    [Theory]
    [InlineData(false, false)]
    [InlineData(true, false)]
    [InlineData(false, true)]
    [InlineData(true, true)]
    public void DistinctBlankIdRowsShareOneHistoricalMatchWhenTheOldFingerprintIgnoredBuild(bool purged, bool beforeNameMatching)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        const string header = "run_id,game_build,副本,职业,开始时间,结果,区服\n";
        const string first = ",build-a,阿修罗歼灭战,白魔,2026/9/1,通关,CN\n";
        const string second = ",build-b,阿修罗歼灭战,白魔,2026/9/1,通关,CN\n";
        var source = RunImportSourceParser.Parse("CSV", text: header + first)[0];
        var old = RunImportCandidateNormalizer.Normalize(source, "CSV", "old.csv", null, fixture.Clock.UtcNow).Run!;
        if (beforeNameMatching)
        {
            old = old with { ContentId = null, TerritoryId = null, DutyCategory = null, DutySource = null, JobId = null, Role = Role.Unknown };
            old = old with { ImportMetadata = old.ImportMetadata! with { SourceFingerprint = EarlierImports.Fingerprint("CSV", "old.csv", "", old) } };
        }
        if (purged) EarlierImports.Tombstone(fixture, old.RunId, old.ImportMetadata!.SourceFingerprint);
        else fixture.InsertImported(old);

        var initial = service.PreviewSource("CSV", text: header + first + second, sourceName: "old.csv");
        var blocked = purged ? "conflict" : "duplicate";
        Assert.Equal(blocked, Status(initial, 0));
        Assert.True(Row(initial, 1)["can_import"]!.GetValue<bool>());
        var candidates = new JsonArray(Row(initial, 1)["candidate"]!.DeepClone(), Row(initial, 0)["candidate"]!.DeepClone());
        var rechecked = service.PreviewSource("CSV", rows: candidates, sourceName: "old.csv");
        Assert.True(Row(rechecked, 0)["can_import"]!.GetValue<bool>());
        Assert.Equal(blocked, Status(rechecked, 1));
        Assert.Equal(1, CommitAll(service, rechecked)["imported_count"]!.GetValue<int>());

        var reopened = new RunImportService(fixture.Database, fixture.Clock)
            .PreviewSource("CSV", text: header + second + first, sourceName: "old.csv");
        Assert.Equal("duplicate", Status(reopened, 0));
        Assert.Equal(blocked, Status(reopened, 1));
    }

    [Fact]
    public void RecheckingTheRegionOffersAnUntimedBlankIdMatchOnlyForItsAssignedOccurrence()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        const string csv = "run_id,game_build,副本,职业,结果\n,build-a,未收录副本,战士,通关\n,build-b,未收录副本,战士,通关\n";
        var oldRow = RunImportSourceParser.Parse("CSV", text: csv)[0];
        oldRow.Values["region"] = "TC";
        var old = RunImportCandidateNormalizer.Normalize(oldRow, "CSV", "old.csv", null, fixture.Clock.UtcNow).Run!;
        fixture.InsertImported(old);

        var initial = service.PreviewSource("CSV", text: csv, sourceName: "old.csv");
        var rechecked = WithRegion(service, initial, "CN", CsvPath(fixture, "old.csv"));
        Assert.Equal("possible_duplicate", Status(rechecked, 0));
        Assert.Equal(old.RunId, Row(rechecked, 0)["matching_run_id"]!.GetValue<string>());
        Assert.Equal("new", Status(rechecked, 1));
    }

    [Fact]
    public void IdenticalRowsKeepTheirOwnIdentityWhereverTheyMoveInTheFile()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var path = CsvPath(fixture);
        const string header = "副本,职业,开始时间,结果\n";
        const string twice = Duty + ",战士,2026/9/1,通关\n";
        Assert.Equal(2, CommitAll(service, PreviewCsv(service, path, header + twice + twice))["imported_count"]!.GetValue<int>());

        var reordered = PreviewCsv(service, path, header + Duty + ",骑士,2026/9/5,通关\n" + twice + twice);
        Assert.Equal("new", Status(reordered, 0));
        Assert.Equal("duplicate", Status(reordered, 1));
        Assert.Equal("duplicate", Status(reordered, 2));

        // A third identical row is a run the library may already hold: offered, never pre-judged new.
        var third = PreviewCsv(service, path, header + twice + twice + twice);
        Assert.Equal("duplicate", Status(third, 0));
        Assert.Equal("duplicate", Status(third, 1));
        Assert.Equal("possible_duplicate", Status(third, 2));
        Assert.True(Row(third, 2)["can_import"]!.GetValue<bool>());
    }

    [Fact]
    public void SameDutySameSourceDaySameJobIsAPossibleDuplicateWhenEitherSideHasNoClockTime()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var stored = CommitAll(service, PreviewCsv(service, CsvPath(fixture, "old.csv"),
            "副本,职业,开始时间,结果\n" + Duty + ",战士,2026/9/1,通关\n"));
        var storedId = stored["run_ids"]![0]!.GetValue<string>();

        JsonObject Paste(string text) => service.PreviewSource("PASTE", text: text, timeZone: "+08:00", sourceName: "粘贴的表格");
        var sameDay = Paste("副本\t职业\t开始时间\n" + Duty + "\t战士\t2026-09-01");
        Assert.Equal("possible_duplicate", Status(sameDay, 0));
        Assert.Equal(storedId, Row(sameDay, 0)["matching_run_id"]!.GetValue<string>());
        Assert.Equal("possible_duplicate", Status(Paste("副本\t职业\t记录时间\n" + Duty + "\t战士\t2026-09-01 20:30"), 0));
        Assert.Equal("possible_duplicate", Status(Paste("副本\t开始时间\n" + Duty + "\t2026.9.1"), 0));
        Assert.Equal("new", Status(Paste("副本\t职业\t开始时间\n" + Duty + "\t骑士\t2026-09-01"), 0));
        Assert.Equal("new", Status(Paste("副本\t职业\t开始时间\n" + Duty + "\t战士\t2026-09-02"), 0));
        Assert.Equal("new", Status(Paste("副本\t职业\t开始时间\n" + "合成测试副本" + "\t战士\t2026-09-01"), 0));
    }

    [Fact]
    public void TwoClockTimesOnTheSameDayAreDifferentRuns()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        CommitAll(service, PreviewCsv(service, CsvPath(fixture, "old.csv"),
            "副本,职业,记录时间,结果\n" + Duty + ",战士,2026-09-01 20:30,通关\n"));
        var later = service.PreviewSource("PASTE", text: "副本\t职业\t记录时间\n" + Duty + "\t战士\t2026-09-01 22:10",
            timeZone: "+08:00", sourceName: "粘贴的表格");
        Assert.Equal("new", Status(later, 0));
    }

    /// <summary>
    /// A row imported by an earlier version carries the fingerprint of the whole file it came from plus its
    /// row number. Re-importing that same file must still find it, and must still honour a purge of it.
    /// </summary>
    [Fact]
    public void RowsImportedUnderTheEarlierWholeFileIdentityStillMatchTheSameFile()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var path = CsvPath(fixture);
        const string text = "副本,职业,开始时间,结果\n" + Duty + ",战士,2026/9/1,通关\n" + Duty + ",骑士,2026/9/2,通关\n";
        var committed = CommitAll(service, PreviewCsv(service, path, text));
        var earlier = RewriteToWholeFileFingerprints(fixture, committed, path, run => run);
        var again = PreviewCsv(service, path, text);
        Assert.Equal("duplicate", Status(again, 0));
        Assert.Equal("duplicate", Status(again, 1));

        // The second row as if it had been purged: its stored fingerprint survives only in the tombstone.
        using (var command = fixture.Database.CreateCommand())
        {
            command.CommandText = "UPDATE run_import_metadata SET source_fingerprint = 'elsewhere' WHERE source_fingerprint = $fingerprint;";
            command.Parameters.AddWithValue("$fingerprint", earlier[1]);
            command.ExecuteNonQuery();
        }
        EarlierImports.Tombstone(fixture, Guid.NewGuid().ToString("D"), earlier[1]);
        Assert.Equal("conflict", Status(PreviewCsv(service, path, text), 1));
    }

    /// <summary>
    /// Audit 2026-12-02, H2-1. A file without a 区服 column is read twice by the Desktop: the second reading sends the
    /// candidates back with the default region and the own-content key of the first. The rows an earlier version
    /// imported under the whole-file identity - or imported and purged since - stay recognised in that second reading
    /// too, a row with a day and a row without any time alike: never new and ticked.
    /// </summary>
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void RowsImportedUnderTheWholeFileIdentityStayRecognisedWhenTheRecheckGivesThemARegion(bool purged)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var path = CsvPath(fixture);
        const string text = "副本,职业,开始时间,结果\n" + Duty + ",战士,2026/9/1,通关\n" + Duty + ",骑士,,通关\n";
        var committed = CommitAll(service, PreviewCsv(service, path, text));
        var earlier = RewriteToWholeFileFingerprints(fixture, committed, path, run => run);
        if (purged)
        {
            // As if both had been purged: their stored fingerprints survive only in the tombstones.
            using (var command = fixture.Database.CreateCommand())
            {
                command.CommandText = "UPDATE run_import_metadata SET source_fingerprint = 'elsewhere-' || run_id;";
                command.ExecuteNonQuery();
            }
            foreach (var fingerprint in earlier)
                EarlierImports.Tombstone(fixture, Guid.NewGuid().ToString("D"), fingerprint);
        }
        var blocked = purged ? "conflict" : "duplicate";

        var first = PreviewCsv(service, path, text);
        var rechecked = WithRegion(service, first, "CN", path);
        var checkedAgain = service.PreviewSource("CSV", rows: new JsonArray(rechecked["rows"]!.AsArray()
            .Select(row => row!["candidate"]!.DeepClone()).ToArray()), timeZone: "+08:00", sourceName: Path.GetFileName(path));

        foreach (var preview in new[] { first, rechecked, checkedAgain })
        {
            for (var index = 0; index < 2; index++)
            {
                Assert.Equal(blocked, Status(preview, index));
                Assert.False(Row(preview, index)["can_import"]!.GetValue<bool>());
            }
        }
        Assert.All(rechecked["rows"]!.AsArray(), row => Assert.Equal("CN", row!["run"]!["region"]!.GetValue<string>()));
    }

    /// <summary>
    /// Re-review 2026-10-21, RV5-3. 1.7.3 left a 职业 cell such as 白魔 unresolved (job_id null); the approved Chinese aliases
    /// now resolve it, and job_id is one of the facts a fingerprint hashes. A row imported, or imported and purged, under
    /// 1.7.3 must still be recognised when the same file comes back: duplicate when it is stored, conflict when only its
    /// tombstone is left - never new and ticked. A row whose job resolved the same way under 1.7.3 is unchanged.
    /// </summary>
    [Fact]
    public void ARowWhoseJobOnlyAnAliasNamesStillMatchesWhatTheEarlierVersionImportedOrPurged()
    {
        const string text = "副本,职业,开始时间,结果\n" + Duty + ",白魔,2026/9/1,通关\n" + Duty + ",战士,2026/9/2,通关\n";
        using var stored = new TestDatabase();
        var service = new RunImportService(stored.Database, stored.Clock);
        var path = CsvPath(stored);
        var committed = CommitAll(service, PreviewCsv(service, path, text));
        var earlier = RewriteToWholeFileFingerprints(stored, committed, path, run =>
        {
            Assert.NotNull(run.JobId);
            // What 1.7.3 recorded: the alias named no job, the full name 战士 did.
            return run.JobName == "白魔" ? run with { JobId = null } : run;
        });
        var again = PreviewCsv(service, path, text);
        Assert.Equal("duplicate", Status(again, 0));
        Assert.Equal("duplicate", Status(again, 1));

        // Both rows imported by 1.7.3 and purged since: only their tombstones are left.
        using var purged = new TestDatabase();
        foreach (var fingerprint in earlier)
        {
            EarlierImports.Tombstone(purged, Guid.NewGuid().ToString("D"), fingerprint);
        }
        var other = new RunImportService(purged.Database, purged.Clock);
        var offered = PreviewCsv(other, CsvPath(purged), text);
        Assert.Equal("conflict", Status(offered, 0));
        Assert.Equal("conflict", Status(offered, 1));
        Assert.False(Row(offered, 0)["can_import"]!.GetValue<bool>());
    }

    /// <summary>
    /// Gives every committed row the fingerprint an earlier version stored for it: the whole file plus the row number as
    /// its identity, over the facts that version recorded (<paramref name="asBefore"/> of the stored run).
    /// </summary>
    /// <returns>The fingerprints, in the order of the committed rows.</returns>
    private static List<string> RewriteToWholeFileFingerprints(TestDatabase fixture, JsonObject committed, string path,
        Func<MentorRun, MentorRun> asBefore)
    {
        var wholeFile = EarlierImports.WholeFileKey(RunImportSourceParser.Parse("CSV", path));
        var runs = new RunRepository(fixture.Database);
        var earlier = new List<string>();
        foreach (var outcome in committed["rows"]!.AsArray())
        {
            var runId = outcome!["run_id"]!.GetValue<string>();
            var legacy = EarlierImports.Fingerprint("CSV", Path.GetFileName(path),
                wholeFile + ":" + outcome["row_number"]!.GetValue<int>(), asBefore(runs.Get(runId)!));
            earlier.Add(legacy);
            using var command = fixture.Database.CreateCommand();
            command.CommandText = "UPDATE run_import_metadata SET source_fingerprint = $fingerprint WHERE run_id = $id;";
            command.Parameters.AddWithValue("$fingerprint", legacy);
            command.Parameters.AddWithValue("$id", runId);
            Assert.Equal(1, command.ExecuteNonQuery());
        }
        return earlier;
    }

    private static JsonObject Card(string text = "合成截图心得", string time = "2026-10-08 20:30:00", string job = "战士") => new()
    {
        ["duty_name"] = Duty, ["job_name"] = job, ["reflection_text"] = text, ["source_recorded_at"] = time, ["result"] = "COMPLETED",
    };

    /// <summary>
    /// I3-1: the same card twice in one batch - two overlapping screenshots, or one picture pasted twice - is
    /// offered once as new and once as a possible duplicate of it, so it is not imported twice by default.
    /// </summary>
    [Fact]
    public void TheSameCardTwiceInOneBatchIsOfferedOnceAsNew()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var overlapping = Card(job: "骑士");
        overlapping["warnings"] = new JsonArray("职业是按图标推测的");
        var preview = service.PreviewSource("SCREENSHOT", rows: new JsonArray(Card(), Card("另一条心得"), Card(), overlapping,
            Card(time: "2026-10-08 21:30:00")), timeZone: "+08:00", sourceName: "合成截图 等 2 张截图");
        Assert.Equal("new", Status(preview, 0));
        Assert.Equal("new", Status(preview, 1));
        Assert.Equal("possible_duplicate", Status(preview, 2));
        Assert.Equal("possible_duplicate", Status(preview, 3));
        Assert.Equal("new", Status(preview, 4));
        Assert.Equal(Row(preview, 0)["run"]!["run_id"]!.GetValue<string>(), Row(preview, 2)["matching_run_id"]!.GetValue<string>());
        Assert.True(Row(preview, 2)["can_import"]!.GetValue<bool>());
        Assert.Equal(2, preview["summary"]!["possible_duplicate"]!.GetValue<int>());
    }

    /// <summary>Rows with no clock time are not twins by their day: two runs of one duty on one day are ordinary.</summary>
    [Fact]
    public void DateOnlyRowsOfOneDayInOneBatchStayNew()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = PreviewCsv(service, CsvPath(fixture),
            "副本,职业,开始时间,结果\n" + Duty + ",战士,2026/9/1,通关\n" + Duty + ",战士,2026/9/1,通关\n");
        Assert.Equal("new", Status(preview, 0));
        Assert.Equal("new", Status(preview, 1));
    }
    /// <summary>
    /// Audit 2026-11-03 H2-4. A template names no region, so its rows start as 未知区服, and the person picks 国服 in
    /// the preview before importing; that choice is part of the stored identity. Reading the same file again, each
    /// row - with a clock time, with only a day, or with no time at all - is still found under the region it was
    /// imported with, and offered as a possible duplicate rather than pre-selected as new. It is never merged.
    /// </summary>
    [Fact]
    public void RowsImportedUnderAChosenRegionAreStillFoundWhenTheSameFileIsReadAgain()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var path = CsvPath(fixture);
        const string text = "副本,职业,开始时间,记录时间,结果\n" + Duty + ",战士,2026/9/1,,通关\n"
            + Duty + ",战士,,2026-09-02 20:30,通关\n" + Duty + ",骑士,,,通关\n";
        var first = PreviewCsv(service, path, text);
        Assert.All(first["rows"]!.AsArray(), row => Assert.Equal("UNKNOWN", row!["run"]!["region"]!.GetValue<string>()));
        var chosen = new JsonArray(first["rows"]!.AsArray().Select(row =>
        {
            var candidate = row!["candidate"]!.DeepClone().AsObject();
            candidate["region"] = "CN";
            return (JsonNode)candidate;
        }).ToArray());
        var edited = service.PreviewSource("CSV", rows: chosen, timeZone: "+08:00", sourceName: Path.GetFileName(path));
        Assert.All(edited["rows"]!.AsArray(), row => Assert.Equal("CN", row!["run"]!["region"]!.GetValue<string>()));
        var imported = CommitAll(service, edited)["rows"]!.AsArray()
            .Select(row => row!["run_id"]!.GetValue<string>()).ToArray();

        var again = PreviewCsv(service, path, text);

        for (var index = 0; index < 3; index++)
        {
            Assert.Equal("possible_duplicate", Status(again, index));
            Assert.Equal(imported[index], Row(again, index)["matching_run_id"]!.GetValue<string>());
        }
        Assert.Equal(3, new RunRepository(fixture.Database).Query(null, null, 1, 20).Total);
    }
    /// <summary>
    /// Audit 2026-11-03 H2-4 with H1-1. 1.8.0 imported a region-less row as UNKNOWN; schema 13 made it a CN record, and
    /// the new Desktop picks 国服 for a region-less source. Reading the same file again with 国服 picked, the row - even
    /// one with no time at all - is offered as a possible duplicate of the record it became, not as new.
    /// </summary>
    [Fact]
    public void ARowImportedWithoutARegionBeforeIsFoundWhenTheSameFileIsReadWithARegion()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var path = CsvPath(fixture);
        const string text = "副本,职业,结果\n" + Duty + ",骑士,通关\n";
        var earlier = CommitAll(service, PreviewCsv(service, path, text))["run_ids"]![0]!.GetValue<string>();
        using (var migrate = fixture.Database.CreateCommand())
        {
            // What 0013 did to the region, and 0014 after it to the owning profile.
            migrate.CommandText = "UPDATE mentor_runs SET region = 'CN', profile_id = " +
                "(SELECT profile_id FROM character_profiles WHERE region = 'CN' AND is_current = 1) " +
                "WHERE region = 'UNKNOWN' AND capture_session_id IS NULL;";
            migrate.ExecuteNonQuery();
        }

        var first = PreviewCsv(service, path, text);
        var chosen = Row(first)["candidate"]!.DeepClone().AsObject();
        chosen["region"] = "CN";
        var again = service.PreviewSource("CSV", rows: new JsonArray(chosen), timeZone: "+08:00", sourceName: Path.GetFileName(path));

        Assert.Equal("possible_duplicate", Status(again, 0));
        Assert.Equal(earlier, Row(again, 0)["matching_run_id"]!.GetValue<string>());
        Assert.Equal("duplicate", Status(first, 0));
        Assert.True(Row(again, 0)["can_import"]!.GetValue<bool>());
    }
    /// <summary>
    /// Re-review 2026-11-03 RV2-2. The Desktop gives every region-less row a region (the dashboard's, else 国服) and
    /// reads the batch again; what it selects comes from that second reading. A sheet imported as 繁中服 and read again
    /// with the default on 国服 is therefore found in the second reading too - with a clock time, a day only, or no time.
    /// </summary>
    [Fact]
    public void ARowImportedUnderOneRegionIsFoundWhenTheNextReadingGivesItAnother()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var path = CsvPath(fixture);
        const string text = "副本,职业,开始时间,记录时间,结果\n" + Duty + ",战士,2026/9/1,,通关\n"
            + Duty + ",战士,,2026-09-02 20:30,通关\n" + Duty + ",骑士,,,通关\n";
        var imported = CommitAll(service, WithRegion(service, PreviewCsv(service, path, text), "TC", path))["rows"]!.AsArray()
            .Select(row => row!["run_id"]!.GetValue<string>()).ToArray();

        var again = WithRegion(service, PreviewCsv(service, path, text), "CN", path);

        for (var index = 0; index < 3; index++)
        {
            Assert.Equal("CN", Row(again, index)["run"]!["region"]!.GetValue<string>());
            Assert.Equal("possible_duplicate", Status(again, index));
            Assert.Equal(imported[index], Row(again, index)["matching_run_id"]!.GetValue<string>());
        }
    }

    /// <summary>
    /// Re-review 2026-11-03 RV2-3. 1.8.0 imported an untimed row whose 职业 cell is a Traditional job name (騎士): no job
    /// then, region UNKNOWN, under the row's own-content key; schema 13 made it a CN record. Read again now, the job
    /// resolves, yet the row is still that record - an exact duplicate in the first reading, and a possible duplicate
    /// once the Desktop gives it 国服.
    /// </summary>
    [Fact]
    public void AnUntimedRowWhoseJobOnlyATraditionalNameResolvesStillMatchesWhat180Imported()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var path = CsvPath(fixture);
        const string text = "副本,职业,结果\n" + Duty + ",騎士,通关\n";
        var row = RunImportSourceParser.Parse("CSV", text: text)[0];
        var sourceKey = EarlierImports.RowKey(row);
        row.Values["source_key"] = sourceKey;
        var current = RunImportCandidateNormalizer.Normalize(row, "CSV", Path.GetFileName(path), "+08:00", fixture.Clock.UtcNow).Run!;
        Assert.Equal(19, current.JobId);
        var stored = current with { JobId = null, Role = Role.Unknown, Region = Region.Unknown };
        var fingerprint = EarlierImports.Fingerprint("CSV", Path.GetFileName(path), sourceKey, stored);
        stored = stored with { Region = Region.Cn, ImportMetadata = stored.ImportMetadata! with { SourceFingerprint = fingerprint } };
        fixture.InsertImported(stored);

        var first = PreviewCsv(service, path, text);
        var second = WithRegion(service, first, "CN", path);

        Assert.Equal("duplicate", Status(first, 0));
        Assert.Equal(stored.RunId, Row(first, 0)["matching_run_id"]!.GetValue<string>());
        Assert.Equal("possible_duplicate", Status(second, 0));
        Assert.Equal(stored.RunId, Row(second, 0)["matching_run_id"]!.GetValue<string>());
    }

    /// <summary>The Desktop's second reading: every candidate of a preview with the given region, read again.</summary>
    private static JsonObject WithRegion(RunImportService service, JsonObject preview, string region, string path) =>
        service.PreviewSource("CSV", rows: new JsonArray(preview["rows"]!.AsArray().Select(row =>
        {
            var candidate = row!["candidate"]!.DeepClone().AsObject();
            candidate["region"] = region;
            return (JsonNode)candidate;
        }).ToArray()), timeZone: "+08:00", sourceName: Path.GetFileName(path));
}
