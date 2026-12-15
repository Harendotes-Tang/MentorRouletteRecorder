using System.Security.Cryptography;
using System.Text.Json.Nodes;
using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Mutations;
using MentorRecorder.Collector.Domain.Queries;
using MentorRecorder.Collector.Domain.Statistics;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Export;
using MentorRecorder.Collector.Import;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Reference;
using MentorRecorder.Collector.Storage;
using MentorRecorder.Collector.Storage.Repositories;
using static MentorRecorder.Collector.UnitTests.ImportPreviews;

namespace MentorRecorder.Collector.UnitTests;

public sealed class RunImportServiceTests
{
    private static string Id() => Guid.NewGuid().ToString("D");
    private static JsonObject History(string text = "合成测试心得") => new()
    {
        ["region"] = "CN", ["duty_name"] = "合成测试副本", ["job_name"] = "骑士", ["reflection_text"] = text,
        ["source_recorded_at"] = "2026-10-08 20:30:00", ["result"] = "UNKNOWN",
    };
    private static void SetBaseline(TestDatabase fixture, int baseline)
    {
        var settings = fixture.Settings();
        fixture.Database.RunInTransaction(tx => settings.UpdateAchievementSettings(settings.GetAchievementSettings(tx) with
        {
            BaselineCompletedCount = baseline, BaselineEffectiveAt = fixture.Clock.UtcNow, UpdatedAtUtc = fixture.Clock.UtcNow,
        }, tx));
    }
    private static JsonObject CompletedRun(int hour, bool contributesToGoal = true) =>
        Wire.Run(TestDatabase.Run(enteredAt: new DateTimeOffset(2026, 9, 4, hour, 0, 0, TimeSpan.Zero), contributesToGoal: contributesToGoal));

    [Theory]
    [InlineData(false, true)]
    [InlineData(true, false)]
    [InlineData(false, false)]
    [InlineData(true, true)]
    [InlineData(false, null)]
    public void ExplicitMentorConfirmationParticipatesInStableIdConflictChecks(bool original, bool? incoming)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var row = new JsonObject { ["run_id"] = Id(), ["region"] = "CN", ["duty_name"] = "确认字段测试",
            ["result"] = "COMPLETED", ["mentor_confirmed"] = original };
        Assert.Equal(1, CommitAll(service, service.PreviewSource("JSON", rows: new JsonArray(row.DeepClone())))["imported_count"]!.GetValue<int>());
        if (incoming.HasValue) row["mentor_confirmed"] = incoming.Value;
        else row.Remove("mentor_confirmed");
        var preview = service.PreviewSource("JSON", rows: new JsonArray(row));
        var conflict = incoming.HasValue && incoming != original;
        Assert.Equal(conflict ? "conflict" : "duplicate", Status(preview));
        var result = CommitAll(service, preview);
        Assert.Equal(1, result[conflict ? "conflict_count" : "duplicate_count"]!.GetValue<int>());
        Assert.Equal(0, result["imported_count"]!.GetValue<int>());
        var stored = new RunRepository(fixture.Database).Query(null, null, 1, 50).Items.Single();
        Assert.Equal(original, stored.ImportMetadata!.MentorConfirmed);
    }

    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void ExplicitUnknownEntryModeConflictsWithKnownValueButOmissionDoesNot(bool original)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var row = new JsonObject { ["run_id"] = Id(), ["region"] = "CN", ["duty_name"] = "进入方式测试",
            ["result"] = "COMPLETED", ["joined_in_progress"] = original };
        CommitAll(service, service.PreviewSource("JSON", rows: new JsonArray(row.DeepClone())));
        row.Remove("joined_in_progress");
        Assert.Equal("duplicate", Status(service.PreviewSource("JSON", rows: new JsonArray(row.DeepClone()))));
        row["joined_in_progress"] = null;
        var preview = service.PreviewSource("JSON", rows: new JsonArray(row));
        Assert.Equal("conflict", Status(preview));
        Assert.Equal(1, CommitAll(service, preview)["conflict_count"]!.GetValue<int>());
        Assert.Equal(original, new RunRepository(fixture.Database).Query(null, null, 1, 50).Items.Single().JoinedInProgress);
    }

    [Fact]
    public void MixedRegionImportDeductsOnlyItsOwnBaselinesAndRetryKeepsBothAudits()
    {
        using var fixture = new TestDatabase();
        SetBaseline(fixture, 100);
        var settings = fixture.Settings();
        fixture.Database.RunInTransaction(tx => settings.UpdateAchievementSettings(
            settings.GetAchievementSettings(tx, Region.Tc) with { BaselineCompletedCount = 50 }, tx));
        var cn = CompletedRun(1);
        var tc = CompletedRun(1); tc["region"] = "TC";
        var unknown = History(); unknown.Remove("region"); unknown["result"] = "COMPLETED";
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("JSON", rows: new JsonArray(cn, tc, unknown), timeZone: "+08:00");
        Assert.All(preview["rows"]!.AsArray(), row => Assert.Equal("new", row!["status"]!.GetValue<string>()));
        var requestId = Id();
        var result = service.Commit(preview["preview_id"]!.GetValue<string>(), new[] { 1, 2, 3 }, true, requestId, true);
        Assert.Equal(2, result["baseline_deducted_count"]!.GetValue<int>());
        Assert.Equal(99, settings.GetAchievementSettings().BaselineCompletedCount);
        Assert.Equal(49, settings.GetAchievementSettings(region: Region.Tc).BaselineCompletedCount);
        Assert.Equal(0, settings.GetAchievementSettings(region: Region.Unknown).BaselineCompletedCount);
        Assert.Equal(3, result["baseline_adjustments"]!.AsArray().Count);
        Assert.Single(settings.ReadBaselineAudit());
        Assert.Single(settings.ReadBaselineAudit(region: Region.Tc));
        var replay = service.Commit(preview["preview_id"]!.GetValue<string>(), new[] { 1, 2, 3 }, true, requestId, true);
        Assert.True(replay["replayed"]!.GetValue<bool>());
        Assert.True(JsonNode.DeepEquals(result["baseline_adjustments"], replay["baseline_adjustments"]));
        var all = new StatisticsRepository(fixture.Database, settings).GetDashboard();
        Assert.Equal(100, all.AchievementProgress);
        Assert.Equal(50, all.Achievements!.Single(row => row.Region == Region.Tc).AchievementProgress);
        Assert.Equal(1, all.Achievements.Single(row => row.Region == Region.Unknown).AchievementProgress);
        // Reimporting either region is an exact duplicate. A third region at the same instant
        // must remain new rather than an approximate match to CN or TC.
        var again = service.PreviewSource("JSON", rows: new JsonArray(cn.DeepClone(), tc.DeepClone()));
        Assert.All(again["rows"]!.AsArray(), row => Assert.Equal("duplicate", row!["status"]!.GetValue<string>()));
        var global = CompletedRun(1); global["region"] = "GLOBAL";
        var fresh = service.PreviewSource("JSON", rows: new JsonArray(global));
        Assert.Equal("new", Status(fresh));
    }

    [Fact]
    public void MissingOutcomeUsesReviewedDefaultCompletionAndUnknownTimesRemainInformational()
    {
        using var fixture = new TestDatabase();
        var candidate = History(); candidate.Remove("result");
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("SCREENSHOT", rows: new JsonArray(candidate), timeZone: "+08:00");
        Assert.Equal("COMPLETED", Row(preview)["run"]!["result"]!.GetValue<string>());
        Assert.True(Row(preview)["incomplete"]!.GetValue<bool>());
        Assert.Contains(Row(preview)["warnings"]!.AsArray(), value => value!.GetValue<string>().Contains("已预填为通关", StringComparison.Ordinal));
        CommitAll(service, preview);
        var stats = new StatisticsRepository(fixture.Database, fixture.Settings()).GetDashboard();
        Assert.Equal(1, stats.CompletedCount);
        Assert.Equal(1, stats.AchievementProgress);
        Assert.Equal(0, stats.UnfinishedPendingReview);
        Assert.Null(stats.AverageDurationMs);
    }

    [Fact]
    public void EditedRawSourceTimeRecalculatesUtcAndExplicitEmptyReflectionClearsNestedText()
    {
        using var fixture = new TestDatabase();
        var input = History();
        input.Remove("reflection_text");
        input["reflection"] = new JsonObject { ["text"] = "旧合成心得", ["mood"] = "good" };
        input["import_metadata"] = new JsonObject
        {
            ["source_recorded_at"] = "2026-10-08 20:30:00", ["source_recorded_at_utc"] = "2026-10-08T12:30:00.000Z",
        };
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("JSON", rows: new JsonArray(input), timeZone: "+08:00");
        var edited = Row(preview)["candidate"]!.DeepClone().AsObject();
        edited["source_recorded_at"] = "2026-10-08 19:00:00";
        edited["reflection_text"] = "";
        var second = service.PreviewSource("JSON", rows: new JsonArray(edited), timeZone: "+08:00");
        Assert.Null(Row(second)["run"]!["reflection"]);
        Assert.Equal("2026-10-08T11:00:00.000Z", Row(second)["run"]!["import_metadata"]!["source_recorded_at_utc"]!.GetValue<string>());
        var runId = CommitAll(service, second)["run_ids"]![0]!.GetValue<string>();
        var run = new RunRepository(fixture.Database).Get(runId)!;
        Assert.Null(run.Reflection);
        Assert.Equal("2026-10-08 19:00:00", run.ImportMetadata!.SourceRecordedAt);

        var cleared = Row(preview)["candidate"]!.DeepClone().AsObject();
        cleared["source_recorded_at"] = null;
        var third = service.PreviewSource("JSON", rows: new JsonArray(cleared), timeZone: "+08:00");
        Assert.Null(Row(third)["run"]!["import_metadata"]!["source_recorded_at"]);
        Assert.Null(Row(third)["run"]!["import_metadata"]!["source_recorded_at_utc"]);
    }

    [Fact]
    public void SourceDateOnlyKeepsOriginalDateWithoutCreatingGameOrUtcMidnight()
    {
        using var fixture = new TestDatabase();
        var candidate = History(); candidate["source_recorded_at"] = "2026-10-08";
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(candidate), timeZone: "+08:00");
        Assert.Equal("new", Status(preview));
        var runId = CommitAll(service, preview)["run_ids"]![0]!.GetValue<string>();
        var run = new RunRepository(fixture.Database).Get(runId)!;
        Assert.Equal("2026-10-08", run.ImportMetadata!.SourceRecordedAt);
        Assert.Null(run.ImportMetadata.SourceRecordedAtUtc);
        Assert.Null(run.EnteredAtUtc);
        Assert.Null(run.EndedAtUtc);
        Assert.Equal(0, new StatisticsRepository(fixture.Database, fixture.Settings()).GetDashboard().CompletedCount);
    }

    [Fact]
    public void NativeStoredSourceUtcSurvivesADifferentCurrentImportTimezoneUntilRawIsEdited()
    {
        using var fixture = new TestDatabase();
        var candidate = History();
        candidate["source_recorded_at"] = "2026-10-08 20:30:00";
        candidate["import_metadata"] = new JsonObject
        {
            ["source_recorded_at"] = "2026-10-08 20:30:00", ["source_recorded_at_utc"] = "2026-10-08T20:30:00.000Z",
        };
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("JSON", rows: new JsonArray(candidate), timeZone: "+08:00");
        Assert.Equal("2026-10-08T20:30:00.000Z", Row(preview)["run"]!["import_metadata"]!["source_recorded_at_utc"]!.GetValue<string>());
        var edited = Row(preview)["candidate"]!.DeepClone().AsObject();
        edited["source_recorded_at"] = "2026-10-08 19:30:00";
        var second = service.PreviewSource("JSON", rows: new JsonArray(edited), timeZone: "+08:00");
        Assert.Equal("2026-10-08T11:30:00.000Z", Row(second)["run"]!["import_metadata"]!["source_recorded_at_utc"]!.GetValue<string>());
    }

    [Fact]
    public void PreviewDoesNotWriteAndUnknownHistoryKeepsSourceTimeAndRealReflection()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("SCREENSHOT", rows: new JsonArray(History()), timeZone: "+08:00", sourceName: "synthetic");
        Assert.Equal("new", Status(preview));
        Assert.True(Row(preview)["incomplete"]!.GetValue<bool>());
        foreach (var table in new[] { "mentor_runs", "run_reflections", "run_revisions", "run_import_metadata", "run_import_batches" })
            Assert.Equal(0, fixture.Count(table));
        var result = CommitAll(service, preview);
        var run = new RunRepository(fixture.Database).Get(result["run_ids"]![0]!.GetValue<string>())!;
        Assert.Null(run.EnteredAtUtc);
        Assert.Null(run.EndedAtUtc);
        Assert.Null(run.DurationMs);
        Assert.Equal(RunResult.Unknown, run.Result);
        Assert.Equal(ReflectionMood.Unknown, run.Reflection!.Mood);
        Assert.Equal("合成测试心得", run.Reflection.Text);
        Assert.Equal("2026-10-08 20:30:00", run.ImportMetadata!.SourceRecordedAt);
        Assert.Equal(new DateTimeOffset(2026, 10, 8, 12, 30, 0, TimeSpan.Zero), run.ImportMetadata.SourceRecordedAtUtc);
        Assert.Single(new RunRepository(fixture.Database).Query(new RunFilter { WithReflection = true }, null, 1, 50).Items);
        var stats = new StatisticsRepository(fixture.Database, fixture.Settings()).GetDashboard();
        Assert.Equal(0, stats.AttemptCount);
        Assert.Equal(0, stats.CompletedCount);
        Assert.Equal(1, fixture.Count("run_revisions"));
    }

    [Fact]
    public void ActualCompletionCanBeCorrectedWithoutInventingDurationAndKeepsProvenance()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("SCREENSHOT", rows: new JsonArray(History()), timeZone: "+08:00");
        var runId = CommitAll(service, preview)["run_ids"]![0]!.GetValue<string>();
        var changes = new RunChangeSet
        {
            Specified = new HashSet<string> { RunFields.Result, RunFields.PendingReview, RunFields.EnteredAtUtc, RunFields.EndedAtUtc, RunFields.DurationMs },
            Result = RunResult.Completed, PendingReview = false,
            EnteredAtUtc = fixture.Clock.UtcNow.AddMinutes(-3), EndedAtUtc = fixture.Clock.UtcNow, DurationMs = null,
        };
        fixture.Mutations().CorrectRun(new CorrectRunCommand(Id(), runId, 1, "补齐实际游戏事实", changes));
        var run = new RunRepository(fixture.Database).Get(runId)!;
        Assert.False(run.IsIncompleteImport);
        Assert.True(run.IsConfirmedMentor);
        Assert.Null(run.DurationMs);
        Assert.NotNull(run.ImportMetadata!.SourceRecordedAtUtc);
        var stats = new StatisticsRepository(fixture.Database, fixture.Settings()).GetDashboard();
        Assert.Equal(1, stats.AttemptCount);
        Assert.Equal(1, stats.CompletedCount);
        Assert.Equal(1, stats.AchievementProgress);
        Assert.Null(stats.AverageDurationMs);
        Assert.Equal(2, fixture.Count("run_revisions"));
    }

    [Fact]
    public void CompletionConfirmationWithoutActualEndpointsPreservesUnknownTimesAndAuditsDecision()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(History()), timeZone: "+08:00");
        var runId = CommitAll(service, preview)["run_ids"]![0]!.GetValue<string>();
        var changes = new RunChangeSet { Specified = new HashSet<string> { RunFields.Result }, Result = RunResult.Completed };
        fixture.Mutations().CorrectRun(new CorrectRunCommand(Id(), runId, 1, "确认完成", changes));
        var run = new RunRepository(fixture.Database).Get(runId)!;
        Assert.Equal(RunResult.Completed, run.Result);
        Assert.True(run.IsIncompleteImport);
        Assert.False(run.PendingReview);
        Assert.Null(run.EnteredAtUtc);
        Assert.Null(run.EndedAtUtc);
        Assert.Null(run.DurationMs);
        Assert.Equal(1, new StatisticsRepository(fixture.Database, fixture.Settings()).GetDashboard().CompletedCount);
        Assert.Equal(2, fixture.Count("run_revisions"));
    }

    [Fact]
    public void CompleteNativeRecordWithExplicitUnknownDurationStillCounts()
    {
        using var fixture = new TestDatabase();
        var run = TestDatabase.Run(durationMs: null);
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("JSON", rows: new JsonArray(Wire.Run(run)));
        Assert.False(Row(preview)["incomplete"]!.GetValue<bool>());
        CommitAll(service, preview);
        var stats = new StatisticsRepository(fixture.Database, fixture.Settings()).GetDashboard();
        Assert.Equal(1, stats.CompletedCount);
        Assert.Equal(1, stats.AchievementProgress);
        Assert.Null(stats.AverageDurationMs);
    }

    [Theory]
    [InlineData("CSV", false)]
    [InlineData("JSON", false)]
    [InlineData("CSV", true)]
    [InlineData("JSON", true)]
    public void NativeExportRoundTripDeduplicatesUuidDespiteFieldsAbsentFromCsv(string kind, bool territoryOnly)
    {
        using var fixture = new TestDatabase();
        var local = (territoryOnly ? TerritoryOnlyRun() : TestDatabase.Run()) with { Note = "仅 JSON 含此字段" };
        fixture.InsertRuns(local);
        var repository = new RunRepository(fixture.Database);
        var path = Path.Combine(Path.GetDirectoryName(fixture.Path)!, "export." + kind.ToLowerInvariant());
        var exporter = new RunExporter(repository, fixture.Clock, fixture.Database);
        if (kind == "CSV") exporter.ExportCsv(path, null, false); else exporter.ExportJson(path, null, false);
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource(kind, filePath: path);
        Assert.Equal("duplicate", Status(preview));
        Assert.Equal(1, CommitAll(service, preview)["duplicate_count"]!.GetValue<int>());
        Assert.Equal("仅 JSON 含此字段", repository.Get(local.RunId)!.Note);
        Assert.Equal(1, fixture.Count("mentor_runs"));
    }

    [Theory]
    [InlineData(false, null, 0)]
    [InlineData(false, 9, 1)]
    [InlineData(true, null, 1)]
    public void NativeJsonPreservesMentorConfirmationAndStatisticsAcrossDatabases(bool mentorConfirmed,
        int? rouletteId, int expectedCount)
    {
        using var source = new TestDatabase();
        using var target = new TestDatabase();
        var original = ImportCompleteRun(source, mentorConfirmed, rouletteId);
        Assert.False(original.IsIncompleteImport);
        Assert.Equal(mentorConfirmed, original.ImportMetadata!.MentorConfirmed);
        var originalStatistics = Dashboard(source);
        Assert.Equal(expectedCount == 1, original.IsConfirmedMentor);
        Assert.Equal(expectedCount, originalStatistics.CompletedCount);
        Assert.Equal(expectedCount, originalStatistics.AchievementProgress);

        var exportPath = Export(source);
        var exported = JsonNode.Parse(File.ReadAllText(exportPath))!.AsArray();
        Assert.Equal(mentorConfirmed, exported[0]!["import_metadata"]!["mentor_confirmed"]!.GetValue<bool>());

        var imported = ImportFile(target, exportPath);
        Assert.Equal(original.RunId, imported.RunId);
        Assert.False(imported.IsIncompleteImport);
        Assert.Equal(mentorConfirmed, imported.ImportMetadata!.MentorConfirmed);
        Assert.Equal(rouletteId, imported.MentorRouletteId);
        Assert.Equal(expectedCount == 1, imported.IsConfirmedMentor);
        var importedStatistics = Dashboard(target);
        Assert.Equal(originalStatistics.CompletedCount, importedStatistics.CompletedCount);
        Assert.Equal(originalStatistics.AchievementProgress, importedStatistics.AchievementProgress);
    }

    [Fact]
    public void LegacyNativeJsonWithoutMentorConfirmationKeepsExistingTrueDefault()
    {
        using var source = new TestDatabase();
        using var target = new TestDatabase();
        ImportCompleteRun(source, mentorConfirmed: true);
        var exportPath = Export(source);
        var exported = JsonNode.Parse(File.ReadAllText(exportPath))!.AsArray();
        Assert.True(exported[0]!["import_metadata"]!.AsObject().Remove("mentor_confirmed"));
        File.WriteAllText(exportPath, exported.ToJsonString(Wire.IndentedJsonOptions));

        var imported = ImportFile(target, exportPath);
        Assert.True(imported.ImportMetadata!.MentorConfirmed);
        Assert.False(imported.IsIncompleteImport);
        var statistics = Dashboard(target);
        Assert.Equal(1, statistics.CompletedCount);
        Assert.Equal(1, statistics.AchievementProgress);
    }

    private static MentorRun ImportCompleteRun(TestDatabase fixture, bool mentorConfirmed, int? rouletteId = null)
    {
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var candidate = new JsonObject
        {
            ["duty_name"] = "合成 JSON 往返副本",
            ["region"] = "CN",
            ["job_id"] = 19,
            ["matched_at_utc"] = "2026-09-04T00:59:50.000Z",
            ["entered_at_utc"] = "2026-09-04T01:00:00.000Z",
            ["ended_at_utc"] = "2026-09-04T01:02:00.000Z",
            ["result"] = "COMPLETED",
            ["mentor_confirmed"] = mentorConfirmed,
            ["mentor_roulette_id"] = rouletteId,
        };
        return Commit(fixture, service, service.PreviewSource("ROWS", rows: new JsonArray(candidate)));
    }

    private static MentorRun ImportFile(TestDatabase fixture, string exportPath)
    {
        var service = new RunImportService(fixture.Database, fixture.Clock);
        return Commit(fixture, service, service.PreviewSource("JSON", filePath: exportPath));
    }

    private static MentorRun Commit(TestDatabase fixture, RunImportService service, JsonObject preview)
    {
        var result = service.Commit(preview["preview_id"]!.GetValue<string>(), new[] { 1 },
            confirmOwnRecords: true, requestId: Guid.NewGuid().ToString("D"));
        Assert.Equal(1, result["imported_count"]!.GetValue<int>());
        var runId = result["run_ids"]![0]!.GetValue<string>();
        return new RunRepository(fixture.Database).Get(runId)!;
    }

    private static string Export(TestDatabase fixture)
    {
        var exportPath = Path.Combine(Path.GetDirectoryName(fixture.Path)!, "native-import-history.json");
        var exporter = new RunExporter(new RunRepository(fixture.Database), fixture.Clock, fixture.Database);
        Assert.Equal(1, exporter.ExportJson(exportPath, filter: null, overwrite: false).RowCount);
        return exportPath;
    }

    private static DashboardStatistics Dashboard(TestDatabase fixture) =>
        new StatisticsRepository(fixture.Database, fixture.Settings(), clock: fixture.Clock).GetDashboard();

    [Fact]
    public void AmbiguousLegacyUuidConflictsOnlyItsOwnRowWithoutNamingEitherRecord()
    {
        using var fixture = new TestDatabase();
        const string lower = "abcdef01-2345-4678-9abc-0123456789ab";
        var upper = lower.ToUpperInvariant();
        fixture.InsertRuns(TestDatabase.Run(lower), TestDatabase.Run(upper));
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("JSON", rows: new JsonArray(
            Wire.Run(TestDatabase.Run(upper)), CompletedRun(3)));

        Assert.Equal("conflict", Status(preview));
        Assert.Null(Row(preview)["matching_run_id"]);
        Assert.False(Row(preview)["can_import"]!.GetValue<bool>());
        Assert.Equal("new", Status(preview, 1));
        var result = CommitAll(service, preview);
        Assert.Equal(1, result["conflict_count"]!.GetValue<int>());
        Assert.Equal("conflict", Status(result));
        Assert.Null(Row(result)["run_id"]);
        Assert.Equal("imported", Status(result, 1));
        Assert.Equal(1, result["imported_count"]!.GetValue<int>());
        Assert.Equal(3, fixture.Count("mentor_runs"));
    }

    [Fact]
    public void RecheckAtCommitPreservesLocalUuidConflictAndImportsOtherSelectedRows()
    {
        using var fixture = new TestDatabase();
        var incoming = TestDatabase.Run();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var second = Wire.Run(TestDatabase.Run());
        var preview = service.PreviewSource("JSON", rows: new JsonArray(Wire.Run(incoming), second));
        fixture.InsertRuns(incoming with { Note = "本地更新" });
        var result = CommitAll(service, preview);
        Assert.Equal(1, result["conflict_count"]!.GetValue<int>());
        Assert.Equal(1, result["imported_count"]!.GetValue<int>());
        Assert.Equal("本地更新", new RunRepository(fixture.Database).Get(incoming.RunId)!.Note);
        Assert.Equal(2, fixture.Count("mentor_runs"));
        Assert.Equal(1, fixture.Count("run_revisions"));
    }

    [Fact]
    public void ExactSourceRetryAndDurableReceiptSurviveRestartButSimilarRowsRemainSeparate()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var rows = new JsonArray(History(), History());
        var preview = service.PreviewSource("SCREENSHOT", rows: rows, timeZone: "+08:00");
        var requestId = Id();
        var committed = CommitAll(service, preview, requestId);
        Assert.Equal(2, committed["imported_count"]!.GetValue<int>());
        fixture.Reopen();
        service = new RunImportService(fixture.Database, fixture.Clock);
        var replay = service.Commit(preview["preview_id"]!.GetValue<string>(), new[] { 1, 2 }, true, requestId);
        Assert.True(replay["replayed"]!.GetValue<bool>());
        Assert.Equal(committed["run_ids"]!.ToJsonString(), replay["run_ids"]!.ToJsonString());
        Assert.Equal(ErrorCodes.IdempotencyConflict, Assert.Throws<CollectorException>(() =>
            service.Commit(preview["preview_id"]!.GetValue<string>(), new[] { 1 }, true, requestId)).Code);
        var next = service.PreviewSource("SCREENSHOT", rows: rows, timeZone: "+08:00");
        Assert.All(next["rows"]!.AsArray(), row => Assert.Equal("duplicate", row!["status"]!.GetValue<string>()));
        Assert.Equal(2, fixture.Count("mentor_runs"));
        Assert.Equal(2, fixture.Count("run_revisions"));
    }

    [Fact]
    public void BusyRetrySnapshotSeesAnotherConnectionsUppercaseCommitBeforeWriterRefresh()
    {
        using var fixture = new TestDatabase();
        using var other = MentorRecorder.Collector.Storage.SqliteDatabase.Open(fixture.Path, fixture.Clock);
        var service = new RunImportService(other, fixture.Clock);
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(History()), timeZone: "+08:00");
        const string key = "789ABCDE-2222-4333-8444-555555555555";
        CommitAll(service, preview, key);
        fixture.Database.ReadSnapshot((snapshot, tx) =>
        {
            var receipts = new IdempotencyRepository(snapshot, fixture.Clock);
            Assert.True(receipts.IsFinishedImportCommit(key, tx));
            Assert.True(receipts.IsFinishedImportCommit(key.ToLowerInvariant(), tx));
            return true;
        });
    }

    [Fact]
    public void LegacyImportReceiptCannotOverrideAnExactMutationKey()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(History()), timeZone: "+08:00");
        const string key = "789abcde-2222-4333-8444-555555555555";
        CommitAll(service, preview, key);
        Assert.True(CommitAll(service, preview, key.ToUpperInvariant())["replayed"]!.GetValue<bool>());
        // Historical data can have separate receipts for the two spellings.
        fixture.Database.RunInTransaction(tx => new IdempotencyRepository(fixture.Database, fixture.Clock)
            .Store(key.ToUpperInvariant(), "CreateManualRun", "{}", tx));
        Assert.Equal(ErrorCodes.IdempotencyConflict,
            Assert.Throws<CollectorException>(() => CommitAll(service, preview, key.ToUpperInvariant())).Code);
        Assert.True(CommitAll(service, preview, key)["replayed"]!.GetValue<bool>());
    }

    [Fact]
    public void ReplayOfCommittedPreviewRejectsAKeyOwnedByAnotherImportOrMutation()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var first = service.PreviewSource("ROWS", rows: new JsonArray(History()), timeZone: "+08:00");
        var second = service.PreviewSource("ROWS", rows: new JsonArray(History("第二条心得")), timeZone: "+08:00");
        var original = CommitAll(service, first, Id());
        var otherImport = Id();
        CommitAll(service, second, otherImport);
        var otherMutation = Id();
        var runId = original["run_ids"]![0]!.GetValue<string>();
        var change = new RunChangeSet { Specified = new HashSet<string> { RunFields.Note }, Note = "保留更正" };
        fixture.Mutations().CorrectRun(new CorrectRunCommand(otherMutation, runId, 1, "测试编号归属", change));

        foreach (var key in new[] { otherImport, otherMutation })
            Assert.Equal(ErrorCodes.IdempotencyConflict,
                Assert.Throws<CollectorException>(() => CommitAll(service, first, key)).Code);
        var replay = CommitAll(service, first, Id());
        Assert.True(replay["replayed"]!.GetValue<bool>());
        Assert.True(JsonNode.DeepEquals(original["run_ids"], replay["run_ids"]));
        Assert.Equal(2, fixture.Count("mentor_runs"));
    }

    [Fact]
    public async Task PreviewReadsCommittedSnapshotWhileWriterHasUncommittedRun()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var run = TestDatabase.Run();
        var inserted = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        using var finish = new ManualResetEventSlim();
        var writer = Task.Run(() => fixture.Database.RunLiveCaptureTransaction(tx =>
        {
            new RunRepository(fixture.Database).Insert(run, tx);
            inserted.SetResult();
            Assert.True(finish.Wait(TimeSpan.FromSeconds(30)));
        }));

        JsonObject preview;
        try
        {
            await inserted.Task.WaitAsync(TimeSpan.FromSeconds(10));
            using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(10));
            preview = service.PreviewSource("ROWS", rows: new JsonArray(Wire.Run(run)), cancellationToken: timeout.Token);
            Assert.Equal("new", preview["rows"]![0]!["status"]!.GetValue<string>());
        }
        finally
        {
            finish.Set();
            await writer;
        }
        Assert.Equal(1, CommitAll(service, preview)["duplicate_count"]!.GetValue<int>());
        Assert.Equal(1, fixture.Count("mentor_runs"));
    }

    [Fact]
    public void ImportRequestIdentityIsReservedAcrossExistingMutationsAndRetentionPruning()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var requestId = Id();
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(History()), timeZone: "+08:00");
        var runId = CommitAll(service, preview, requestId)["run_ids"]![0]!.GetValue<string>();
        var change = new RunChangeSet { Specified = new HashSet<string> { RunFields.Note }, Note = "不可写入" };
        var mutations = fixture.Mutations();
        Assert.Equal(ErrorCodes.IdempotencyConflict, Assert.Throws<CollectorException>(() =>
            mutations.CorrectRun(new CorrectRunCommand(requestId, runId, 1, "测试编号复用", change))).Code);
        using (var command = fixture.Database.CreateCommand())
        {
            command.CommandText = "DELETE FROM ipc_idempotency";
            command.ExecuteNonQuery();
        }
        Assert.Equal(ErrorCodes.IdempotencyConflict, Assert.Throws<CollectorException>(() =>
            mutations.CorrectRun(new CorrectRunCommand(requestId, runId, 1, "测试编号复用", change))).Code);
        Assert.Null(new RunRepository(fixture.Database).Get(runId)!.Note);
        Assert.Equal(1, fixture.Count("run_revisions"));
    }

    [Theory]
    [InlineData(1037, 2, "CN", -60, "possible_duplicate")]
    [InlineData(1037, 2, "CN", 60, "possible_duplicate")]
    [InlineData(1037, 2, "CN", 61, "new")]
    [InlineData(1037, 2, "TC", 0, "new")]
    [InlineData(1037, 2, "UNKNOWN", 0, "possible_duplicate")]
    [InlineData(792, 600, "CN", 0, "new")]
    public void NearbyAutomaticRunRequiresUniqueTerritoryInItsOwnRegion(int territory, int content,
        string region, int seconds, string expected)
    {
        using var fixture = new TestDatabase();
        var local = TestDatabase.Run(source: RunSource.AutoNetwork, contentId: null) with { TerritoryId = territory };
        fixture.InsertRuns(local);
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var incoming = new JsonObject
        {
            ["region"] = region, ["content_id"] = content,
            ["entered_at_utc"] = UtcTimestamp.ToText(local.EnteredAtUtc!.Value.AddSeconds(seconds)),
        };
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(incoming));
        Assert.Equal(expected, Status(preview));
        Assert.Equal(expected == "new" ? null : local.RunId, Row(preview)["matching_run_id"]?.GetValue<string>());
    }

    [Theory]
    [InlineData("territory_id", 1037, "content_id", 2, true)]
    [InlineData("content_id", 2, "territory_id", 1037, true)]
    [InlineData("territory_id", 792, "content_id", 600, false)]
    [InlineData("territory_id", 792, "territory_id", 792, false)]
    [InlineData("territory_id", 7000001, "territory_id", 7000002, false)]
    public void BatchTwinsRequireAnIdentifiableDutyInEitherOrder(string firstField, int firstId,
        string secondField, int secondId, bool twins)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        static JsonObject Candidate(string field, int id) => new()
        {
            ["region"] = "CN", [field] = id, ["entered_at_utc"] = "2026-09-01T08:00:00.000Z",
        };
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(
            Candidate(firstField, firstId), Candidate(secondField, secondId)));
        Assert.Equal("new", Status(preview));
        Assert.Equal(twins ? "possible_duplicate" : "new", Status(preview, 1));
        Assert.Equal(twins ? Row(preview)["run"]!["run_id"]!.GetValue<string>() : null,
            Row(preview, 1)["matching_run_id"]?.GetValue<string>());
        Assert.True(Row(preview, 1)["can_import"]!.GetValue<bool>());
    }

    [Fact]
    public void IncomingTerritoryAloneFindsExplicitLocalDuty()
    {
        using var fixture = new TestDatabase();
        var local = TestDatabase.Run(contentId: 2);
        fixture.InsertRuns(local);
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var incoming = new JsonObject
        {
            ["region"] = "CN", ["territory_id"] = 1037, ["entered_at_utc"] = UtcTimestamp.ToText(local.EnteredAtUtc!.Value),
        };
        Assert.Equal("possible_duplicate", Status(service.PreviewSource("ROWS", rows: new JsonArray(incoming))));
    }

    private static MentorRun TerritoryOnlyRun()
    {
        var duty = DutyCatalog.Default.FindUniqueByTerritory(1037, Region.Cn)!;
        return TestDatabase.Run(source: RunSource.AutoNetwork, contentId: null) with
        {
            TerritoryId = 1037, DutyName = duty.LocalizedName, DutyCategory = duty.DutyCategory,
        };
    }

    [Fact]
    public void NativeTerritoryOnlyRunDeduplicatesWithoutMaskingChangedFacts()
    {
        using var fixture = new TestDatabase();
        var local = TerritoryOnlyRun();
        fixture.InsertRuns(local);
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var row = Wire.Run(local);
        string ReadStatus() => Status(service.PreviewSource("JSON", text: new JsonArray(row.DeepClone()).ToJsonString()));
        Assert.Null(row["content_id"]);
        Assert.Equal("duplicate", ReadStatus());
        row["content_id"] = 2;
        Assert.Equal("duplicate", ReadStatus());
        row["content_id"] = 4;
        Assert.Equal("conflict", ReadStatus());
        row["content_id"] = null;
        row["territory_id"] = 792;
        Assert.Equal("conflict", ReadStatus());
        row["territory_id"] = local.TerritoryId;
        row["result"] = "LEFT_OR_ABANDONED";
        Assert.Equal("conflict", ReadStatus());
        Assert.Equal(1, fixture.Count("mentor_runs"));
    }

    [Fact]
    public void MerelySimilarRecordRequiresSelectionAndIsNeverAutomaticallyMerged()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        CommitAll(service, service.PreviewSource("SCREENSHOT", rows: new JsonArray(History()), timeZone: "+08:00"));
        var next = service.PreviewSource("SCREENSHOT", rows: new JsonArray(History("另一条合成心得")), timeZone: "+08:00");
        Assert.Equal("possible_duplicate", Status(next));
        Assert.True(Row(next)["can_import"]!.GetValue<bool>());
        Assert.Equal(1, CommitAll(service, next)["imported_count"]!.GetValue<int>());
        Assert.Equal(2, fixture.Count("mentor_runs"));
    }

    [Fact]
    public void AnyInvalidSelectedRowRefusesTheWholeBatch()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var bad = History(); bad["duration_ms"] = "12:30";
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(History(), bad), timeZone: "+08:00");
        Assert.Equal("invalid", Status(preview, 1));
        Assert.Throws<CollectorException>(() => CommitAll(service, preview));
        Assert.Equal(0, fixture.Count("mentor_runs"));
        Assert.Equal(0, fixture.Count("run_import_batches"));
    }

    [Fact]
    public void DatabaseFailureOnSecondRowRollsBackRunsReflectionsAuditMetadataAndReceipt()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var first = History(); first["duty_name"] = "first";
        var second = History(); second["duty_name"] = "second";
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(first, second), timeZone: "+08:00");
        using (var command = fixture.Database.CreateCommand())
        {
            command.CommandText = "CREATE TRIGGER fail_second_import BEFORE INSERT ON mentor_runs WHEN NEW.duty_name='second' BEGIN SELECT RAISE(ABORT,'synthetic failure'); END;";
            command.ExecuteNonQuery();
        }
        Assert.Throws<SqliteException>(() => CommitAll(service, preview));
        foreach (var table in new[] { "mentor_runs", "run_reflections", "run_revisions", "run_import_metadata", "run_import_batches" })
            Assert.Equal(0, fixture.Count(table));
    }

    [Fact]
    public async Task ImportYieldsAfterTheFirstInsertAndRetriesWithoutPartialRowsOrReceipts()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(History("first"), History("second")),
            timeZone: "+08:00");
        var requestId = Id();
        using var firstInsert = new ManualResetEventSlim();
        using var command = fixture.Database.CreateCommand();
        command.Connection!.CreateFunction("await_capture", () =>
        {
            firstInsert.Set();
            if (!SpinWait.SpinUntil(() => fixture.Database.IsLiveCaptureWaiting, TimeSpan.FromSeconds(10)))
                throw new TimeoutException("Expected a waiting live capture writer.");
            Thread.Sleep(SqliteDatabase.LiveCaptureYieldAfterMs + 50);
            return 0L;
        });
        command.CommandText = "CREATE TEMP TRIGGER wait_on_import AFTER INSERT ON mentor_runs BEGIN SELECT await_capture(); END;";
        command.ExecuteNonQuery();

        var importing = Task.Run(() => CommitAll(service, preview, requestId));
        Assert.True(firstInsert.Wait(TimeSpan.FromSeconds(10)));
        fixture.Database.RunLiveCaptureTransaction(_ => { });
        var refused = await Assert.ThrowsAsync<CollectorException>(async () => { await importing; });
        // The import's own sentence, not the history batch's (audit 2026-12-02, I3-1).
        Assert.Equal((ErrorCodes.DbBusy, true, "import.commit.yielded_to_recording"),
            (refused.Code, refused.Retryable, refused.Text?.Key));
        foreach (var table in new[] { "mentor_runs", "run_reflections", "run_import_metadata", "run_revisions", "run_import_batches", "ipc_idempotency" })
            Assert.Equal(0, fixture.Count(table));

        command.CommandText = "DROP TRIGGER temp.wait_on_import;";
        command.ExecuteNonQuery();
        Assert.Equal(2, CommitAll(service, preview, requestId)["imported_count"]!.GetValue<int>());
        Assert.True(CommitAll(service, preview, requestId)["replayed"]!.GetValue<bool>());
        Assert.Equal(2, fixture.Count("mentor_runs"));
    }

    [Theory]
    [InlineData("2026-10-08 20:30")]
    [InlineData(null)]
    public void BackupImportPreservesStoredSourceUtcInAnotherZone(string? rawClock)
    {
        using var source = new TestDatabase();
        using var target = new TestDatabase();
        var original = History();
        original.Remove("source_recorded_at");
        if (rawClock is not null) original["source_recorded_at"] = rawClock;
        original["source_recorded_at_utc"] = "2026-10-08T12:30:00.000Z";
        original["entered_at_utc"] = "2026-10-08T11:00:00.000Z";
        original["ended_at_utc"] = "2026-10-08T11:30:00.000Z";
        var sourceService = new RunImportService(source.Database, source.Clock);
        var stored = Commit(source, sourceService,
            sourceService.PreviewSource("ROWS", rows: new JsonArray(original), timeZone: "+08:00"));
        var path = Path.Combine(Path.GetDirectoryName(source.Path)!, "source-times.db");
        new BackupService(source.Database, source.Clock).CreateBackup(path);

        Assert.Equal("duplicate", Status(sourceService.PreviewSource("BACKUP", filePath: path, timeZone: "+09:00")));
        var targetService = new RunImportService(target.Database, target.Clock);
        var preview = targetService.PreviewSource("BACKUP", filePath: path, timeZone: "+09:00");
        var restored = Commit(target, targetService, preview);
        Assert.NotNull(stored.ImportMetadata!.SourceRecordedAtUtc);
        Assert.Equal(rawClock, restored.ImportMetadata!.SourceRecordedAt);
        Assert.Equal(stored.ImportMetadata.SourceRecordedAtUtc, restored.ImportMetadata.SourceRecordedAtUtc);
        Assert.Equal(stored.EnteredAtUtc, restored.EnteredAtUtc);
        Assert.Equal(stored.EndedAtUtc, restored.EndedAtUtc);

        var edited = Row(preview)["candidate"]!.DeepClone().AsObject();
        edited["source_recorded_at"] = "2026-10-08 19:00";
        var checkedEdit = targetService.PreviewSource("BACKUP", rows: new JsonArray(edited), timeZone: "+09:00");
        Assert.Equal("2026-10-08T10:00:00.000Z", Row(checkedEdit)["run"]!["import_metadata"]!["source_recorded_at_utc"]!.GetValue<string>());
    }

    [Fact]
    public void BackupReadsOnlyPersonalHistoryAndDoesNotChangeSourceOrLocalSettings()
    {
        using var source = new TestDatabase();
        source.Settings();
        using (var command = source.Database.CreateCommand())
        {
            command.CommandText = "UPDATE character_profiles SET baseline_completed_count = 300";
            command.ExecuteNonQuery();
        }
        // Audit 2026-11-20 H2-1: a note is stored as typed, surrounding whitespace included.
        source.InsertRuns(TestDatabase.Run() with { Note = " 带空格的备注 " });
        var path = Path.Combine(Path.GetDirectoryName(source.Path)!, "backup.db");
        new BackupService(source.Database, source.Clock).CreateBackup(path);
        var before = SHA256.HashData(File.ReadAllBytes(path));
        using var target = new TestDatabase();
        var settings = target.Settings();
        var baseline = settings.GetAchievementSettings();
        var service = new RunImportService(target.Database, target.Clock);
        CommitAll(service, service.PreviewSource("BACKUP", filePath: path));
        Assert.Equal(before, SHA256.HashData(File.ReadAllBytes(path)));
        Assert.Equal(baseline, settings.GetAchievementSettings());
        Assert.Equal(0, target.Count("capture_sessions"));
        Assert.Equal(1, target.Count("mentor_runs"));
        var imported = new RunRepository(target.Database).Query(null, null, 1, 50).Items.Single();
        Assert.Null(imported.CaptureSessionId);
        Assert.Null(imported.ProtocolProfileId);
        Assert.Null(imported.GameBuild);

        // Audit 2026-11-10 H2-1: read back into the database it was taken from, an unchanged
        // recorded run is the same record, not one that differs from the backup.
        var same = new RunImportService(source.Database, source.Clock).PreviewSource("BACKUP", filePath: path);
        Assert.Equal("duplicate", Status(same));
    }

    [Theory]
    [InlineData("{}", null)]
    [InlineData("{\"warnings\":[\"unknown headers\"]}", null)]
    [InlineData("{\"reflection\":{\"mood\":\"good\"}}", null)]
    [InlineData("{\"entered_at_utc\":\"2026-10-08\",\"ended_at_utc\":\"2026-10-09\"}", "+08:00")]
    [InlineData("{\"source_recorded_at\":\"2026-10-08 20:30\"}", null)]
    [InlineData("{\"source_recorded_at\":\"2026-10-08 20:30\"}", "not-a-zone")]
    public void EmptyOrAmbiguousCandidateIsInvalidWithoutInventedFacts(string json, string? zone)
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("ROWS", rows: new JsonArray(JsonNode.Parse(json)), timeZone: zone);
        Assert.Equal("invalid", Status(preview));
        Assert.False(Row(preview)["can_import"]!.GetValue<bool>());
        Assert.Equal(0, fixture.Count("mentor_runs"));
    }

    [Fact]
    public void OversizedChinesePreviewReturnsTypedBatchErrorBeforeCachingOrWriting()
    {
        using var fixture = new TestDatabase();
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var rows = new JsonArray(Enumerable.Range(0, 700).Select(_ => (JsonNode)History(new string('中', 2000))).ToArray());
        var error = Assert.Throws<CollectorException>(() => service.PreviewSource("SCREENSHOT", rows: rows, timeZone: "+08:00"));
        Assert.Equal(ErrorCodes.BadRequest, error.Code);
        Assert.Contains("分", error.Message);
        Assert.Equal(0, fixture.Count("mentor_runs"));
        Assert.Equal(0, fixture.Count("run_import_batches"));
    }

    /// <summary>
    /// The baseline is what the game showed before this software was installed, so history imported
    /// from a spreadsheet or a screenshot of that time is already inside it. When the user says so, the
    /// commit deducts exactly the imported completions the progress would otherwise add a second time:
    /// a completion excluded from the goal and an unknown outcome are not deducted, whereas a
    /// reviewed completion with unknown game endpoints is counted and deducted normally.
    /// </summary>
    [Fact]
    public void DeductingFromBaselineRemovesOnlyTheImportedCompletionsThatCountAndRecordsWhy()
    {
        using var fixture = new TestDatabase();
        SetBaseline(fixture, 1500);
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var timeExempt = History("已确认通关，时间不详"); timeExempt["result"] = "COMPLETED";
        var rows = new JsonArray(CompletedRun(1), CompletedRun(2), CompletedRun(3, contributesToGoal: false), History(), timeExempt);
        var preview = service.PreviewSource("JSON", rows: rows, timeZone: "+08:00");
        Assert.All(preview["rows"]!.AsArray(), row => Assert.True(row!["can_import"]!.GetValue<bool>()));
        var requestId = Id();
        var committed = service.Commit(preview["preview_id"]!.GetValue<string>(), new[] { 1, 2, 3, 4, 5 }, true, requestId, deductFromBaseline: true);
        Assert.Equal(5, committed["imported_count"]!.GetValue<int>());
        Assert.Equal(3, committed["baseline_deducted_count"]!.GetValue<int>());
        Assert.Equal(1497, committed["baseline_completed_count"]!.GetValue<int>());
        var settings = fixture.Settings();
        var stats = new StatisticsRepository(fixture.Database, settings).GetDashboard();
        Assert.Equal(1497, stats.BaselineCompletedCount);
        Assert.Equal(4, stats.CompletedCount);
        Assert.Equal(1500, stats.AchievementProgress);
        var audit = Assert.Single(settings.ReadBaselineAudit());
        Assert.Equal(requestId, audit.RequestId);
        Assert.Equal(1497, audit.BaselineCompletedCount);
        Assert.Contains("导入 3 条", audit.Reason, StringComparison.Ordinal);
    }

    [Fact]
    public void DeductionStopsAtZeroAndTheChoiceBelongsToTheRetryIdentity()
    {
        using var fixture = new TestDatabase();
        SetBaseline(fixture, 1);
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("JSON", rows: new JsonArray(CompletedRun(1), CompletedRun(2)));
        var previewId = preview["preview_id"]!.GetValue<string>();
        var requestId = Id();
        var committed = service.Commit(previewId, new[] { 1, 2 }, true, requestId, deductFromBaseline: true);
        Assert.Equal(1, committed["baseline_deducted_count"]!.GetValue<int>());
        Assert.Equal(0, committed["baseline_completed_count"]!.GetValue<int>());
        Assert.Contains("扣到 0", Assert.Single(fixture.Settings().ReadBaselineAudit()).Reason, StringComparison.Ordinal);
        var replay = service.Commit(previewId, new[] { 1, 2 }, true, requestId, deductFromBaseline: true);
        Assert.True(replay["replayed"]!.GetValue<bool>());
        Assert.Equal(1, replay["baseline_deducted_count"]!.GetValue<int>());
        Assert.Equal(ErrorCodes.IdempotencyConflict, Assert.Throws<CollectorException>(() =>
            service.Commit(previewId, new[] { 1, 2 }, true, requestId)).Code);
        Assert.Equal(0, fixture.Settings().GetAchievementSettings().BaselineCompletedCount);
        Assert.Equal(2, new StatisticsRepository(fixture.Database, fixture.Settings()).GetDashboard().AchievementProgress);
    }

    /// <summary>
    /// With several characters in a region the player says whose history a file is. The records go to
    /// that character, the deduction comes out of that character's baseline, and nobody else's numbers
    /// move; records of another region go to that region's current character as before.
    /// </summary>
    [Fact]
    public void ImportedRecordsGoToTheNamedCharacterAndTheDeductionComesFromItsBaseline()
    {
        using var fixture = new TestDatabase();
        SetBaseline(fixture, 1500);
        var settings = fixture.Settings();
        var main = settings.Profiles.FindCurrent(Region.Cn)!.ProfileId;
        var alt = fixture.Database.RunInTransaction(tx => settings.Profiles.Insert(Region.Cn, "小号", 2000, 40, false, tx)).ProfileId;
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var traditional = CompletedRun(3); traditional["region"] = "TC";
        var preview = service.PreviewSource("JSON", rows: new JsonArray(CompletedRun(1), CompletedRun(2), traditional));
        var previewId = preview["preview_id"]!.GetValue<string>();
        var requestId = Id();

        var committed = service.Commit(previewId, new[] { 1, 2, 3 }, true, requestId, deductFromBaseline: true, profileId: alt);

        var runs = new RunRepository(fixture.Database);
        var owners = committed["run_ids"]!.AsArray().Select(id => runs.Get(id!.GetValue<string>())!)
            .ToDictionary(run => run.RunId, run => (run.Region, run.ProfileId));
        Assert.Equal(2, owners.Values.Count(owner => owner == (Region.Cn, alt)));
        Assert.Contains((Region.Tc, settings.Profiles.FindCurrent(Region.Tc)!.ProfileId), owners.Values);
        var adjustment = committed["baseline_adjustments"]!.AsArray().Single(row => row!["region"]!.GetValue<string>() == "CN")!;
        Assert.Equal((alt, 2, 38), (adjustment["profile_id"]!.GetValue<long>(),
            adjustment["baseline_deducted_count"]!.GetValue<int>(), adjustment["baseline_completed_count"]!.GetValue<int>()));
        var progress = new StatisticsRepository(fixture.Database, settings).GetProfiles()
            .ToDictionary(value => value.Profile.ProfileId, value => (value.Profile.BaselineCompletedCount, value.AchievementProgress));
        Assert.Equal((1500, 1500), progress[main]);
        Assert.Equal((38, 40), progress[alt]);
        // The character is part of what was committed: the same request for another one is another commit.
        Assert.Equal(ErrorCodes.IdempotencyConflict, Assert.Throws<CollectorException>(() =>
            service.Commit(previewId, new[] { 1, 2, 3 }, true, requestId, deductFromBaseline: true)).Code);
        var later = service.PreviewSource("JSON", rows: new JsonArray(CompletedRun(5)))["preview_id"]!.GetValue<string>();
        Assert.Equal(ErrorCodes.NotFound, Assert.Throws<CollectorException>(() =>
            service.Commit(later, new[] { 1 }, true, Id(), profileId: 9999)).Code);
    }

    [Fact]
    public void WithoutTheChoiceImportsAddOnTopOfTheBaselineAndDuplicatesNeverDeduct()
    {
        using var fixture = new TestDatabase();
        SetBaseline(fixture, 10);
        var service = new RunImportService(fixture.Database, fixture.Clock);
        var rows = new JsonArray(CompletedRun(1));
        var first = CommitAll(service, service.PreviewSource("JSON", rows: rows));
        Assert.Equal(0, first["baseline_deducted_count"]!.GetValue<int>());
        Assert.Equal(10, first["baseline_completed_count"]!.GetValue<int>());
        Assert.Equal(11, new StatisticsRepository(fixture.Database, fixture.Settings()).GetDashboard().AchievementProgress);
        var again = service.PreviewSource("JSON", rows: rows);
        Assert.Equal("duplicate", Status(again));
        var second = service.Commit(again["preview_id"]!.GetValue<string>(), new[] { 1 }, true, Id(), deductFromBaseline: true);
        Assert.Equal(0, second["imported_count"]!.GetValue<int>());
        Assert.Equal(1, second["duplicate_count"]!.GetValue<int>());
        Assert.Equal(0, second["baseline_deducted_count"]!.GetValue<int>());
        Assert.Equal(10, fixture.Settings().GetAchievementSettings().BaselineCompletedCount);
        Assert.Empty(fixture.Settings().ReadBaselineAudit());
    }
}
