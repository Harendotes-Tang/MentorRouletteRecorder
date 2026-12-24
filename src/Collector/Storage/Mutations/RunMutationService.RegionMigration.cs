using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Mutations;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.Storage.Mutations;

public sealed partial class RunMutationService
{
    /// <summary>Reads a consistent preview without changing the selected rows or target role.</summary>
    public RunRegionMigrationPreview PreviewRunRegionMigration(IReadOnlyList<BatchRunTarget> targets,
        Region region, long profileId) =>
        PreviewStagedRunRegionMigration(ValidateBatchTargets(targets), region, profileId);

    /// <summary>Previews an already validated sealed set without the inline wire-array size constraint.</summary>
    internal RunRegionMigrationPreview PreviewStagedRunRegionMigration(IReadOnlyList<BatchRunTarget> sorted,
        Region region, long profileId) =>
        _database.RunInTransaction(tx =>
            InspectRegionMigration(sorted.Select(target => LoadBatchTarget(target, tx)).ToArray(),
                region, profileId, tx).Preview);

    private (RunRegionMigrationPreview Preview, CharacterProfile Profile) InspectRegionMigration(
        MentorRun[] runs, Region region, long profileId, SqliteTransaction transaction)
    {
        var source = runs[0].Region;
        if (region is not (Region.Cn or Region.Tc or Region.Global) || region == source)
            throw CollectorException.BadRequest(CollectorTexts.HistoryRegionDifferentTarget(), "region");
        if (runs.FirstOrDefault(run => run.SoftDeleted || run.CaptureSessionId is not null ||
                run.Source is not (RunSource.Manual or RunSource.Import)) is { } ineligible)
            throw new CollectorException(ErrorCodes.BadRequest, CollectorTexts.HistoryRegionIneligible(),
                new Dictionary<string, object?> { ["run_id"] = ineligible.RunId }, field: "runs");
        if (runs.Any(run => run.Region != source))
            throw CollectorException.BadRequest(CollectorTexts.HistoryRegionMixedSource(), "runs");

        var profile = InspectRegionDestination(runs, region, profileId, transaction, yieldToLiveCapture: true);
        var ids = runs.Select(run => run.RunId).ToArray();
        var stats = new StatisticsRepository(_database, _settings, clock: _clock);
        var contributing = (int)stats.CountContributingCompleted(ids, transaction, source);
        var targetCompleted = stats.CountContributingCompleted(profileId, transaction);
        return (new RunRegionMigrationPreview(source, contributing, profile.BaselineCompletedCount, targetCompleted), profile);
    }

    /// <param name="yieldToLiveCapture">
    /// True for a batch move and its preview; false for one record's correction, which never yields as a batch.
    /// </param>
    private CharacterProfile InspectRegionDestination(MentorRun[] runs, Region region, long profileId,
        SqliteTransaction transaction, bool yieldToLiveCapture)
    {
        var profile = _settings.Profiles.Find(profileId, transaction)
            ?? throw new CollectorException(ErrorCodes.NotFound, CollectorTexts.ProfileNotFound(), field: "profile_id");
        if (profile.Region != region)
            throw CollectorException.BadRequest(CollectorTexts.ProfileRegionMismatch(), "profile_id");

        if (_runs.FindRegionMigrationDuplicate(runs, region, profileId, _duties, transaction, yieldToLiveCapture) is { } duplicate)
            throw new CollectorException(ErrorCodes.BadRequest, CollectorTexts.HistoryRegionDuplicate(),
                new Dictionary<string, object?> { ["run_id"] = duplicate.RunId, ["matching_run_id"] = duplicate.MatchId },
                field: "runs");

        return profile;
    }

    private void MoveRegion(MentorRun[] runs, RunRegionMigration migration, string reason, string requestId,
        string fingerprint, SqliteTransaction transaction)
    {
        var (preview, profile) = InspectRegionMigration(runs, migration.Region, migration.ProfileId, transaction);
        var baseline = ValidateRegionBaseline(profile, migration, preview.ContributingCount,
            preview.TargetCompletedCount + preview.ContributingCount);
        foreach (var run in runs)
        {
            _database.YieldToLiveCapture();
            Commit(run, run with { Region = migration.Region, ProfileId = profile.ProfileId }, ChangeKind.Correct,
                reason, AuditRequestId(requestId, run), fingerprint, transaction,
                markCorrected: false, clearPendingReview: false);
            _settings.Identities.ClearRunStamp(run.RunId, transaction);
        }
        ApplyRegionBaseline(profile, baseline,
            $"批量迁移区服，确认 {migration.BaselineOverlap} 条通关已计入目标起始次数。", requestId, transaction);
    }

    private CharacterProfile InspectAutomaticRegionCorrection(MentorRun before, MentorRun candidate,
        RunRegionMigration assignment, SqliteTransaction transaction)
    {
        if (before.Source != RunSource.AutoNetwork || before.IsImportedHistory || before.SoftDeleted ||
            RunMutationRules.ReadsAsInFlight(before) || RunMutationRules.ReadsAsInFlight(candidate))
            throw CollectorException.BadRequest(CollectorTexts.MutationAutomaticRegionNeedsFinished(), "region_assignment");
        if (assignment.Region is not (Region.Cn or Region.Tc or Region.Global) || assignment.Region == before.Region)
            throw CollectorException.BadRequest(CollectorTexts.HistoryRegionDifferentTarget(), "region");
        return InspectRegionDestination([candidate], assignment.Region, assignment.ProfileId, transaction,
            yieldToLiveCapture: false);
    }

    private void FinishAutomaticRegionCorrection(string runId, CharacterProfile profile, RunRegionMigration assignment,
        string requestId, SqliteTransaction transaction)
    {
        // Use the persisted candidate and the same statistics query as the achievement view.
        var stats = new StatisticsRepository(_database, _settings, clock: _clock);
        var contributing = (int)stats.CountContributingCompleted([runId], transaction, profile.Region);
        var baseline = ValidateRegionBaseline(profile, assignment, contributing,
            stats.CountContributingCompleted(profile.ProfileId, transaction));
        _settings.Identities.ClearRunStamp(runId, transaction);
        ApplyRegionBaseline(profile, baseline, "修正自动记录的区服，确认该场通关已计入目标起始次数。",
            requestId, transaction);
    }

    private static int ValidateRegionBaseline(CharacterProfile profile, RunRegionMigration migration,
        int contributing, long targetCompletedAfterMove)
    {
        var targetBaseline = profile.BaselineCompletedCount;
        if (migration.ExpectedBaseline != targetBaseline)
            throw new CollectorException(ErrorCodes.RevisionConflict, CollectorTexts.HistoryRegionBaselineChanged(),
                field: "expected_baseline");
        if (migration.BaselineOverlap < 0 || migration.BaselineOverlap > Math.Min(contributing, targetBaseline))
            throw CollectorException.BadRequest(CollectorTexts.HistoryRegionInvalidOverlap(), "baseline_overlap");

        var baseline = targetBaseline - migration.BaselineOverlap;
        if (targetCompletedAfterMove + baseline > int.MaxValue)
            throw CollectorException.BadRequest(CollectorTexts.BaselineTotalTooLarge(), "baseline_overlap");
        return baseline;
    }

    private void ApplyRegionBaseline(CharacterProfile profile, int baseline, string reason, string requestId,
        SqliteTransaction transaction)
    {
        // The baseline audit records changes of the baseline only (docs/data-model.md section 4):
        // a move that leaves the target's starting count as it was writes no entry.
        if (baseline == profile.BaselineCompletedCount) return;
        var now = UtcTimestamp.Truncate(_clock.UtcNow);
        var settings = profile.ToSettings() with
            { BaselineCompletedCount = baseline, BaselineEffectiveAt = now, UpdatedAtUtc = now };
        _settings.UpdateAchievementSettings(settings, transaction);
        _settings.AppendBaselineAudit(Guid.NewGuid().ToString("D"), settings, reason, requestId, transaction);
    }
}
