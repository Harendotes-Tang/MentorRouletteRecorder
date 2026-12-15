using System.Text.Json.Serialization;

namespace MentorRecorder.Collector.Domain;

/// <summary>
/// One mentor roulette attempt. Immutable: every change produces a new instance
/// plus an append-only <see cref="RunRevision"/> row.
///
/// Column-for-column mirror of <c>mentor_runs</c> (docs/data-model.md section 1) and of
/// <c>$defs/Run</c> in the IPC contract.
/// </summary>
public sealed record MentorRun
{
    /// <summary>UUID primary key.</summary>
    public required string RunId { get; init; }

    /// <summary>Optimistic concurrency version; starts at 1 and increases by one per change.</summary>
    public required int Revision { get; init; }

    /// <summary>Capture session that produced this run; null for manual entries.</summary>
    public string? CaptureSessionId { get; init; }

    /// <summary>Service region.</summary>
    public Region Region { get; init; } = Region.Unknown;

    /// <summary>Client build identifier the run was observed on.</summary>
    public string? GameBuild { get; init; }

    /// <summary>Protocol profile used to produce this run; null for manual entries.</summary>
    public string? ProtocolProfileId { get; init; }

    /// <summary>Roulette id that made this a mentor roulette; null for manual entries.</summary>
    public int? MentorRouletteId { get; init; }

    /// <summary>Duty content id. Statistics aggregate on this column, never on the name.</summary>
    public int? ContentId { get; init; }

    /// <summary>Territory (map) id.</summary>
    public int? TerritoryId { get; init; }

    /// <summary>Localized duty name, display only.</summary>
    public string? DutyName { get; init; }

    /// <summary>Duty category, display and filtering only.</summary>
    public string? DutyCategory { get; init; }

    /// <summary>
    /// Where the duty identity came from, or null when the run has none yet.
    ///
    /// Provenance, not a business field: statistics key on
    /// <c>content_id ?? territory_id</c>, and this column is what lets a maintainer tell an
    /// observed content id from one inferred through the local territory mapping
    /// (docs/data-model.md, review finding M-5). It is deliberately not on the IPC wire and
    /// carries no revision of its own.
    /// </summary>
    [JsonIgnore]
    public DutySource? DutySource { get; init; }

    /// <summary>Job id; null means unknown and forms its own statistics bucket.</summary>
    public int? JobId { get; init; }

    /// <summary>Localized job name; the unknown marker when <see cref="JobId"/> is null.</summary>
    public string? JobName { get; init; }

    /// <summary>Role derived from <see cref="JobId"/>.</summary>
    public Role Role { get; init; } = Role.Unknown;

    /// <summary>When the duty finder popped.</summary>
    public DateTimeOffset? MatchedAtUtc { get; init; }

    /// <summary>When the duty was entered. Non-null is the criterion for counting an attempt.</summary>
    public DateTimeOffset? EnteredAtUtc { get; init; }

    /// <summary>When the run ended.</summary>
    public DateTimeOffset? EndedAtUtc { get; init; }

    /// <summary>
    /// Duration in milliseconds. For live-observed runs it is measured with a monotonic
    /// clock; for manual and imported runs it may be derived from the two timestamps
    /// (docs/manual-correction.md section 6, the only exception).
    /// </summary>
    public long? DurationMs { get; init; }

    /// <summary>Outcome bucket.</summary>
    public required RunResult Result { get; init; }

    /// <summary>Confidence of the automatic determination; None for manual runs.</summary>
    public DetectionConfidence DetectionConfidence { get; init; } = DetectionConfidence.None;

    /// <summary>Origin of the record.</summary>
    public required RunSource Source { get; init; }

    /// <summary>Whether this run counts towards the achievement goal.</summary>
    public bool ContributesToGoal { get; init; } = true;

    /// <summary>True when a human created the record.</summary>
    public bool ManuallyCreated { get; init; }

    /// <summary>True once a human has corrected the record; never reverts to false.</summary>
    public bool ManuallyCorrected { get; init; }

    /// <summary>Recycle-bin flag. Controlled permanent cleanup is allowed only after soft deletion.</summary>
    public bool SoftDeleted { get; init; }

    /// <summary>
    /// True when the software could not see how this run ended and is waiting for the player to
    /// look at it: crash recovery (docs/state-machine.md section 3.9), an exit with no observable
    /// result (section 3.10), a lost observation, faulted capture or connection before entry or another
    /// roulette's pop (section 3.3), a profile lost before entry (once inside the duty a lost profile closes
    /// the run as UNKNOWN without review, section 3.8), and imports. The Collector never clears it by itself.
    /// </summary>
    public bool PendingReview { get; init; }

    /// <summary>
    /// Character profile the run belongs to, of the run's own region; null when it is assigned to
    /// none. Set when the run is created - at match time for a recorded run - and changed afterwards
    /// only by the player (docs/data-model.md, character_profiles).
    /// </summary>
    public long? ProfileId { get; init; }

    /// <summary>Free-text note typed by the user through a correction; never derived from traffic.</summary>
    public string? Note { get; init; }

    /// <summary>
    /// Whether the player joined a duty that was already under way.
    ///
    /// True when the duty's director reported a running timer before it ever announced a start
    /// to this player; false when it announced the start with the player inside; null when
    /// neither was seen - a row written before schema 11, a manual entry that did not say, a
    /// profile that does not observe the two director messages, or a duty left before either
    /// arrived (docs/state-machine.md section 3.14). Counted per attempt by
    /// docs/statistics-definitions.md section 12.2; correctable like any other recorded fact.
    /// </summary>
    public bool? JoinedInProgress { get; init; }

    /// <summary>
    /// 导随心得 attached to this run, or null when it has none.
    ///
    /// Not a <c>mentor_runs</c> column: it lives in <c>run_reflections</c> and is hydrated by
    /// <c>RunRepository</c> on every read, so that every serialised Run carries it. Writing
    /// one does not bump <see cref="Revision"/>.
    /// </summary>
    public RunReflection? Reflection { get; init; }

    /// <summary>
    /// True when the player answered a question the software left open on this run: the latest user
    /// correction that cleared <see cref="PendingReview"/>, or filled a blank job, duty, entry kind or
    /// UNKNOWN result without overruling anything recorded, was not undone by the revision after it.
    ///
    /// Not a <c>mentor_runs</c> column: derived from <c>run_revisions</c> by <c>RunRepository</c> on every
    /// read and by the mutation that writes a revision, like <see cref="Reflection"/>. Character, region,
    /// deletion, restore, undo and system revisions never make it true. The wire field
    /// <c>review_confirmed</c> is this value while the run is not pending review.
    /// </summary>
    public bool ReviewConfirmed { get; init; }

    /// <summary>Provenance of an imported personal record; null for existing captures and manual entries.</summary>
    public RunImportMetadata? ImportMetadata { get; init; }

    /// <summary>
    /// True when the run's first revision is an import: how a record imported before its source and metadata were
    /// stored is still recognised. Not a <c>mentor_runs</c> column: hydrated from <c>run_revisions</c> by
    /// <c>RunRepository</c> on every read, like <see cref="ReviewConfirmed"/>.
    /// </summary>
    [JsonIgnore]
    public bool CreatedByImport { get; init; }

    /// <summary>
    /// Imported provenance, independent of the original capture label on older rows: the same three facts as
    /// <c>RunFilterSql.ImportedHistoryPredicate</c>, so a rule asked in C# and in SQL gets one answer.
    /// </summary>
    [JsonIgnore]
    public bool IsImportedHistory => Source == RunSource.Import || ImportMetadata is not null || CreatedByImport;

    /// <summary>Imported facts still awaiting completion; unknown source time never supplies missing game times.</summary>
    [JsonIgnore]
    public bool IsIncompleteImport => IsImportedHistory
        && (Result == RunResult.Unknown
            || (Result != RunResult.CancelledBeforeEntry
                && (EnteredAtUtc is null || (Result == RunResult.Completed && EndedAtUtc is null))));

    /// <summary>Creation time.</summary>
    public required DateTimeOffset CreatedAtUtc { get; init; }

    /// <summary>Time of the most recent change.</summary>
    public required DateTimeOffset UpdatedAtUtc { get; init; }

    /// <summary>Most recent soft deletion time; null for a live record.</summary>
    public DateTimeOffset? DeletedAtUtc { get; init; }

    /// <summary>How the job was determined. Derived, not stored.</summary>
    [JsonIgnore]
    public JobDetection JobDetection =>
        JobId is null ? JobDetection.Unknown
        : Source == RunSource.AutoNetwork ? JobDetection.Network
        : JobDetection.Manual;

    /// <summary>
    /// True when this run is a confirmed mentor roulette and therefore eligible for
    /// statistics (docs/statistics-definitions.md section 1).
    /// </summary>
    [JsonIgnore]
    public bool IsConfirmedMentor => IsImportedHistory
        ? !PendingReview && Result != RunResult.Unknown
            && (MentorRouletteId is not null || ImportMetadata?.MentorConfirmed == true)
        : Source switch
    {
        RunSource.AutoNetwork => MentorRouletteId is not null,
        RunSource.Manual => true,
        _ => false,
    };
}
