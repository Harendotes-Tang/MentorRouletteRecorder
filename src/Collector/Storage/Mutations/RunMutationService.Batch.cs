using Microsoft.Data.Sqlite;
using System.Globalization;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Application.Mutations;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Mutations;

namespace MentorRecorder.Collector.Storage.Mutations;

/// <content>The mutations that act on several history rows at once.</content>
public sealed partial class RunMutationService
{
    /// <summary>Batch action that files the selected runs under one character profile, or under none.</summary>
    public const string AssignProfileAction = "assign_profile";
    public const string MoveRegionAction = "move_region";

    /// <summary>Checks every selected revision and deletion state before changing any row.</summary>
    public BatchRunMutationOutcome BatchMutateRuns(BatchMutateRunsCommand command) =>
        BatchMutateRuns(command, loadSelection: null);

    /// <summary>Replays a durable receipt before resolving an expirable, content-addressed selection.</summary>
    internal BatchRunMutationOutcome BatchMutateRuns(BatchMutateRunsCommand command,
        Func<string, IReadOnlyList<BatchRunTarget>>? loadSelection)
    {
        ArgumentNullException.ThrowIfNull(command);
        if (!WireUuid.IsValid(command.RequestId))
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldNotUuid("request_id"), "request_id");
        if (command.Action is not ("soft_delete" or "restore" or "purge" or AssignProfileAction or MoveRegionAction))
            throw CollectorException.BadRequest(
                CollectorTexts.IpcFieldOnlyValues("action", "soft_delete / restore / purge / assign_profile / move_region"), "action");
        var reason = RunMutationValidation.RequireReason(command.Reason);
        var selectionId = command.SelectionId;
        if (selectionId is not null && (loadSelection is null || command.Runs.Count != 0))
            throw CollectorException.BadRequest(CollectorTexts.HistorySelectionExclusiveTarget(), "selection_id");
        var sorted = selectionId is null ? ValidateBatchTargets(command.Runs) : null;
        var migration = command.Migration;
        if (command.Action == MoveRegionAction && migration is null)
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldMissing("region"), "region");
        var targetIdentity = sorted is null
            ? "selection:" + selectionId
            : string.Join(',', sorted.Select(run => run.RunId + ":" + run.ExpectedRevision.ToString(CultureInfo.InvariantCulture)));
        var fingerprint = MutationSnapshotCodec.Fingerprint("BatchMutateRuns", command.Action, reason, targetIdentity);
        // The three older actions keep the fingerprint their stored receipts were written with.
        if (command.Action == AssignProfileAction)
            fingerprint = MutationSnapshotCodec.Fingerprint(fingerprint,
                command.ProfileId?.ToString(CultureInfo.InvariantCulture));
        if (command.Action == MoveRegionAction && migration is not null)
            fingerprint = MutationSnapshotCodec.Fingerprint(fingerprint, EnumWire<Region>.Format(migration.Region),
                migration.ProfileId.ToString(CultureInfo.InvariantCulture),
                migration.ExpectedBaseline.ToString(CultureInfo.InvariantCulture),
                migration.BaselineOverlap.ToString(CultureInfo.InvariantCulture));
        var committed = _database.RunInTransaction(tx =>
        {
            var stored = _idempotency.TryGetResponse(command.RequestId, tx);
            if (stored is not null)
            {
                var receipt = BatchMutationReceiptCodec.Deserialize(stored);
                if (receipt is null || receipt.Fingerprint != fingerprint)
                    throw new CollectorException(ErrorCodes.IdempotencyConflict, CollectorTexts.HistoryBatchRequestReused(), field: "request_id");
                return receipt.Outcome with { IdempotentReplay = true };
            }
            if (_idempotency.WasAppliedBeforePrune(command.RequestId, tx))
                throw CollectorException.ExpiredIdempotencyResponse(command.RequestId);
            // A batch can run for seconds. A staged one is not started at all while a duty is being
            // recorded; an inline one (at most 2000 runs) is. Once started, either gives way to a
            // waiting live-capture write (YieldToLiveCapture), rolling back whole (audit 2026-11-26
            // H1b-1). Either way nothing is changed and the same request can be sent again.
            if (selectionId is not null && _runs.AnyRunInFlight(tx))
                throw new CollectorException(ErrorCodes.DbBusy, CollectorTexts.HistoryBatchRunInProgress(), retryable: true);
            var targets = sorted ?? loadSelection!(selectionId!);
            var runs = targets.Select(target =>
            {
                var run = LoadBatchTarget(target, tx);
                if (command.Action is AssignProfileAction or MoveRegionAction) return run;
                if (command.Action == "soft_delete" && run.SoftDeleted)
                    throw new CollectorException(ErrorCodes.AlreadyDeleted, CollectorTexts.HistoryBatchAlreadyDeleted(),
                        new Dictionary<string, object?> { ["run_id"] = run.RunId });
                if (command.Action != "soft_delete" && !run.SoftDeleted)
                    throw new CollectorException(ErrorCodes.NotDeleted, CollectorTexts.HistoryBatchNotDeleted(),
                        new Dictionary<string, object?> { ["run_id"] = run.RunId });
                return run;
            }).ToArray();
            if (command.Action == "purge")
            {
                using var retention = new HistoryRetentionService(_database, _clock); retention.Purge(runs, tx);
            }
            else if (command.Action == AssignProfileAction)
            {
                runs = AssignProfile(runs, command.ProfileId, reason, command.RequestId, fingerprint, tx);
            }
            else if (command.Action == MoveRegionAction && migration is not null)
            {
                MoveRegion(runs, migration, reason, command.RequestId, fingerprint, tx);
            }
            else
            {
                var deleted = command.Action == "soft_delete";
                foreach (var before in runs)
                {
                    _database.YieldToLiveCapture();
                    Commit(before, deleted ? before with { SoftDeleted = true } : Restored(before, tx),
                        deleted ? ChangeKind.SoftDelete : ChangeKind.Restore,
                        reason, AuditRequestId(command.RequestId, before), fingerprint, tx, markCorrected: false, clearPendingReview: deleted);
                }
            }
            var outcome = new BatchRunMutationOutcome(
                runs.Length, runs.Select(run => run.RunId).ToArray(), command.Action, IdempotentReplay: false);
            _idempotency.Store(command.RequestId, "BatchMutateRuns",
                BatchMutationReceiptCodec.Serialize(fingerprint, outcome), tx);
            return outcome;
        });
        if (committed.Action == "purge") _onPurged?.Invoke(committed.RunIds);
        return committed;
    }

    private static BatchRunTarget[] ValidateBatchTargets(IReadOnlyList<BatchRunTarget> targets)
    {
        HistoryRetentionService.ValidateIds(targets.Select(target => target.RunId).ToArray());
        if (targets.Any(target => target.ExpectedRevision < 1))
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldAtLeast("expected_revision", 1), "runs");
        return targets.OrderBy(target => target.RunId, StringComparer.Ordinal).ToArray();
    }

    /// <summary>Loads one target of a batch or a migration preview, giving way to live capture first.</summary>
    private MentorRun LoadBatchTarget(BatchRunTarget target, SqliteTransaction transaction)
    {
        _database.YieldToLiveCapture();
        // Selection digests and batch receipts use lowercase UUIDs. Resolve only after validation.
        var run = Load(_database.StoredRunId(target.RunId), transaction);
        RequireRevision(run, target.ExpectedRevision);
        return run;
    }

    /// <summary>
    /// Files <paramref name="runs"/> under <paramref name="profileId"/>, or under no profile when it
    /// is null, and returns the runs that changed owner. A run already there is left as it is: no
    /// revision says nothing happened. Changing the owner corrects no recorded fact, so no run is
    /// marked 已修正, and no baseline moves with the runs - the player sets each character's own.
    /// </summary>
    private MentorRun[] AssignProfile(
        MentorRun[] runs, long? profileId, string reason, string requestId, string fingerprint, SqliteTransaction transaction)
    {
        if (profileId is { } target)
        {
            var profile = _settings.Profiles.Find(target, transaction) ?? throw new CollectorException(
                ErrorCodes.NotFound, CollectorTexts.ProfileNotFound(),
                new Dictionary<string, object?> { ["profile_id"] = target }, field: "profile_id");
            if (runs.FirstOrDefault(run => run.Region != profile.Region) is { } foreign)
                throw new CollectorException(ErrorCodes.BadRequest, CollectorTexts.ProfileRegionMismatch(),
                    new Dictionary<string, object?> { ["run_id"] = foreign.RunId }, field: "profile_id");
        }

        var moved = runs.Where(run => run.ProfileId != profileId).ToArray();
        if (moved.Length == 0)
            throw new CollectorException(ErrorCodes.NoChanges, CollectorTexts.ProfileAssignUnchanged(), field: "profile_id");
        foreach (var before in moved)
        {
            _database.YieldToLiveCapture();
            Commit(before, before with { ProfileId = profileId }, ChangeKind.Correct, reason,
                AuditRequestId(requestId, before), fingerprint, transaction, markCorrected: false, clearPendingReview: false);
            // The player's word replaces the automatic stamp for good: an answer about the
            // character given later must not move the run again behind this revision's back.
            _settings.Identities.ClearRunStamp(before.RunId, transaction);
        }

        return moved;
    }

    // UNIQUE audit request IDs remain per revision; the parent batch receipt is atomic.
    private static string AuditRequestId(string requestId, MentorRun run) =>
        new Guid(System.Security.Cryptography.SHA256.HashData(
            System.Text.Encoding.UTF8.GetBytes(requestId + ":" + run.RunId)).AsSpan(0, 16)).ToString("D");
}
