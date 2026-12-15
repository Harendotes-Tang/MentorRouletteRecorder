using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Application.Mutations;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Mutations;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Reference;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.Storage.Mutations;

/// <summary>
/// Every write a human can cause, in one transactional place.
///
/// Three properties hold for all of them:
/// <list type="number">
///   <item><description>the run row and its append-only revision row are written in the same
///   transaction, so the audit chain can never be missing a step;</description></item>
///   <item><description>the request is idempotent by <c>request_id</c>: a replay returns the
///   stored outcome without touching the database again;</description></item>
///   <item><description>normal removal is a flag; permanent deletion is restricted to
///   already deleted records and removes their current content with replay tombstones.</description></item>
/// </list>
/// </summary>
public sealed partial class RunMutationService
{
    private readonly SqliteDatabase _database;
    private readonly RunRepository _runs;
    private readonly RunRevisionRepository _revisions;
    private readonly IdempotencyRepository _idempotency;
    private readonly SettingsRepository _settings;
    private readonly JobCatalog _jobs;
    private readonly DutyCatalog _duties;
    private readonly IClock _clock;
    private readonly Action<IReadOnlyList<string>>? _onPurged;

    /// <summary>Creates the service over an open database.</summary>
    /// <param name="database">Open database; the single writer.</param>
    /// <param name="settings">Settings repository, for the achievement baseline.</param>
    /// <param name="clock">Clock used to stamp rows.</param>
    /// <param name="jobs">Job reference table; the embedded one when omitted.</param>
    /// <param name="duties">Duty reference table; the embedded one when omitted.</param>
    /// <param name="onPurged">Synchronous cache cleanup after a purge commits; must not throw.</param>
    public RunMutationService(
        SqliteDatabase database,
        SettingsRepository settings,
        IClock clock,
        JobCatalog? jobs = null,
        DutyCatalog? duties = null,
        Action<IReadOnlyList<string>>? onPurged = null)
    {
        ArgumentNullException.ThrowIfNull(database);
        ArgumentNullException.ThrowIfNull(settings);
        ArgumentNullException.ThrowIfNull(clock);

        _database = database;
        _settings = settings;
        _clock = clock;
        _onPurged = onPurged;
        _runs = new RunRepository(database);
        _revisions = new RunRevisionRepository(database);
        _idempotency = new IdempotencyRepository(database, clock);
        _jobs = jobs ?? JobCatalog.Default;
        _duties = duties ?? DutyCatalog.Default;
    }

    /// <summary>Creates a run by hand.</summary>
    /// <param name="command">Validated request.</param>
    public RunMutationOutcome CreateManualRun(CreateManualRunCommand command)
    {
        ArgumentNullException.ThrowIfNull(command);

        var reason = RunMutationValidation.RequireReason(command.Reason);
        var fingerprint = MutationSnapshotCodec.Fingerprint(
            "CreateManualRun",
            EnumWire<RunResult>.Format(command.Result),
            command.ContentId?.ToString(System.Globalization.CultureInfo.InvariantCulture),
            command.JobId?.ToString(System.Globalization.CultureInfo.InvariantCulture),
            UtcTimestamp.ToTextOrNull(command.MatchedAtUtc),
            UtcTimestamp.ToTextOrNull(command.EnteredAtUtc),
            UtcTimestamp.ToTextOrNull(command.EndedAtUtc),
            command.DurationMs?.ToString(System.Globalization.CultureInfo.InvariantCulture)
                ?? (command.DurationSpecified ? "null" : null),
            command.ContributesToGoal ? "1" : "0",
            command.DutyName,
            command.DutyCategory,
            command.Note,
            reason,
            command.JoinedInProgress is { } joined ? (joined ? "1" : "0") : null);
        // Old manual requests asserted no region. Retain their exact durable fingerprint;
        // every explicit owning region gets a separate identity.
        if (command.Region != Region.Unknown)
            fingerprint = MutationSnapshotCodec.Fingerprint(fingerprint, EnumWire<Region>.Format(command.Region));
        // Likewise for a request that names no character profile.
        if (command.ProfileId is { } requestedProfile)
            fingerprint = MutationSnapshotCodec.Fingerprint(fingerprint,
                requestedProfile.ToString(System.Globalization.CultureInfo.InvariantCulture));

        return Apply(command.RequestId, "CreateManualRun", fingerprint, tx =>
        {
            var profileId = CharacterProfileService.Resolve(_settings.Profiles, command.Region, command.ProfileId, tx);
            var now = UtcTimestamp.Truncate(_clock.UtcNow);
            var job = _jobs.Find(command.JobId);
            var duty = _duties.Find(command.ContentId, command.Region);
            var candidate = new MentorRun
            {
                RunId = Guid.NewGuid().ToString("D"),
                Revision = 1,
                CaptureSessionId = null,
                Region = command.Region,
                ProfileId = profileId,
                GameBuild = null,
                ProtocolProfileId = null,
                MentorRouletteId = null,
                ContentId = command.ContentId,
                TerritoryId = duty?.TerritoryId,
                DutyName = command.DutyName ?? duty?.LocalizedName,
                DutyCategory = command.DutyCategory ?? duty?.DutyCategory,
                DutySource = command.ContentId is null && duty?.TerritoryId is null
                    ? null
                    : DutySource.Manual,
                JobId = command.JobId,
                JobName = command.JobId is null ? JobCatalog.UnknownJobName : job?.NameZh ?? JobCatalog.UnknownJobName,
                Role = job?.Role ?? Role.Unknown,
                MatchedAtUtc = MutationText.Normalize(command.MatchedAtUtc),
                EnteredAtUtc = MutationText.Normalize(command.EnteredAtUtc),
                EndedAtUtc = MutationText.Normalize(command.EndedAtUtc),
                DurationMs = command.DurationMs,
                Result = command.Result,
                DetectionConfidence = DetectionConfidence.None,
                Source = RunSource.Manual,
                ContributesToGoal = command.ContributesToGoal,
                ManuallyCreated = true,
                ManuallyCorrected = false,
                SoftDeleted = false,
                PendingReview = false,
                Note = command.Note,
                JoinedInProgress = command.JoinedInProgress,
                CreatedAtUtc = now,
                UpdatedAtUtc = now,
            };

            var run = RunMutationValidation.ValidateFinalValue(
                candidate, command.DurationSpecified || command.DurationMs is not null);
            _runs.Insert(run, tx);

            var revisionId = Guid.NewGuid().ToString("D");
            _revisions.Append(
                new RunRevision
                {
                    RevisionId = revisionId,
                    RunId = run.RunId,
                    Revision = 1,
                    ChangedAtUtc = now,
                    ChangeKind = ChangeKind.CreateManual,
                    Actor = RevisionActor.User,
                    Reason = reason,
                    RequestId = command.RequestId,
                    Changes = InitialChanges(run),
                },
                tx);

            return new MutationSnapshot(fingerprint, run.RunId, 1, revisionId, run, null);
        });
    }

    /// <summary>Corrects an existing run.</summary>
    /// <param name="command">Validated request.</param>
    public RunMutationOutcome CorrectRun(CorrectRunCommand command)
    {
        ArgumentNullException.ThrowIfNull(command);

        command = command with { RunId = _database.StoredRunId(command.RunId) };
        var reason = RunMutationValidation.RequireReason(command.Reason);
        var fingerprint = MutationSnapshotCodec.Fingerprint(
            "CorrectRun",
            command.RunId,
            command.ExpectedRevision.ToString(System.Globalization.CultureInfo.InvariantCulture),
            MutationSnapshotCodec.Canonical(command.Changes),
            reason);
        var assignment = command.RegionAssignment;
        if (assignment is not null)
            fingerprint = MutationSnapshotCodec.Fingerprint(fingerprint, System.Text.Json.JsonSerializer.Serialize(assignment));

        return Apply(command.RequestId, "CorrectRun", fingerprint, tx =>
        {
            var before = Load(command.RunId, tx);
            RequireRevision(before, command.ExpectedRevision);

            if (assignment is not null && (command.Changes.Has(RunFields.ContentId)
                || command.Changes.Has(RunFields.DutyName) || command.Changes.Has(RunFields.DutyCategory)))
                throw CollectorException.BadRequest(CollectorTexts.MutationAutomaticRegionDutySeparate(), "region_assignment");

            if (command.Changes.IsEmpty && assignment is null)
            {
                throw new CollectorException(
                    ErrorCodes.NoChanges, CollectorTexts.MutationNoChanges(), field: "changes");
            }

            var patched = ApplyChangeSet(before, command.Changes);
            var durationEndpointsChanged = patched.EnteredAtUtc != before.EnteredAtUtc
                || patched.EndedAtUtc != before.EndedAtUtc;
            var candidate = RunMutationValidation.ValidateFinalValue(
                patched, command.Changes.Has(RunFields.DurationMs), durationEndpointsChanged);
            CharacterProfile? destination = null;
            if (assignment is not null)
            {
                destination = InspectAutomaticRegionCorrection(before, candidate, assignment, tx);
                candidate = candidate with { Region = destination.Region, ProfileId = destination.ProfileId };
            }

            // Only an outcome decision or an explicit acknowledgement resolves review; a
            // note/job/time correction leaves an unknown outcome to be reviewed. Confirming
            // the existing outcome changes pending_review and earns its own audit revision.
            var acknowledgesReview = command.Changes.Has(RunFields.Result)
                || (command.Changes.Has(RunFields.PendingReview) && command.Changes.PendingReview == false);
            if (!before.PendingReview || !acknowledgesReview)
            {
                RunMutationValidation.RequireChanges(RunMutationRules.Diff(before, candidate));
            }

            // Nor may a correction put an automatic run into the shape of one still in flight: left
            // out of every statistic, off the review list, and never closed again - the shape an undo
            // of crash recovery is refused for (OG-4). Pending review cannot be the answer: only the
            // software sets it, when it could not see an outcome, and this run's outcome is the
            // player's to give. The run the state machine is still following has that shape already
            // and may be corrected as before (audit 2026-10-03, CS5-X2).
            var settled = candidate with { PendingReview = candidate.PendingReview && !acknowledgesReview };
            if (settled.Source == RunSource.Import && settled.ImportMetadata is not null && acknowledgesReview)
            {
                // A confirmed imported outcome crosses the same endpoint checks as other formal records.
                RunMutationValidation.ValidateFinalValue(settled, true, false);
            }
            if (RunMutationRules.ReadsAsInFlight(settled) && !RunMutationRules.ReadsAsInFlight(before))
            {
                throw new CollectorException(
                    ErrorCodes.BadRequest,
                    CollectorTexts.MutationUnknownNeedsEnd(),
                    new Dictionary<string, object?>
                    {
                        ["run_id"] = before.RunId,
                        ["result"] = EnumWire<RunResult>.Format(settled.Result),
                    },
                    field: "ended_at_utc");
            }

            // Saying how a pending run went, or filling a field the software left blank, corrects
            // nothing (RunMutationRules.OverrulesTheRecord). The revision is written either way.
            var snapshot = Commit(
                before, candidate, ChangeKind.Correct, reason, command.RequestId, fingerprint, tx,
                markCorrected: RunMutationRules.OverrulesTheRecord(before, RunMutationRules.Diff(before, candidate)),
                clearPendingReview: acknowledgesReview);
            if (assignment is not null && destination is not null)
                FinishAutomaticRegionCorrection(before.RunId, destination, assignment, command.RequestId, tx);
            return snapshot;
        });
    }

    /// <summary>Marks a run as deleted without removing anything.</summary>
    /// <param name="command">Validated request.</param>
    public RunMutationOutcome SoftDeleteRun(RunReasonCommand command) =>
        SetDeleted(command, deleted: true, ChangeKind.SoftDelete, "SoftDeleteRun");

    /// <summary>Restores a soft-deleted run.</summary>
    /// <param name="command">Validated request.</param>
    public RunMutationOutcome RestoreRun(RunReasonCommand command) =>
        SetDeleted(command, deleted: false, ChangeKind.Restore, "RestoreRun");

    /// <summary>
    /// Undoes the newest revision by appending a new one that restores the previous values.
    /// The undone revision stays in the chain: history is never rewritten.
    /// </summary>
    /// <param name="command">Validated request; the expected revision is the one being undone.</param>
    public RunMutationOutcome UndoRevision(RunReasonCommand command)
    {
        ArgumentNullException.ThrowIfNull(command);

        command = command with { RunId = _database.StoredRunId(command.RunId) };
        var reason = RunMutationValidation.RequireReason(command.Reason);
        var fingerprint = MutationSnapshotCodec.Fingerprint(
            "UndoRevision",
            command.RunId,
            command.ExpectedRevision.ToString(System.Globalization.CultureInfo.InvariantCulture),
            reason);

        return Apply(command.RequestId, "UndoRevision", fingerprint, tx =>
        {
            var before = Load(command.RunId, tx);
            RequireRevision(before, command.ExpectedRevision);

            if (before.Revision <= 1)
            {
                throw new CollectorException(
                    ErrorCodes.UndoNotAllowed,
                    CollectorTexts.MutationUndoCreation(),
                    new Dictionary<string, object?> { ["run_id"] = before.RunId },
                    field: "expected_revision");
            }

            var target = _revisions.GetAt(command.RunId, before.Revision, tx)
                ?? throw CollectorException.NotFound(command.RunId);
            if (target.Changes.Any(change => change.Field == RunAuditFields.Region))
                throw new CollectorException(ErrorCodes.UndoNotAllowed,
                    before.Source == RunSource.AutoNetwork ? CollectorTexts.MutationUndoAutomaticRegion()
                        : CollectorTexts.MutationUndoRegionMigration(), field: "expected_revision");

            if (target.Actor == RevisionActor.System && (target.Reason == Import.ImportedHistoryMaintenance.AuditReason ||
                target.Changes.Any(change => change.Field == "source")))
                throw new CollectorException(ErrorCodes.UndoNotAllowed,
                    CollectorTexts.MutationUndoImportSourceRepair(), field: "expected_revision");

            // Older duty revisions did not record their associated territory/source.
            // The current catalog cannot reconstruct historical observed values safely.
            // Legacy requests that resubmitted an unchanged content id left no content
            // diff, so an implicit identity change there cannot be detected or recovered.
            if (target.Changes.Any(change => change.Field == RunFields.ContentId) &&
                !target.Changes.Any(change => change.Field == RunAuditFields.DutyIdentity))
            {
                throw new CollectorException(
                    ErrorCodes.UndoNotAllowed,
                    CollectorTexts.MutationUndoLegacyDutyRevision(),
                    field: "expected_revision");
            }

            var restored = before;
            foreach (var change in target.Changes)
            {
                restored = RunFieldWriter.Apply(restored, change.Field, change.OldValue);
            }

            // The system revisions that close an unfinished run - crash recovery, and the one-off
            // repair of rows earlier versions stored - cannot be taken back into the shape they
            // closed. Undoing recovery left an open UNKNOWN run off the review list: the "still in
            // flight" row every statistic leaves out, which no restart closes again because its
            // restart marker exists, so the run was gone for good (audit 2026-10-03, OG-4). The
            // player settles such a run with a correction instead.
            // 实时收尾会写终态事件。人工已结算时重启只关闭旧会话，不会补写该局的终态事件。
            // 两种证据均在撤销事务中读取，避免持有数据库锁时反向获取采集管线锁。
            if (RunMutationRules.ReadsAsInFlight(restored) &&
                (target.Actor == RevisionActor.System || RecordingEnded(before, tx)))
            {
                throw new CollectorException(
                    ErrorCodes.UndoNotAllowed,
                    target.Actor == RevisionActor.System
                        ? CollectorTexts.MutationUndoSystemSettlement()
                        : CollectorTexts.MutationUnknownNeedsEnd(),
                    new Dictionary<string, object?> { ["run_id"] = before.RunId },
                    field: "expected_revision");
            }

            // Nor can a system revision be undone when that would give a run that never entered its
            // duty back an outcome that counts it as an attempt (docs/statistics-definitions.md §2): the
            // one-off repair turns such rows an earlier version stored into "cancelled before entry".
            // A run the player left without an entry time and an outcome of their own is not affected:
            // a system revision that only flagged it for review is undone like any other (audit
            // 2026-12-02, X4-6).
            if (target.Actor == RevisionActor.System && RestoresAnAttemptWithoutEntry(before, restored))
            {
                throw new CollectorException(
                    ErrorCodes.UndoNotAllowed,
                    CollectorTexts.MutationUndoSystemEntryRepair(),
                    new Dictionary<string, object?> { ["run_id"] = before.RunId },
                    field: "expected_revision");
            }

            // The character profile an older revision names may have been removed since; a removed
            // profile owns nothing, so the run goes back to belonging to none.
            if (restored.ProfileId is { } restoredProfile &&
                _settings.Profiles.Find(restoredProfile, tx)?.Region != restored.Region)
            {
                restored = restored with { ProfileId = null };
            }

            var candidate = RunMutationValidation.ValidateFinalValue(restored, durationExplicit: true);
            // A system revision may contain only confidence, which is intentionally
            // absent from the client-editable field diff but is still a real undo.
            if (before.DetectionConfidence == candidate.DetectionConfidence)
            {
                RunMutationValidation.RequireChanges(RunMutationRules.Diff(before, candidate));
            }

            return Commit(
                before, candidate, ChangeKind.Correct, reason, command.RequestId, fingerprint, tx,
                markCorrected: false, clearPendingReview: false);
        });
    }

    /// <summary>Changes the achievement goal and baseline.</summary>
    /// <param name="command">Validated request.</param>
    public BaselineMutationOutcome UpdateAchievementBaseline(UpdateAchievementBaselineCommand command)
    {
        ArgumentNullException.ThrowIfNull(command);

        var reason = RunMutationValidation.RequireReason(command.Reason);
        if (command.GoalCount < 1)
        {
            throw CollectorException.BadRequest(CollectorTexts.BaselineGoalAtLeastOne(), "goal_count");
        }

        if (command.BaselineCompletedCount < 0)
        {
            throw CollectorException.BadRequest(
                CollectorTexts.BaselineCompletedNegative(), "baseline_completed_count");
        }

        var fingerprint = MutationSnapshotCodec.Fingerprint(
            "UpdateAchievementBaseline",
            command.GoalCount.ToString(System.Globalization.CultureInfo.InvariantCulture),
            command.BaselineCompletedCount.ToString(System.Globalization.CultureInfo.InvariantCulture),
            UtcTimestamp.ToText(command.BaselineEffectiveAt),
            reason);
        // A request that names a profile is that profile's alone: the region it also carries is
        // ignored, here as in the write. One that names none means the region's current profile, as
        // before profiles existed; CN is the legacy implicit owner, so its pre-upgrade replay key
        // remains valid.
        if (command.ProfileId is { } requestedProfile)
            fingerprint = MutationSnapshotCodec.Fingerprint(fingerprint, "profile",
                requestedProfile.ToString(System.Globalization.CultureInfo.InvariantCulture));
        else if (command.Region != Region.Cn)
            fingerprint = MutationSnapshotCodec.Fingerprint(fingerprint, EnumWire<Region>.Format(command.Region));

        var changed = false;
        var snapshot = ApplySnapshot(command.RequestId, "UpdateAchievementBaseline", fingerprint, tx =>
        {
            var profile = command.ProfileId is { } profileId
                ? _settings.Profiles.Find(profileId, tx) ?? throw new CollectorException(
                    ErrorCodes.NotFound, CollectorTexts.ProfileNotFound(),
                    new Dictionary<string, object?> { ["profile_id"] = profileId }, field: "profile_id")
                : _settings.Profiles.EnsureCurrent(command.Region, tx);
            var stored = profile.ToSettings();

            // The same goal and the same baseline change nothing - the effective time stays with an
            // unchanged baseline - so nothing is written: no history entry pushes an older one out of
            // the capped history, and the clients are not told to read their statistics again. The
            // answer is what is stored, under the history entry that stored it. The idempotency row is
            // still kept, so a replay repeats this answer instead of putting these numbers back over a
            // later change (audit 2026-10-03, S33-3).
            if (command.GoalCount == stored.GoalCount &&
                command.BaselineCompletedCount == stored.BaselineCompletedCount)
            {
                changed = false;
                return new MutationSnapshot(fingerprint, null, 0, StoredAuditEventId(stored, tx), null, stored);
            }

            changed = true;

            // The effective time records when the baseline count last changed; no statistic is
            // computed from it. The Desktop sends the save time with every save, a goal-only edit
            // included, so only a new count takes it (audit 2026-10-03, CS-7). The same number
            // entered again is no change either.
            var effectiveAt = command.BaselineCompletedCount == stored.BaselineCompletedCount
                ? stored.BaselineEffectiveAt
                : UtcTimestamp.Truncate(command.BaselineEffectiveAt);

            // Every contributing completion is added on top of the baseline, whenever it ended,
            // exactly as the dashboard adds them (audit 2026-10-03, B3-1).
            var completed = new StatisticsRepository(_database, _settings, _jobs, _duties, _clock)
                .CountContributingCompleted(profile.ProfileId, tx);
            if (completed > int.MaxValue - (long)command.BaselineCompletedCount)
            {
                throw CollectorException.BadRequest(
                    CollectorTexts.BaselineTotalTooLarge(),
                    "baseline_completed_count");
            }

            var now = UtcTimestamp.Truncate(_clock.UtcNow);
            var settings = new AchievementSettings
            {
                ProfileId = profile.ProfileId,
                Region = profile.Region,
                GoalCount = command.GoalCount,
                BaselineCompletedCount = command.BaselineCompletedCount,
                BaselineEffectiveAt = effectiveAt,
                UpdatedAtUtc = now,
            };
            _settings.UpdateAchievementSettings(settings, tx);

            var auditEventId = Guid.NewGuid().ToString("D");
            _settings.AppendBaselineAudit(auditEventId, settings, reason, command.RequestId, tx);
            return new MutationSnapshot(fingerprint, null, 0, auditEventId, null, settings);
        });

        // The fallback read happens after the transaction has committed, so it needs the
        // database gate of its own; SettingsRepository.GetAchievementSettings takes it when no
        // transaction is supplied (review finding H2).
        return new BaselineMutationOutcome(
            snapshot.Snapshot.Settings ?? _settings.GetAchievementSettings(region: command.Region),
            snapshot.Snapshot.AuditEventId,
            snapshot.Replayed,
            changed && !snapshot.Replayed);
    }

    /// <summary>
    /// The baseline history entry that stored <paramref name="stored"/>: the newest, when it records
    /// exactly these values. A database whose defaults were never saved has none; the save that
    /// changed nothing then gets an identifier of its own, which its idempotency row keeps for a replay.
    /// </summary>
    /// <param name="stored">The achievement row as stored.</param>
    /// <param name="transaction">Enclosing transaction.</param>
    private string StoredAuditEventId(AchievementSettings stored, SqliteTransaction transaction)
    {
        var history = stored.ProfileId is { } profileId && _settings.Profiles.Find(profileId, transaction) is { } profile
            ? _settings.ReadBaselineAudit(profile, transaction)
            : _settings.ReadBaselineAudit(transaction, stored.Region);
        if (history.Count > 0 && history[^1] is { } newest &&
            newest.GoalCount == stored.GoalCount &&
            newest.BaselineCompletedCount == stored.BaselineCompletedCount &&
            UtcTimestamp.TryParse(newest.BaselineEffectiveAt, out var effectiveAt) &&
            effectiveAt == stored.BaselineEffectiveAt)
        {
            return newest.AuditEventId;
        }

        return Guid.NewGuid().ToString("D");
    }

    private RunMutationOutcome SetDeleted(
        RunReasonCommand command, bool deleted, ChangeKind kind, string messageType)
    {
        ArgumentNullException.ThrowIfNull(command);

        command = command with { RunId = _database.StoredRunId(command.RunId) };
        var reason = RunMutationValidation.RequireReason(command.Reason);
        var fingerprint = MutationSnapshotCodec.Fingerprint(
            messageType,
            command.RunId,
            command.ExpectedRevision.ToString(System.Globalization.CultureInfo.InvariantCulture),
            reason);

        return Apply(command.RequestId, messageType, fingerprint, tx =>
        {
            var before = Load(command.RunId, tx);
            RequireRevision(before, command.ExpectedRevision);

            if (deleted && before.SoftDeleted)
            {
                throw new CollectorException(
                    ErrorCodes.AlreadyDeleted,
                    CollectorTexts.MutationAlreadyDeleted(),
                    new Dictionary<string, object?> { ["run_id"] = before.RunId });
            }

            if (!deleted && !before.SoftDeleted)
            {
                throw new CollectorException(
                    ErrorCodes.NotDeleted,
                    CollectorTexts.MutationNotDeleted(),
                    new Dictionary<string, object?> { ["run_id"] = before.RunId });
            }

            var candidate = deleted ? before with { SoftDeleted = true } : Restored(before, tx);
            return Commit(
                before, candidate, kind, reason, command.RequestId, fingerprint, tx,
                markCorrected: false, clearPendingReview: deleted);
        });
    }

    private MutationSnapshot Commit(
        MentorRun before,
        MentorRun candidate,
        ChangeKind kind,
        string reason,
        string requestId,
        string fingerprint,
        SqliteTransaction transaction,
        bool markCorrected,
        bool clearPendingReview)
    {
        var now = UtcTimestamp.Truncate(_clock.UtcNow);
        var final = candidate with
        {
            Revision = before.Revision + 1,
            // This is historical provenance, including after undo restores the values
            // from before the first correction. It must never erase existing history.
            ManuallyCorrected = before.ManuallyCorrected || markCorrected || candidate.ManuallyCorrected,
            PendingReview = !clearPendingReview && candidate.PendingReview,
            UpdatedAtUtc = now,
            DeletedAtUtc = FinalDeletionTime(before, candidate, now),
        };

        var changes = RunMutationRules.Diff(before, final).ToList();
        if (before.DetectionConfidence != final.DetectionConfidence)
        {
            // Undo may restore this system-maintained value from a recovery revision.
            // Keep that actual difference so undoing the undo can replay it as well.
            changes.Add(new RunFieldChange("detection_confidence",
                EnumWire<DetectionConfidence>.Format(before.DetectionConfidence),
                EnumWire<DetectionConfidence>.Format(final.DetectionConfidence)));
        }
        _runs.Update(final, before.Revision, transaction);

        var revisionId = Guid.NewGuid().ToString("D");
        _revisions.Append(
            new RunRevision
            {
                RevisionId = revisionId,
                RunId = final.RunId,
                Revision = final.Revision,
                ChangedAtUtc = now,
                ChangeKind = kind,
                Actor = RevisionActor.User,
                Reason = reason,
                RequestId = requestId,
                Changes = changes,
            },
            transaction);

        // The 已确认 mark follows from the chain this revision just extended, as on every read.
        final = final with
        {
            ReviewConfirmed = _revisions.FindReviewConfirmed([final.RunId], transaction).Contains(final.RunId),
        };
        return new MutationSnapshot(fingerprint, final.RunId, final.Revision, revisionId, final, null);
    }

    /// <summary>
    /// The run as a restore puts it back: not deleted, and pending review again when it was when it was
    /// deleted. Deletion clears the flag; keeping it cleared on restore took a run off the review list
    /// unanswered, and an unfinished automatic run back into the "still in flight" shape every statistic
    /// leaves out (audit 2026-11-26 H1b-3). The value comes from the newest deletion revision's diff.
    /// </summary>
    /// <param name="before">The deleted run as stored.</param>
    /// <param name="transaction">Enclosing transaction.</param>
    private MentorRun Restored(MentorRun before, SqliteTransaction transaction)
    {
        var deletion = _revisions.GetLatestOfKind(before.RunId, ChangeKind.SoftDelete, transaction);
        var wasPending = deletion?.Changes.Any(change =>
            change.Field == RunFields.PendingReview && Equals(change.OldValue, true)) == true;
        var restored = before with { SoftDeleted = false, PendingReview = before.PendingReview || wasPending };
        // A run deleted during capture may have missed restart recovery. Only an active
        // recording can still finish it without a human decision.
        return RunMutationRules.ReadsAsInFlight(restored) && RecordingEnded(restored, transaction)
            ? restored with { PendingReview = true }
            : restored;
    }

    private bool RecordingEnded(MentorRun run, SqliteTransaction transaction) =>
        new RunEventRepository(_database).HasTerminalTransition(run.RunId, transaction) ||
        (run.CaptureSessionId is { } sessionId && new CaptureSessionRepository(_database).IsClosed(sessionId, transaction));

    private static DateTimeOffset? FinalDeletionTime(MentorRun before, MentorRun candidate, DateTimeOffset now) =>
        !candidate.SoftDeleted ? null : before.SoftDeleted ? before.DeletedAtUtc : now;

    private MentorRun ApplyChangeSet(MentorRun run, RunChangeSet changes)
    {
        var next = run;
        if (changes.Has(RunFields.ContentId))
        {
            var duty = _duties.Find(changes.ContentId, next.Region);
            next = next with
            {
                ContentId = changes.ContentId,
                // An explicit null is 未知副本: the observed zone goes with the duty, or a zone that
                // hosts one duty names it again in statistics, the history filter and the name
                // shown (audit 2026-10-03, OG-1). The duty-identity snapshot lets undo restore it.
                TerritoryId = changes.ContentId is null ? null : duty?.TerritoryId ?? next.TerritoryId,
                DutyName = duty?.LocalizedName,
                DutyCategory = duty?.DutyCategory,
                DutySource = DutySource.Manual,
            };
        }

        if (changes.Has(RunFields.DutyName))
        {
            next = next with { DutyName = changes.DutyName };
        }

        if (changes.Has(RunFields.DutyCategory))
        {
            next = next with { DutyCategory = changes.DutyCategory };
        }

        if (changes.Has(RunFields.JobId))
        {
            var job = _jobs.Find(changes.JobId);
            next = next with
            {
                JobId = changes.JobId,
                JobName = job?.NameZh ?? JobCatalog.UnknownJobName,
                Role = job?.Role ?? Role.Unknown,
            };
        }

        if (changes.Has(RunFields.MatchedAtUtc))
        {
            next = next with { MatchedAtUtc = MutationText.Normalize(changes.MatchedAtUtc) };
        }

        if (changes.Has(RunFields.EnteredAtUtc))
        {
            next = next with { EnteredAtUtc = MutationText.Normalize(changes.EnteredAtUtc) };
        }

        if (changes.Has(RunFields.EndedAtUtc))
        {
            next = next with { EndedAtUtc = MutationText.Normalize(changes.EndedAtUtc) };
        }

        if (changes.Has(RunFields.DurationMs))
        {
            next = next with { DurationMs = changes.DurationMs };
        }

        if (changes.Has(RunFields.Result) && changes.Result is { } result)
        {
            next = next with { Result = result };
        }

        if (changes.Has(RunFields.ContributesToGoal) && changes.ContributesToGoal is { } contributes)
        {
            next = next with { ContributesToGoal = contributes };
        }

        if (changes.Has(RunFields.Note))
        {
            next = next with { Note = changes.Note };
        }

        if (changes.Has(RunFields.JoinedInProgress))
        {
            next = next with { JoinedInProgress = changes.JoinedInProgress };
        }

        return next;
    }

    /// <summary>
    /// True when an undo would leave a run with no entry time and an outcome that counts it as an
    /// attempt (neither UNKNOWN nor "cancelled before entry"), while the revision being undone is what
    /// changed its outcome or entry time. Such a run is countable and confirmable; it is refused only
    /// because the system revision that removed it said the duty was never entered.
    /// </summary>
    /// <param name="before">The run as it stands.</param>
    /// <param name="restored">The run as an undo would leave it.</param>
    private static bool RestoresAnAttemptWithoutEntry(MentorRun before, MentorRun restored) =>
        restored.EnteredAtUtc is null &&
        restored.Result is not (RunResult.Unknown or RunResult.CancelledBeforeEntry) &&
        (restored.Result != before.Result || before.EnteredAtUtc is not null);

    private MentorRun Load(string runId, SqliteTransaction transaction) =>
        _runs.GetInternal(runId, transaction) ?? throw CollectorException.NotFound(runId);

    private static void RequireRevision(MentorRun run, int expectedRevision)
    {
        if (run.Revision == expectedRevision)
        {
            return;
        }

        throw new CollectorException(
            ErrorCodes.RevisionConflict,
            CollectorTexts.MutationRevisionConflict(),
            new Dictionary<string, object?>
            {
                ["run_id"] = run.RunId,
                ["current_revision"] = run.Revision,
                ["expected_revision"] = expectedRevision,
            });
    }

    private RunMutationOutcome Apply(
        string requestId, string messageType, string fingerprint, Func<SqliteTransaction, MutationSnapshot> work)
    {
        var applied = ApplySnapshot(requestId, messageType, fingerprint, work);
        return new RunMutationOutcome(
            applied.Snapshot.RunId ?? string.Empty,
            applied.Snapshot.Revision,
            applied.Snapshot.AuditEventId,
            applied.Replayed,
            applied.Snapshot.Run);
    }

    private (MutationSnapshot Snapshot, bool Replayed) ApplySnapshot(
        string requestId, string messageType, string fingerprint, Func<SqliteTransaction, MutationSnapshot> work)
    {
        if (!WireUuid.IsValid(requestId))
        {
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldNotUuid("request_id"), "request_id");
        }

        return _database.RunInTransaction(tx =>
        {
            if (messageType == "UpdateAchievementBaseline")
                _idempotency.RememberBaselineHistory(_settings.ReadAllBaselineAudit(tx), tx);
            if (_idempotency.TryGetResponse(requestId, tx) is { } stored)
            {
                var snapshot = MutationSnapshotCodec.Deserialize(stored)
                    ?? throw new CollectorException(
                        ErrorCodes.Internal, CollectorTexts.IdempotencyRecordDamaged());

                if (!string.Equals(snapshot.Fingerprint, fingerprint, StringComparison.Ordinal))
                {
                    // Refusing is the only safe answer: replaying the stored result would tell
                    // the client its *new* change was applied. See contracts/error-codes.md and
                    // docs/manual-correction.md section 4. details.conflict is kept for clients
                    // written against the older ERR_BAD_REQUEST spelling.
                    throw CollectorException.ReusedRequestId();
                }

                return (snapshot, true);
            }

            // No stored response, but the append-only audit chain may still remember this
            // request id from before the 24 h retention sweep. Applying it again would hit
            // UNIQUE(request_id) and surface as ERR_INTERNAL; the contract code says what
            // actually happened (review finding M-7).
            if (_idempotency.WasAppliedBeforePrune(requestId, tx))
            {
                throw CollectorException.ExpiredIdempotencyResponse(requestId);
            }

            try
            {
                var result = work(tx);
                _idempotency.Store(requestId, messageType, MutationSnapshotCodec.Serialize(result), tx);
                return (result, false);
            }
            catch (SqliteException ex) when (IsRequestIdConflict(ex))
            {
                // Belt and braces: a concurrent writer, or a row this process cannot see,
                // still ends as the contract code rather than as an internal error.
                throw CollectorException.ExpiredIdempotencyResponse(requestId);
            }
        });
    }

    /// <summary>True for a UNIQUE violation on a <c>request_id</c> column.</summary>
    /// <param name="ex">Failure raised by the write.</param>
    private static bool IsRequestIdConflict(SqliteException ex) =>
        ex.SqliteErrorCode == 19 &&
        ex.Message.Contains("request_id", StringComparison.OrdinalIgnoreCase);

    /// <summary>
    /// A create revision records the full initial value set, not a difference
    /// (docs/manual-correction.md section 2, invariant 6), keeping the originally entered
    /// values reachable through revision 1.
    /// </summary>
    private static IReadOnlyList<RunFieldChange> InitialChanges(MentorRun run) =>
        new RunFieldChange[]
        {
            new(RunFields.ContentId, null, run.ContentId),
            new(RunFields.DutyName, null, run.DutyName),
            new(RunFields.DutyCategory, null, run.DutyCategory),
            new(RunFields.JobId, null, run.JobId),
            new(RunFields.JobName, null, run.JobName),
            new(RunFields.Role, null, EnumWire<Role>.Format(run.Role)),
            new(RunFields.MatchedAtUtc, null, UtcTimestamp.ToTextOrNull(run.MatchedAtUtc)),
            new(RunFields.EnteredAtUtc, null, UtcTimestamp.ToTextOrNull(run.EnteredAtUtc)),
            new(RunFields.EndedAtUtc, null, UtcTimestamp.ToTextOrNull(run.EndedAtUtc)),
            new(RunFields.DurationMs, null, run.DurationMs),
            new(RunFields.Result, null, EnumWire<RunResult>.Format(run.Result)),
            new(RunFields.ContributesToGoal, null, run.ContributesToGoal),
            new(RunFields.Note, null, run.Note),
            new(RunFields.JoinedInProgress, null, run.JoinedInProgress),
            new(RunFields.SoftDeleted, null, run.SoftDeleted),
            new(RunFields.PendingReview, null, run.PendingReview),
            new(RunFields.ManuallyCorrected, null, run.ManuallyCorrected),
        };
}
