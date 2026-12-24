using System.Text.Json.Nodes;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Queries;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Storage.Mutations;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.IntegrationTests;

public sealed class HistoryBatchIpcTests
{
    private static JsonObject Manual() => new()
    {
        ["result"] = "COMPLETED", ["entered_at_utc"] = "2026-09-01T00:00:00.000Z",
        ["ended_at_utc"] = "2026-09-01T00:30:00.000Z", ["reason"] = "批量IPC验证", ["note"] = "permanent-body-secret",
    };
    private static JsonObject Batch(string action, params (string Id, int Revision)[] runs) => new()
    {
        ["action"] = action, ["reason"] = "批量IPC验证",
        ["runs"] = new JsonArray(runs.Select(run => (JsonNode)new JsonObject { ["run_id"] = run.Id, ["expected_revision"] = run.Revision }).ToArray()),
    };

    [Theory]
    [InlineData(0)]
    [InlineData(1)]
    public async Task RealPipe_CorrectRunMovesOneAutomaticRecordAndAccountsForItsCompletion(int overlap)
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();
        var run = SeedAutomaticRun(fixture.Host, Region.Global);
        var target = await CreateCorrectionTarget(client);
        var request = Correction(run, target, overlap);
        ContractSchema.Validate("$defs/CorrectRunRequest", request, "automatic region correction");
        var requestId = Guid.NewGuid().ToString("D");
        (await client.SendAsync("CorrectRun", request, requestId)).Require();
        (await client.SendAsync("CorrectRun", request.DeepClone().AsObject(), requestId)).Require();

        var moved = fixture.Host.Runs.Get(run.RunId)!;
        Assert.Equal(Region.Cn, moved.Region);
        Assert.Equal(target, moved.ProfileId);
        Assert.Equal(RunSource.AutoNetwork, moved.Source);
        Assert.Equal(run.CaptureSessionId, moved.CaptureSessionId);
        Assert.Equal(Region.Global, new CaptureSessionRepository(fixture.Host.Database).Get(moved.CaptureSessionId!)!.Region);
        Assert.Equal(run.Note, moved.Note);
        Assert.Equal(2, moved.Revision);
        var revision = fixture.Host.Revisions.GetAt(run.RunId, 2, transaction: null)!;
        Assert.Contains(revision.Changes, change => change.Field == "region" && Equals(change.OldValue, "GLOBAL"));
        Assert.Contains(revision.Changes, change => change.Field == "profile_id");
        Assert.Equal(0, fixture.Host.Statistics.GetDashboard(new RunFilter { ProfileId = run.ProfileId }).AchievementProgress);
        Assert.Equal(4 - overlap, fixture.Host.Statistics.GetDashboard(new RunFilter { ProfileId = target }).AchievementProgress);
        var profile = fixture.Host.Settings.Profiles.Find(target)!;
        Assert.Equal(3 - overlap, profile.BaselineCompletedCount);
        Assert.Equal(overlap, fixture.Host.Settings.ReadBaselineAudit(profile).Count(entry => entry.RequestId == requestId));
        // The region capture recognised was overruled (audit 2026-12-06, L1-1 / D1a-1).
        Assert.True(moved.ManuallyCorrected);
    }

    /// <summary>
    /// Audit 2026-12-06, L1-1 / D1a-1. Moving an automatic record to the region it was really played in
    /// overrules what capture recognised: the record is 已修正 and listed under that filter, also when the same
    /// save answers its pending review, and then it is not 已确认 (「没有改动它记录的东西」 would be untrue). The
    /// startup pass that re-derives the flag from the revisions keeps it.
    /// </summary>
    [Fact]
    public async Task RealPipe_CorrectingAnAutomaticRecordsRegionMarksItCorrectedNotConfirmed()
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();
        var run = SeedAutomaticRun(fixture.Host, Region.Global, pending: true);
        var target = await CreateCorrectionTarget(client);
        var request = Correction(run, target, overlap: 0);
        request["changes"]!["result"] = "COMPLETED";

        var corrected = (await client.SendAsync("CorrectRun", request)).Require()["run"]!;

        Assert.Equal("CN", corrected["region"]!.GetValue<string>());
        Assert.False(corrected["pending_review"]!.GetValue<bool>());
        Assert.True(corrected["manually_corrected"]!.GetValue<bool>());
        Assert.False(corrected["review_confirmed"]!.GetValue<bool>());
        var listed = fixture.Host.Runs.Query(new RunFilter { CorrectedOnly = true }, null, 1, 10);
        Assert.Equal(run.RunId, Assert.Single(listed.Items).RunId);
        Assert.Equal(0, CorrectedFlagMaintenance.Run(fixture.Host.Database));
        Assert.True(fixture.Host.Runs.Get(run.RunId)!.ManuallyCorrected);
    }

    [Theory]
    [InlineData("unfinished", ErrorCodes.BadRequest)]
    [InlineData("deleted", ErrorCodes.BadRequest)]
    [InlineData("wrong profile", ErrorCodes.BadRequest)]
    [InlineData("stale baseline", ErrorCodes.RevisionConflict)]
    [InlineData("stale revision", ErrorCodes.RevisionConflict)]
    [InlineData("duplicate", ErrorCodes.BadRequest)]
    [InlineData("territory duplicate", ErrorCodes.BadRequest)]
    [InlineData("duty edit", ErrorCodes.BadRequest)]
    [InlineData("invalid overlap", ErrorCodes.BadRequest)]
    public async Task RealPipe_AutomaticRegionCorrectionRejectsUnsafeChangesAtomically(string problem, string error)
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();
        var run = problem == "territory duplicate"
            ? SeedAutomaticRun(fixture.Host, Region.Global, contentId: null, territoryId: 1036)
            : SeedAutomaticRun(fixture.Host, Region.Global, finished: problem != "unfinished", deleted: problem == "deleted");
        var target = await CreateCorrectionTarget(client);
        var request = Correction(run, target, overlap: 1);
        var assignment = request["changes"]!["region_assignment"]!;
        switch (problem)
        {
            case "wrong profile": assignment["profile_id"] = run.ProfileId; break;
            case "stale baseline": assignment["expected_baseline"] = 2; break;
            case "stale revision": request["expected_revision"] = 2; break;
            case "duplicate": SeedAutomaticRun(fixture.Host, Region.Cn, target); break;
            case "territory duplicate": SeedAutomaticRun(fixture.Host, Region.Cn, target, contentId: 4); break;
            case "duty edit": request["changes"]!["content_id"] = 5; break;
            case "invalid overlap": request["changes"]!["contributes_to_goal"] = false; break;
        }

        Assert.Equal(error, (await client.SendAsync("CorrectRun", request)).ErrorCode);
        Assert.Equal(run.Region, fixture.Host.Runs.Get(run.RunId)!.Region);
        Assert.Equal(run.ProfileId, fixture.Host.Runs.Get(run.RunId)!.ProfileId);
        Assert.Equal(1, fixture.Host.Runs.Get(run.RunId)!.Revision);
        Assert.Equal(3, fixture.Host.Settings.Profiles.Find(target)!.BaselineCompletedCount);
    }

    /// <summary>
    /// Audit 2026-12-06, D1b-1. The record the capture is still following may have its result and end time corrected
    /// during the duty, after which the row no longer reads as unfinished; moving its region is still refused while the
    /// capture follows it, since the capture would go on writing it under the session's region. Only the live check
    /// in the dispatcher refuses this case. Once the duty is over the same correction is accepted.
    /// </summary>
    [Fact]
    public async Task RealPipe_RegionCorrectionOfTheRecordTheCaptureStillFollowsIsRefused()
    {
        const string gameBuild = "integration-region-while-followed";
        using var source = new MentorRecorder.Collector.Capture.FakeCaptureSource();
        await using var fixture = CaptureServerFixture.Start(
            CaptureFakes.Ready(source, gameBuild),
            SyntheticTraffic.Selector(SyntheticTraffic.VerifiedProfile("integration-region-while-followed", gameBuild)));
        await using var client = await fixture.ConnectAsync();
        var target = (await client.SendAsync("CreateCharacterProfile", new JsonObject
        {
            ["region"] = "GLOBAL", ["display_name"] = "国际服", ["goal_count"] = 100,
            ["baseline_completed_count"] = 3, ["make_current"] = false,
        })).Require()["profile_id"]!.GetValue<long>();
        Assert.True((await client.SendAsync("StartCapture")).Ok);
        source.PushRaw(SyntheticTraffic.IpcMessage(SyntheticTraffic.PopOpcode, SyntheticTraffic.Pop(42, 1001)));
        await fixture.WaitForCurrentRunAsync("MENTOR_MATCHED");
        source.PushRaw(SyntheticTraffic.IpcMessage(SyntheticTraffic.ZoneOpcode, SyntheticTraffic.Zone(2001, 1001, 3001)));
        var runId = (await fixture.WaitForCurrentRunAsync("ENTERED_DUTY"))["run"]!["run_id"]!.GetValue<string>();

        (await client.SendAsync("CorrectRun", new JsonObject
        {
            ["run_id"] = runId, ["expected_revision"] = fixture.Host.Runs.Get(runId)!.Revision, ["reason"] = "提前记下结果",
            ["changes"] = new JsonObject
            {
                ["result"] = "COMPLETED",
                ["ended_at_utc"] = DateTimeOffset.UtcNow.AddSeconds(1).ToString(
                    "yyyy-MM-dd'T'HH:mm:ss.fff'Z'", System.Globalization.CultureInfo.InvariantCulture),
            },
        })).Require();
        JsonObject RegionCorrection() => new()
        {
            ["run_id"] = runId, ["expected_revision"] = fixture.Host.Runs.Get(runId)!.Revision, ["reason"] = "核对实际区服",
            ["changes"] = new JsonObject
            {
                ["region_assignment"] = new JsonObject
                {
                    ["region"] = "GLOBAL", ["profile_id"] = target, ["expected_baseline"] = 3, ["baseline_overlap"] = 0,
                },
            },
        };

        var refused = await client.SendAsync("CorrectRun", RegionCorrection());

        Assert.Equal(ErrorCodes.BadRequest, refused.ErrorCode);
        Assert.Equal(MentorRecorder.Collector.Contracts.Texts.CollectorTexts.MutationAutomaticRegionNeedsFinished().Chinese,
            refused.ErrorMessage);
        Assert.Equal(Region.Cn, fixture.Host.Runs.Get(runId)!.Region);

        source.PushRaw(SyntheticTraffic.IpcMessage(SyntheticTraffic.ResultOpcode, SyntheticTraffic.Result(1)));
        await fixture.WaitForCurrentRunAsync("IDLE");
        var moved = (await client.SendAsync("CorrectRun", RegionCorrection())).Require()["run"]!;

        Assert.Equal("GLOBAL", moved["region"]!.GetValue<string>());
        Assert.Equal(target, moved["profile_id"]!.GetValue<long>());
        await client.SendAsync("StopCapture");
    }

    private static async Task<long> CreateCorrectionTarget(PipeClient client) =>
        (await client.SendAsync("CreateCharacterProfile", new JsonObject
        {
            ["region"] = "CN", ["display_name"] = "小号", ["goal_count"] = 100,
            ["baseline_completed_count"] = 3, ["make_current"] = false,
        })).Require()["profile_id"]!.GetValue<long>();

    private static JsonObject Correction(MentorRun run, long profileId, int overlap) => new()
    {
        ["run_id"] = run.RunId, ["expected_revision"] = 1, ["reason"] = "核对实际区服",
        ["changes"] = new JsonObject
        {
            ["region_assignment"] = new JsonObject
            {
                ["region"] = "CN", ["profile_id"] = profileId, ["expected_baseline"] = 3,
                ["baseline_overlap"] = overlap,
            },
        },
    };

    /// <param name="pending">A finished run whose outcome the software did not see: UNKNOWN, pending review.</param>
    private static MentorRun SeedAutomaticRun(CollectorHost host, Region region, long? profileId = null,
        bool finished = true, bool deleted = false, bool pending = false, int? contentId = 1,
        int? territoryId = null, string? dutyName = null) => host.Database.RunInTransaction(tx =>
    {
        var at = new DateTimeOffset(2026, 9, 1, 0, 0, 0, TimeSpan.Zero);
        var sessionId = Guid.NewGuid().ToString("D");
        new CaptureSessionRepository(host.Database).Insert(new CaptureSession
        {
            CaptureSessionId = sessionId, StartedAtUtc = at.AddMinutes(-1), Region = region,
            CollectorVersion = Program.Version, ProfileStatus = ProfileStatus.Unverified,
        }, tx);
        var run = new MentorRun
        {
            RunId = Guid.NewGuid().ToString("D"), Revision = 1, CaptureSessionId = sessionId,
            Source = RunSource.AutoNetwork, Region = region, ContentId = contentId, TerritoryId = territoryId,
            DutyName = dutyName, JobId = 19, MentorRouletteId = 42,
            ProfileId = profileId ?? host.Settings.GetAchievementSettings(tx, region).ProfileId,
            MatchedAtUtc = at, EnteredAtUtc = at, EndedAtUtc = finished ? at.AddMinutes(12) : null,
            Result = finished && !pending ? RunResult.Completed : RunResult.Unknown, ContributesToGoal = true,
            PendingReview = pending, Note = "原有备注", SoftDeleted = deleted, CreatedAtUtc = at, UpdatedAtUtc = at,
        };
        host.Runs.Insert(run, tx);
        host.Revisions.Append(new RunRevision
        {
            RevisionId = Guid.NewGuid().ToString("D"), RunId = run.RunId, Revision = 1,
            ChangedAtUtc = at, ChangeKind = ChangeKind.CreateAuto, Actor = RevisionActor.System, Changes = [],
        }, tx);
        return run;
    });

    [Theory]
    [InlineData(0)]
    [InlineData(1)]
    [InlineData(2)]
    public async Task RealPipe_RegionMigrationPreservesHistoryAndDeductsOnlyTheConfirmedOverlap(int overlap)
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();
        var manual = Manual();
        manual["region"] = "CN";
        var manualId = (await client.SendAsync("CreateManualRun", manual)).Require()["run_id"]!.GetValue<string>();
        var sourceProfile = fixture.Host.Runs.Get(manualId)!.ProfileId!.Value;
        var sourceBaseline = fixture.Host.Settings.Profiles.Find(sourceProfile)!.BaselineCompletedCount;
        (await client.SendAsync("CorrectRun", new JsonObject
        {
            ["run_id"] = manualId, ["expected_revision"] = 1, ["reason"] = "保留的原修订",
            ["changes"] = new JsonObject { ["note"] = "修订后的笔记" },
        })).Require();
        var sourceRow = new JsonObject
        {
            ["region"] = "CN", ["result"] = "COMPLETED", ["duty_name"] = "合成副本",
            ["source_key"] = "archived-20240607-1",
            ["source_recorded_at"] = "2024-06-07", ["reflection_text"] = "旧心得",
        };
        async Task<JsonObject> PreviewImport(JsonObject row) => (await client.SendAsync("PreviewRunImport", new JsonObject
        {
            ["source_kind"] = "JSON", ["rows"] = new JsonArray(row.DeepClone()),
        })).Require();
        var previewImport = await PreviewImport(sourceRow);
        var imported = (await client.SendAsync("CommitRunImport", new JsonObject
        {
            ["preview_id"] = previewImport["preview_id"]!.DeepClone(), ["row_numbers"] = new JsonArray(1),
            ["confirm_own_records"] = true,
        })).Require();
        var importedId = Assert.Single(imported["run_ids"]!.AsArray())!.GetValue<string>();
        var provenance = fixture.Host.Runs.Get(importedId)!.ImportMetadata;

        (await client.SendAsync("CreateCharacterProfile", new JsonObject
        {
            ["region"] = "GLOBAL", ["display_name"] = "海外", ["goal_count"] = 2000,
            ["baseline_completed_count"] = 1444, ["make_current"] = true,
        })).Require();
        var destination = fixture.Host.Settings.GetAchievementSettings(region: Region.Global).ProfileId!.Value;
        var payload = Batch("move_region", (manualId, 2), (importedId, 1));
        payload["region"] = "GLOBAL";
        payload["profile_id"] = destination;
        payload["expected_baseline"] = 1444;
        payload["baseline_overlap"] = overlap;
        var preview = (await client.SendAsync("PreviewRunRegionMigration", new JsonObject
        {
            ["region"] = "GLOBAL", ["profile_id"] = destination, ["runs"] = payload["runs"]!.DeepClone(),
        })).Require();
        ContractSchema.Validate("$defs/Responses/PreviewRunRegionMigration", preview, "move region preview");
        Assert.Equal("CN", preview["source_region"]!.GetValue<string>());
        Assert.Equal(2, preview["contributing_count"]!.GetValue<int>());
        Assert.Equal(1444, preview["target_baseline"]!.GetValue<int>());
        Assert.Equal(Region.Cn, fixture.Host.Runs.Get(importedId)!.Region);

        var requestId = Guid.NewGuid().ToString("D");
        var committed = (await client.SendAsync("BatchMutateRuns", payload, requestId)).Require();
        ContractSchema.Validate("$defs/Responses/BatchMutateRuns", committed, "move region result");
        Assert.Equal(2, committed["changed_count"]!.GetValue<int>());
        var replay = (await client.SendAsync("BatchMutateRuns", payload.DeepClone().AsObject(), requestId)).Require();
        Assert.True(replay["idempotent_replay"]!.GetValue<bool>());
        var movedManual = fixture.Host.Runs.Get(manualId)!;
        Assert.Equal("修订后的笔记", movedManual.Note);
        Assert.Equal(Region.Global, movedManual.Region);
        Assert.Equal(destination, movedManual.ProfileId);
        Assert.Equal(3, movedManual.Revision);
        var movedImport = fixture.Host.Runs.Get(importedId)!;
        Assert.Equal(provenance, movedImport.ImportMetadata);
        Assert.Equal("旧心得", movedImport.Reflection!.Text);
        Assert.Equal(Region.Global, movedImport.Region);
        Assert.Equal(destination, movedImport.ProfileId);
        var revisions = (await client.SendAsync("GetRunRevisions", new JsonObject { ["run_id"] = manualId }))
            .Require()["items"]!.AsArray();
        Assert.Equal(3, revisions.Count);
        Assert.Equal("保留的原修订", revisions[1]!["reason"]!.GetValue<string>());
        Assert.Contains(revisions[2]!["changes"]!.AsArray(), change =>
            change!["field"]!.GetValue<string>() == "region" && change["new_value"]!.GetValue<string>() == "GLOBAL");
        Assert.Equal(ErrorCodes.UndoNotAllowed, (await client.SendAsync("UndoRevision", new JsonObject
        {
            ["run_id"] = manualId, ["expected_revision"] = 3, ["reason"] = "不允许部分撤销",
        })).ErrorCode);
        Assert.Equal(sourceBaseline, fixture.Host.Settings.Profiles.Find(sourceProfile)!.BaselineCompletedCount);
        var movedProfile = fixture.Host.Settings.Profiles.Find(destination)!;
        Assert.Equal(1444 - overlap, movedProfile.BaselineCompletedCount);
        // The baseline audit records changes of the baseline: a move that leaves it alone writes none.
        var audits = fixture.Host.Settings.ReadBaselineAudit(movedProfile).Where(entry => entry.RequestId == requestId).ToArray();
        Assert.Equal(overlap > 0 ? 1 : 0, audits.Length);
        Assert.All(audits, entry => Assert.Equal(1444 - overlap, entry.BaselineCompletedCount));

        sourceRow["region"] = "GLOBAL";
        var reimport = await PreviewImport(sourceRow);
        Assert.Equal("duplicate", Assert.Single(reimport["rows"]!.AsArray())!["status"]!.GetValue<string>());
    }

    [Theory]
    [InlineData(1036, 4, 19, 0, true)]
    [InlineData(1036, null, 19, 0, true)] // Both records originally had only a name in common.
    [InlineData(792, 600, 19, 0, false)] // This territory hosts several duties.
    [InlineData(1036, 4, 21, 0, false)]
    [InlineData(1036, 4, 19, 1, false)] // Same match time, different entry time.
    public async Task RealPipe_RegionMigrationChecksUniqueTerritoryInPreviewAndCommit(
        int territoryId, int? contentId, int jobId, int enteredMinute, bool duplicate)
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();
        var target = await CreateCorrectionTarget(client);
        const string name = "天然要害沙斯塔夏溶洞";
        var existing = SeedAutomaticRun(fixture.Host, Region.Cn, target, contentId: null,
            territoryId: territoryId, dutyName: contentId is null ? name : null);
        var manual = Manual();
        manual["region"] = "GLOBAL";
        if (contentId is null)
        {
            manual["duty_name"] = name;
        }
        else
        {
            manual["content_id"] = contentId.Value;
            manual["matched_at_utc"] = "2026-09-01T00:00:00.000Z";
        }
        manual["job_id"] = jobId;
        manual["entered_at_utc"] = $"2026-09-01T00:0{enteredMinute}:00.000Z";
        var id = (await client.SendAsync("CreateManualRun", manual)).Require()["run_id"]!.GetValue<string>();
        var original = fixture.Host.Runs.Get(id)!;
        if (contentId is null)
        {
            Assert.Null(original.ContentId);
            Assert.Null(original.TerritoryId);
        }
        var payload = Batch("move_region", (id, 1));
        payload["region"] = "CN";
        payload["profile_id"] = target;
        payload["expected_baseline"] = 3;
        payload["baseline_overlap"] = 0;
        var preview = await client.SendAsync("PreviewRunRegionMigration", new JsonObject
        {
            ["region"] = "CN", ["profile_id"] = target, ["runs"] = payload["runs"]!.DeepClone(),
        });
        var commit = await client.SendAsync("BatchMutateRuns", payload);
        if (duplicate)
        {
            foreach (var response in new[] { preview, commit })
            {
                Assert.Equal(ErrorCodes.BadRequest, response.ErrorCode);
                Assert.Equal(CollectorTexts.HistoryRegionDuplicate().Chinese, response.ErrorMessage);
            }
            Assert.Equal(original, fixture.Host.Runs.Get(id));
            Assert.Equal(1, fixture.Host.Statistics.GetDashboard(new RunFilter { ProfileId = target }).CompletedCount);
        }
        else
        {
            preview.Require();
            Assert.Equal(1, commit.Require()["changed_count"]!.GetValue<int>());
            Assert.Equal(target, fixture.Host.Runs.Get(id)!.ProfileId);
        }
        Assert.Null(fixture.Host.Runs.Get(existing.RunId)!.ContentId);
        Assert.Equal(3, fixture.Host.Settings.Profiles.Find(target)!.BaselineCompletedCount);
    }

    [Theory]
    [InlineData(null, 1036, 1331)] // The two territories uniquely identify different duties.
    [InlineData(4, null, null)] // The observed id excludes a name-only match.
    public async Task RealPipe_RegionCorrectionDoesNotLetNamesOverrideDutyIdentities(
        int? targetContentId, int? targetTerritoryId, int? sourceTerritoryId)
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();
        var target = await CreateCorrectionTarget(client);
        const string name = "同名副本";
        SeedAutomaticRun(fixture.Host, Region.Cn, target, contentId: targetContentId,
            territoryId: targetTerritoryId, dutyName: name);
        var source = SeedAutomaticRun(fixture.Host, Region.Global, contentId: null,
            territoryId: sourceTerritoryId, dutyName: name);

        (await client.SendAsync("CorrectRun", Correction(source, target, overlap: 0))).Require();

        var moved = fixture.Host.Runs.Get(source.RunId)!;
        Assert.Equal(target, moved.ProfileId);
        Assert.Null(moved.ContentId);
        Assert.Equal(sourceTerritoryId, moved.TerritoryId);
    }

    [Fact]
    public async Task RealPipe_RegionMigrationRefusesDuplicateStaleAndExcessOverlapAtomically()
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();
        var original = Manual();
        original["region"] = "CN";
        original["content_id"] = 1;
        original["job_id"] = 19;
        var originalId = (await client.SendAsync("CreateManualRun", original)).Require()["run_id"]!.GetValue<string>();
        var twin = original.DeepClone().AsObject();
        twin["region"] = "GLOBAL";
        var twinId = (await client.SendAsync("CreateManualRun", twin)).Require()["run_id"]!.GetValue<string>();
        var targetProfile = fixture.Host.Runs.Get(twinId)!.ProfileId!.Value;
        var payload = Batch("move_region", (originalId, 1));
        payload["region"] = "GLOBAL";
        payload["profile_id"] = targetProfile;
        payload["expected_baseline"] = 0;
        payload["baseline_overlap"] = 0;
        Assert.Equal(ErrorCodes.BadRequest, (await client.SendAsync("BatchMutateRuns", payload.DeepClone().AsObject())).ErrorCode);
        Assert.Equal(Region.Cn, fixture.Host.Runs.Get(originalId)!.Region);

        payload["profile_id"] = (await client.SendAsync("CreateCharacterProfile", new JsonObject
        {
            ["region"] = "GLOBAL", ["display_name"] = "另一角色", ["goal_count"] = 2000,
            ["baseline_completed_count"] = 1,
        })).Require()["profile_id"]!.DeepClone();
        Assert.Equal(ErrorCodes.RevisionConflict, (await client.SendAsync("BatchMutateRuns", payload.DeepClone().AsObject())).ErrorCode);
        payload["expected_baseline"] = 1;
        payload["baseline_overlap"] = 2;
        Assert.Equal(ErrorCodes.BadRequest, (await client.SendAsync("BatchMutateRuns", payload)).ErrorCode);
        Assert.Equal(1, fixture.Host.Runs.Get(originalId)!.Revision);
        Assert.Equal(Region.Cn, fixture.Host.Runs.Get(originalId)!.Region);
    }

    [Fact]
    public async Task RealPipe_DeletedOnlyPagesCountsExportAndRestoreUseTheSameFilter()
    {
        await using var f = ServerFixture.Start();
        await using var client = await f.ConnectAsync();
        var ids = new List<string>();
        for (var i = 0; i < 3; i++)
            ids.Add((await client.SendAsync("CreateManualRun", Manual())).Require()["run_id"]!.GetValue<string>());
        (await client.SendAsync("BatchMutateRuns", Batch("soft_delete", (ids[0], 1), (ids[1], 1)))).Require();
        var deleted = new JsonObject { ["deleted_only"] = true };
        ContractSchema.Validate("$defs/RunFilter", deleted, "deleted-only filter");
        var found = new HashSet<string>();
        for (var page = 1; page <= 2; page++)
        {
            var listed = (await client.SendAsync("QueryRuns", new JsonObject
            {
                ["filter"] = deleted.DeepClone(), ["page"] = page, ["page_size"] = 1,
            })).Require();
            ContractSchema.Validate("$defs/Responses/QueryRuns", listed, "deleted-only page");
            Assert.Equal(2, listed["page_info"]!["total"]!.GetValue<int>());
            var item = Assert.Single(listed["items"]!.AsArray())!;
            Assert.True(item["soft_deleted"]!.GetValue<bool>());
            found.Add(item["run_id"]!.GetValue<string>());
        }
        Assert.Equal(2, found.Count);
        Assert.Contains(ids[0], found); Assert.Contains(ids[1], found);
        async Task<JsonObject> Query(JsonObject filter) => (await client.SendAsync("QueryRuns",
            new JsonObject { ["filter"] = filter, ["page"] = 1, ["page_size"] = 10 })).Require();
        Assert.Equal(1, (await Query(new JsonObject()))["page_info"]!["total"]!.GetValue<int>());
        Assert.Equal(3, (await Query(new JsonObject { ["include_deleted"] = true }))["page_info"]!["total"]!.GetValue<int>());
        Assert.Equal(2, (await Query(new JsonObject { ["include_deleted"] = true, ["deleted_only"] = true }))["page_info"]!["total"]!.GetValue<int>());
        Assert.Equal(0, (await Query(new JsonObject { ["deleted_only"] = true, ["text"] = "no-such-note" }))["page_info"]!["total"]!.GetValue<int>());
        var stats = (await client.SendAsync("GetResultStats", new JsonObject
        {
            ["filter"] = new JsonObject { ["deleted_only"] = true, ["include_deleted"] = true },
        })).Require();
        Assert.Equal(1, stats["attempt_count"]!.GetValue<int>());
        var target = Path.Combine(Path.GetDirectoryName(f.DatabasePath)!, "deleted.json");
        var output = (await client.SendAsync("ExportJson", new JsonObject { ["target_path"] = target, ["filter"] = deleted.DeepClone() })).Require();
        Assert.Equal(2, output["row_count"]!.GetValue<int>());
        Assert.All(JsonNode.Parse(File.ReadAllText(target))!.AsArray(), item => Assert.True(item!["soft_deleted"]!.GetValue<bool>()));
        (await client.SendAsync("BatchMutateRuns", Batch("restore", (ids[0], 2)))).Require();
        var remaining = await Query(deleted.DeepClone().AsObject());
        Assert.Equal(1, remaining["page_info"]!["total"]!.GetValue<int>());
        Assert.Equal(ids[1], Assert.Single(remaining["items"]!.AsArray())!["run_id"]!.GetValue<string>());
        Assert.Equal(2, (await Query(new JsonObject()))["page_info"]!["total"]!.GetValue<int>());
    }
    /// <summary>
    /// Audit 2026-11-26 K3-1 and H1b-3 over the pipe: every Run the Desktop reads says whether the player
    /// answered its open question (review_confirmed), within the contract; a pending run that is deleted and
    /// restored comes back pending and unconfirmed, and an export never carries the presentation field.
    /// </summary>
    [Fact]
    public async Task RealPipe_ReviewConfirmedTellsAnAnswerFromADeleteAndRestore()
    {
        await using var f = ServerFixture.Start();
        await using var client = await f.ConnectAsync();
        async Task<string> Pending()
        {
            var manual = Manual();
            manual["result"] = "UNKNOWN";
            var id = (await client.SendAsync("CreateManualRun", manual)).Require()["run_id"]!.GetValue<string>();
            var stored = f.Host.Runs.Get(id)!;
            f.Host.Database.RunInTransaction(tx => f.Host.Runs.Update(stored with { PendingReview = true }, stored.Revision, tx));
            return id;
        }
        var answered = await Pending();
        var restored = await Pending();

        var corrected = (await client.SendAsync("CorrectRun", new JsonObject
        {
            ["run_id"] = answered, ["expected_revision"] = 1, ["reason"] = "确认结局",
            ["changes"] = new JsonObject { ["pending_review"] = false },
        })).Require();
        Assert.True(corrected["run"]!["review_confirmed"]!.GetValue<bool>());
        (await client.SendAsync("BatchMutateRuns", Batch("soft_delete", (restored, 1)))).Require();
        (await client.SendAsync("BatchMutateRuns", Batch("restore", (restored, 2)))).Require();

        var listed = (await client.SendAsync("QueryRuns", new JsonObject
        {
            ["filter"] = new JsonObject { ["run_id"] = new JsonArray(answered, restored) }, ["page"] = 1, ["page_size"] = 10,
        })).Require();
        ContractSchema.Validate("$defs/Responses/QueryRuns", listed, "runs with review_confirmed");
        var items = listed["items"]!.AsArray().ToDictionary(item => item!["run_id"]!.GetValue<string>(), item => item!);
        Assert.True(items[answered]["review_confirmed"]!.GetValue<bool>());
        Assert.False(items[answered]["pending_review"]!.GetValue<bool>());
        Assert.False(items[restored]["review_confirmed"]!.GetValue<bool>());
        Assert.True(items[restored]["pending_review"]!.GetValue<bool>());

        var target = Path.Combine(Path.GetDirectoryName(f.DatabasePath)!, "confirmed.json");
        var exported = (await client.SendAsync("ExportJson", new JsonObject
        {
            ["target_path"] = target, ["filter"] = new JsonObject { ["run_id"] = new JsonArray(answered) },
        })).Require();
        // The confirmed run itself is exported, so "never carries review_confirmed" is checked on a row that has the
        // fact (R4 L-M2: over an empty export the check passed whatever the export wrote).
        Assert.Equal(1, exported["row_count"]!.GetValue<int>());
        var row = Assert.Single(JsonNode.Parse(File.ReadAllText(target))!.AsArray())!.AsObject();
        Assert.Equal(answered, row["run_id"]!.GetValue<string>());
        Assert.False(row.ContainsKey("review_confirmed"));
    }

    [Fact]
    public async Task RealPipe_StaleBatchDeletesNothingThenPurgeRefusesOldBodyReplay()
    {
        await using var f = ServerFixture.Start(); await using var client = await f.ConnectAsync();
        var creationId = Guid.NewGuid().ToString("D");
        var first = (await client.SendAsync("CreateManualRun", Manual(), creationId)).Require()["run_id"]!.GetValue<string>();
        var second = (await client.SendAsync("CreateManualRun", Manual())).Require()["run_id"]!.GetValue<string>();
        var refused = await client.SendAsync("BatchMutateRuns", Batch("soft_delete", (first, 1), (second, 99)));
        Assert.Equal(ErrorCodes.RevisionConflict, refused.ErrorCode);
        Assert.False(f.Host.Runs.Get(first)!.SoftDeleted); Assert.False(f.Host.Runs.Get(second)!.SoftDeleted);
        var deleted = (await client.SendAsync("BatchMutateRuns", Batch("soft_delete", (first, 1), (second, 1)))).Require();
        ContractSchema.Validate("$defs/Responses/BatchMutateRuns", deleted, "batch delete IPC");
        Assert.Equal(2, deleted["changed_count"]!.GetValue<int>());
        var purge = (await client.SendAsync("BatchMutateRuns", Batch("purge", (first, 2)))).Require();
        ContractSchema.Validate("$defs/Responses/BatchMutateRuns", purge, "controlled purge IPC");
        Assert.Null(f.Host.Runs.Get(first)); Assert.NotNull(f.Host.Runs.Get(second));
        Assert.Equal(ErrorCodes.IdempotencyConflict, (await client.SendAsync("CreateManualRun", Manual(), creationId)).ErrorCode);
        var pending = (await client.SendAsync("GetPendingImageCleanup")).Require();
        ContractSchema.Validate("$defs/Responses/GetPendingImageCleanup", pending, "cleanup pending IPC");
        Assert.Contains(first, pending["run_ids"]!.AsArray().Select(node => node!.GetValue<string>()));
        Assert.Equal(1, (await client.SendAsync("AcknowledgeImageCleanup", new JsonObject { ["run_ids"] = new JsonArray(first) })).Require()["acknowledged_count"]!.GetValue<int>());
    }

    [Fact]
    public async Task RealPipe_NewBatchInvalidatesOnceAndReplayRetainsTheSameResponseFields()
    {
        await using var f = ServerFixture.Start();
        await using var client = await f.ConnectAsync();
        var runId = (await client.SendAsync("CreateManualRun", Manual())).Require()["run_id"]!.GetValue<string>();
        var requestId = Guid.NewGuid().ToString("D");
        var before = f.Host.LiveEvents.ReplayCount;
        using var events = f.Host.LiveEvents.Subscribe(Guid.NewGuid().ToString("D"));
        for (var i = 0; i < before; i++)
            Assert.NotNull(await events.ReadAsync(TimeSpan.FromSeconds(5), CancellationToken.None));

        var first = (await client.SendAsync("BatchMutateRuns", Batch("soft_delete", (runId, 1)), requestId)).Require();

        ContractSchema.Validate("$defs/Responses/BatchMutateRuns", first, "new typed batch IPC");
        Assert.False(first["idempotent_replay"]!.GetValue<bool>());
        Assert.Equal("soft_delete", first["action"]!.GetValue<string>());
        Assert.Equal(1, first["changed_count"]!.GetValue<int>());
        Assert.Equal(runId, Assert.Single(first["run_ids"]!.AsArray())!.GetValue<string>());
        Assert.Equal(before + 1, f.Host.LiveEvents.ReplayCount);
        var invalidated = Assert.IsType<JsonObject>(await events.ReadAsync(TimeSpan.FromSeconds(5), CancellationToken.None));
        Assert.Equal("stats_invalidated", invalidated["kind"]!.GetValue<string>());

        var replay = (await client.SendAsync("BatchMutateRuns", Batch("soft_delete", (runId, 1)), requestId)).Require();
        ContractSchema.Validate("$defs/Responses/BatchMutateRuns", replay, "typed batch replay IPC");
        Assert.True(replay["idempotent_replay"]!.GetValue<bool>());
        var expectedReplay = first.DeepClone().AsObject();
        expectedReplay["idempotent_replay"] = true;
        Assert.True(JsonNode.DeepEquals(expectedReplay, replay));
        Assert.Equal(before + 1, f.Host.LiveEvents.ReplayCount);
        Assert.Equal(2, f.Host.Runs.Get(runId)!.Revision);
    }

    [Fact]
    public async Task RealPipe_LegacyReceiptReplaysWithoutInvalidationAndChangedRequestConflicts()
    {
        const string firstId = "11111111-1111-1111-1111-111111111111";
        const string secondId = "22222222-2222-2222-2222-222222222222";
        const string legacy = """
            {"batch_fingerprint":"18d3f4fe675be4e85aa847595ff95a17f07f4a7a7bde5a6f101d13c2caf7edcb","outcome":{"changed_count":2,"run_ids":["11111111-1111-1111-1111-111111111111","22222222-2222-2222-2222-222222222222"],"action":"soft_delete","idempotent_replay":false}}
            """;
        var requestId = Guid.NewGuid().ToString("D");
        await using var f = ServerFixture.Start(host => host.Database.RunInTransaction(tx =>
            new IdempotencyRepository(host.Database, host.Clock).Store(requestId, "BatchMutateRuns", legacy, tx)));
        await using var client = await f.ConnectAsync();
        var payload = Batch("soft_delete", (secondId, 1), (firstId, 1));
        payload["reason"] = "legacy reason";
        var before = f.Host.LiveEvents.ReplayCount;

        var replay = (await client.SendAsync("BatchMutateRuns", payload, requestId)).Require();

        ContractSchema.Validate("$defs/Responses/BatchMutateRuns", replay, "legacy batch replay IPC");
        Assert.True(replay["idempotent_replay"]!.GetValue<bool>());
        Assert.Equal(2, replay["changed_count"]!.GetValue<int>());
        Assert.Equal(new[] { firstId, secondId }, replay["run_ids"]!.AsArray().Select(node => node!.GetValue<string>()));
        Assert.Equal(before, f.Host.LiveEvents.ReplayCount);

        var changed = payload.DeepClone().AsObject();
        changed["reason"] = "changed reason";
        var conflict = await client.SendAsync("BatchMutateRuns", changed, requestId);
        Assert.Equal(ErrorCodes.IdempotencyConflict, conflict.ErrorCode);
        Assert.Equal(before, f.Host.LiveEvents.ReplayCount);
        Assert.Equal(legacy, new IdempotencyRepository(f.Host.Database, f.Host.Clock).TryGetResponse(requestId));
    }

    [Fact]
    public async Task RealPipe_ExactIdExportNeverSilentlyDropsMissingSelection()
    {
        await using var f = ServerFixture.Start(); await using var client = await f.ConnectAsync();
        var first = (await client.SendAsync("CreateManualRun", Manual())).Require()["run_id"]!.GetValue<string>();
        var second = (await client.SendAsync("CreateManualRun", Manual())).Require()["run_id"]!.GetValue<string>();
        var target = Path.Combine(Path.GetDirectoryName(f.DatabasePath)!, "selected.json");
        var output = (await client.SendAsync("ExportJson", new JsonObject
        {
            ["target_path"] = target, ["filter"] = new JsonObject { ["run_id"] = new JsonArray(first) },
        })).Require();
        Assert.Equal(1, output["row_count"]!.GetValue<int>());
        var rows = JsonNode.Parse(File.ReadAllText(target))!.AsArray();
        Assert.Equal(first, Assert.Single(rows)!["run_id"]!.GetValue<string>());
        Assert.DoesNotContain(rows, node => node!["run_id"]!.GetValue<string>() == second);
        var missing = Path.Combine(Path.GetDirectoryName(f.DatabasePath)!, "missing.json");
        var refused = await client.SendAsync("ExportJson", new JsonObject
        {
            ["target_path"] = missing, ["filter"] = new JsonObject { ["run_id"] = new JsonArray(first, Guid.NewGuid().ToString("D")) },
        });
        Assert.Equal(ErrorCodes.NotFound, refused.ErrorCode); Assert.False(File.Exists(missing));
    }
}
