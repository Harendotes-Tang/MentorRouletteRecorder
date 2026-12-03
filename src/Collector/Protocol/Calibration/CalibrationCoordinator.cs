using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Protocol.Sharing;
using MentorRecorder.Collector.Reference;

namespace MentorRecorder.Collector.Protocol.Calibration;

/// <summary>
/// What the player said about one line of the timeline.
///
/// Three answers, not two. WRONG is the strongest: the software identified the wrong message,
/// so the candidate is thrown away and the search starts again - another evening of play.
/// <see cref="Relabel"/> covers the case where the message was right and only its name was
/// wrong (a roulette name against the wrong id in the shipped table): the event is accepted
/// exactly as CORRECT does, and the name the player gives is remembered for the roulette id
/// the software read.
/// </summary>
/// <param name="Verdict">CORRECT, WRONG or RELABEL.</param>
/// <param name="RouletteName">For RELABEL: what the player says that roulette is really called.</param>
public sealed record CalibrationVerdict(string Verdict, string? RouletteName = null)
{
    /// <summary>The software got this line right.</summary>
    public static CalibrationVerdict Correct { get; } = new("CORRECT");

    /// <summary>The software identified the wrong message.</summary>
    public static CalibrationVerdict Wrong { get; } = new("WRONG");

    /// <summary>The right message under the wrong name.</summary>
    /// <param name="name">Name the player gave.</param>
    public static CalibrationVerdict Relabel(string name) => new("RELABEL", name);

    /// <summary>True when the player rejected the line outright.</summary>
    public bool IsWrong => string.Equals(Verdict, "WRONG", StringComparison.Ordinal);

    /// <summary>True when the player corrected the name and kept the line.</summary>
    public bool IsRelabel =>
        string.Equals(Verdict, "RELABEL", StringComparison.Ordinal) &&
        !string.IsNullOrWhiteSpace(RouletteName);
}

/// <summary>A roulette the player named for themselves, to be remembered on this machine.</summary>
/// <param name="RouletteId">Id the software read off the wire.</param>
/// <param name="Name">What the player says it is called.</param>
public sealed record RouletteRenaming(int RouletteId, string Name);

/// <summary>Where calibration stands for the running client.</summary>
public enum CalibrationState
{
    /// <summary>Not calibrating: a profile matches, no template exists, or the client version is unknown.</summary>
    Idle,

    /// <summary>Armed for a build with no profile, but no capture session is running yet.</summary>
    Waiting,

    /// <summary>Capture is running on a build with no profile; evidence is being collected.</summary>
    Observing,

    /// <summary>The draft passed every self-check; the user is asked to confirm the timeline.</summary>
    Ready,

    /// <summary>The evidence contradicts the template; more play will not help.</summary>
    Blocked,

    /// <summary>A local profile was written and, when a session was running, bound to it.</summary>
    Done,
}

/// <summary>What the capture page shows about calibration; part of <c>CaptureStatus</c>.</summary>
/// <param name="State">Where calibration stands.</param>
/// <param name="GameBuild">Build being calibrated.</param>
/// <param name="TemplateProfileId">Shipped profile lending the shapes.</param>
/// <param name="Progress">Progress indicators, once observation started.</param>
/// <param name="Blockers">Why the draft is not ready, in display order.</param>
/// <param name="Events">Timeline for the user to confirm.</param>
/// <param name="BoundAtUtc">When the local profile was bound inside the running session.</param>
/// <param name="LocalProfileId">Profile id written by the last confirmation.</param>
/// <param name="Evidence">Opcode-level summary for diagnostics; null before observation starts.</param>
/// <param name="CarriedSource">Why this run started from the evidence it did; null when not armed.</param>
public sealed record CalibrationStatusSnapshot(
    CalibrationState State,
    string? GameBuild,
    string? TemplateProfileId,
    CalibrationProgress? Progress,
    IReadOnlyList<UserText> Blockers,
    IReadOnlyList<CalibrationEvent> Events,
    DateTimeOffset? BoundAtUtc,
    string? LocalProfileId,
    CalibrationEvidenceSummary? Evidence = null,
    string? CarriedSource = null)
{
    /// <summary>Shared calibration for the running client; none by default.</summary>
    public SharedCalibrationSnapshot Shared { get; init; } = SharedCalibrationSnapshot.None;

    /// <summary>
    /// True when a local profile the player retired through 重新校准 is waiting on disk for this
    /// build and nothing occupies the name it would come back under - that is, when the desktop
    /// may offer 恢复上一份本机校准. Decided by the pipeline, which knows where the profiles live;
    /// this record only carries it.
    /// </summary>
    public bool RetiredLocalProfileAvailable { get; init; }

    /// <summary>Nothing is being calibrated.</summary>
    public static CalibrationStatusSnapshot Idle { get; } = new(
        CalibrationState.Idle, null, null, null, Array.Empty<UserText>(), Array.Empty<CalibrationEvent>(), null, null);
}

/// <summary>
/// Holds the calibration state for one client build across capture sessions: the template,
/// the observer of the current session, the draft derived from it, and what the user has
/// already rejected. Everything that touches disk or the parser stays outside this class; it
/// only decides what may happen next. Callers serialise access.
/// </summary>
public sealed class CalibrationCoordinator
{
    private readonly DutyCatalog _duties;
    private RouletteCatalog _roulettes;
    private CalibrationTemplate? _template;
    private Region _region;
    private string? _build;
    private CalibrationObserver? _observer;
    private CalibrationSnapshot? _carried;
    private string? _carriedSource;
    private CalibrationRejections _rejections = CalibrationRejections.None;

    /// <summary>
    /// Pop opcodes the traffic itself disproved (<see cref="RejectPopOpcode"/>). Also in
    /// <see cref="_rejections"/>; kept apart because 重新观察 forgets what the player rejected but not
    /// what the traffic proved.
    /// </summary>
    private readonly HashSet<ushort> _disproved = new();

    private CalibrationDraft? _draft;
    private int _draftAtMessage = -1;
    private CalibrationState _state = CalibrationState.Idle;
    private DateTimeOffset? _boundAt;
    private string? _localProfileId;
    private string? _provisionalProfileId;
    private HashSet<string> _provisionalLacks = new(StringComparer.Ordinal);
    private IReadOnlyList<ProfileMessage>? _provisionalInForce;
    private bool _provisional;
    private bool _retaining;
    private bool _completing;
    private IReadOnlyList<ProfileMessage>? _completingInForce;
    private int _generation;
    private int _armEpoch;
    private readonly List<DeclaredCandidate> _declared = new();

    /// <summary>Creates a coordinator over the reference tables.</summary>
    /// <param name="duties">Duty table for territory recognition.</param>
    /// <param name="roulettes">Roulette table for plausibility and labels.</param>
    public CalibrationCoordinator(DutyCatalog? duties = null, RouletteCatalog? roulettes = null)
    {
        _duties = duties ?? DutyCatalog.Default;
        _roulettes = roulettes ?? RouletteCatalog.Default;
    }

    /// <summary>Where calibration stands.</summary>
    public CalibrationState State => _state;

    /// <summary>Template in force, when armed.</summary>
    public CalibrationTemplate? Template => _template;

    /// <summary>Build being calibrated, when armed.</summary>
    public string? GameBuild => _build;

    /// <summary>
    /// Bumped by every change of what is being calibrated (arm, disarm, session start, discard,
    /// rejection). A caller that released its lock to do disk work compares it afterwards to
    /// learn whether the draft it acted on is still the one in force.
    /// </summary>
    public int Generation => _generation;

    /// <summary>
    /// Bumped only by arming for another build or template and by disarming - not by a capture
    /// session starting, which <see cref="Generation"/> counts. A download or a bind started for one
    /// epoch is claimed only in that epoch.
    /// </summary>
    public int ArmEpoch => _armEpoch;

    /// <summary>Region of the client being calibrated, when armed.</summary>
    public Region Region => _region;

    /// <summary>
    /// True while a shared profile records and is still being watched (plan §4.1 step 7). A ready draft
    /// is then not put to the player: the profile in force already records, and local calibration only
    /// matters again if that profile is withdrawn.
    /// </summary>
    public bool Retaining => _retaining;

    /// <summary>True while a session may be captured for calibration purposes.</summary>
    public bool Armed => _template is not null && _state != CalibrationState.Done;

    /// <summary>
    /// True while the profile in force infers the match from the queue request. Calibration
    /// keeps running in that case: the profile records mentor roulettes today, and the search
    /// for the server's own announcement continues in the background so it can be replaced by
    /// a stricter one without the player having to notice.
    /// </summary>
    public bool Provisional => _provisional;

    /// <summary>True while evidence is being collected or a draft awaits the user.</summary>
    public bool Active => _state is CalibrationState.Observing or CalibrationState.Ready or CalibrationState.Blocked;

    /// <summary>
    /// Makes the coordinator ready for a build with no profile. Re-arming with the same build
    /// keeps the evidence; a different build starts over, including the rejections.
    /// </summary>
    /// <param name="template">Template lending the shapes.</param>
    /// <param name="region">Region of the client.</param>
    /// <param name="gameBuild">Build of the client.</param>
    public void Arm(CalibrationTemplate template, Region region, string gameBuild)
    {
        ArgumentNullException.ThrowIfNull(template);
        ArgumentException.ThrowIfNullOrWhiteSpace(gameBuild);
        // The catalogue is re-read on every selection, so the same template is a different
        // object each time; identity is the profile, not the reference.
        if (_template is not null && string.Equals(_build, gameBuild, StringComparison.Ordinal) && _region == region &&
            string.Equals(_template.Source.ProfileSha256, template.Source.ProfileSha256, StringComparison.Ordinal))
        {
            return;
        }

        Disarm();
        _template = template;
        _region = region;
        _build = gameBuild;
        _generation++;
        _armEpoch++;
    }

    /// <summary>
    /// Hands the coordinator the evidence an earlier run of the Collector left behind, to be
    /// adopted by the next observer it creates. Ignored once observation has started, and
    /// dropped by <see cref="Discard"/> like everything else the player asked to forget.
    /// </summary>
    /// <param name="carried">Evidence read back from disk, or null when there was none.</param>
    public void Carry(CalibrationSnapshot? carried, string? source = null)
    {
        if (_observer is null)
        {
            _carried = carried;
            _carriedSource = source;
            // What the traffic disproved is kept at once, not only when a session adopts the evidence:
            // 清空校准进度 before the first session drops the carried evidence unread, and must still keep
            // these refused (audit 2026-11-03, C-2; re-review RV1-3).
            if (carried is not null)
            {
                _disproved.UnionWith(carried.Rejections.DisprovedPopOpcodes);
            }
        }
    }

    /// <summary>Why this run started from what it did: OK, NO_FILE, OTHER_TEMPLATE and so on.</summary>
    public string? CarriedSource => _carriedSource;

    /// <summary>
    /// The evidence as it stands, for writing to disk, or null when there is none worth
    /// writing. Taking it costs nothing and changes nothing. It carries what was rejected about it,
    /// so the next run of the Collector does not put a timeline the player marked wrong to them
    /// again (audit 2026-10-20, C-6).
    /// </summary>
    public CalibrationSnapshot? Evidence() => _observer?.Snapshot() is { } snapshot
        ? snapshot with
        {
            // Which of the refused pop opcodes the traffic disproved, so a restart can still tell them
            // from what the player rejected (audit 2026-11-03, C-2).
            Rejections = _rejections with { DisprovedPopOpcodes = new HashSet<ushort>(_disproved) },
        }
        : null;

    /// <summary>
    /// What has to stay on disk after 清空校准进度 while no session observes: an empty snapshot carrying only the pop
    /// opcodes the traffic disproved, or null when there are none, or when evidence is still being observed or carried
    /// (those are written by the ordinary saves). Without it the discard deleted the only file that held them, and a
    /// restart or a re-arm before the next session forgot them (audit 2026-11-03, C-2; re-review RV6-1). Nothing else
    /// survives the discard: no observation, no rejection of the player's, no frequency list.
    /// </summary>
    public CalibrationSnapshot? DisprovedOnly() =>
        _observer is null && _carried is null && _template is not null && _disproved.Count > 0
            ? new CalibrationSnapshot(
                string.Empty,
                Array.Empty<FinderPairHit>(),
                Array.Empty<PopHit>(),
                Array.Empty<ZoneCluster>(),
                new Dictionary<MessageKey, int>(),
                new Dictionary<(PacketDirection, ushort), int>(),
                new Dictionary<ushort, int>(),
                0,
                0,
                0)
            {
                Rejections = CalibrationRejections.None with
                {
                    PopOpcodes = new HashSet<ushort>(_disproved),
                    DisprovedPopOpcodes = new HashSet<ushort>(_disproved),
                },
            }
            : null;

    /// <summary>Forgets everything; the build got a profile or the game went away for good.</summary>
    public void Disarm()
    {
        _template = null;
        _build = null;
        _observer = null;
        _rejections = CalibrationRejections.None;
        _disproved.Clear();
        _draft = null;
        _draftAtMessage = -1;
        _state = CalibrationState.Idle;
        _boundAt = null;
        _localProfileId = null;
        _provisional = false;
        _provisionalProfileId = null;
        _provisionalLacks.Clear();
        _provisionalInForce = null;
        _retaining = false;
        _completing = false;
        _completingInForce = null;
        _carried = null;
        _declared.Clear();
        _generation++;
        _armEpoch++;
    }

    /// <summary>A capture session started on the armed build: start observing it.</summary>
    /// <param name="captureSessionId">Session whose messages will be fed.</param>
    /// <param name="preservePlayerJob">Whether the session belongs to the same client process.</param>
    public void Begin(string captureSessionId, bool preservePlayerJob = true)
    {
        ArgumentException.ThrowIfNullOrEmpty(captureSessionId);
        if (_template is null || _state == CalibrationState.Done)
        {
            return;
        }

        // Evidence survives a re-login on the same build: the new session is adopted by the
        // observer that already holds the previous clusters and pairs.
        if (_observer is null)
        {
            // The observer reads the player's rejections as the draft is derived with them (CurrentDraft).
            _observer = new CalibrationObserver(_template, _region, captureSessionId, _duties, _roulettes, () => _rejections);
            if (_carried is { } carried)
            {
                _observer.AdoptEvidence(carried);
                _rejections = Union(_rejections, carried.Rejections);
                // What the traffic disproved in an earlier run stays apart from what the player rejected,
                // so 清空校准进度 keeps it refused after a restart too (audit 2026-11-03, C-2).
                _disproved.UnionWith(carried.Rejections.DisprovedPopOpcodes);
                if (!_disproved.IsSubsetOf(_rejections.PopOpcodes))
                {
                    _rejections = _rejections with { PopOpcodes = _rejections.PopOpcodes.Union(_disproved).ToHashSet() };
                }

                _carried = null;
            }

            // Candidates are counted from registration on, in every observer of this arm.
            foreach (var candidate in _declared)
            {
                _observer.RegisterCandidate(candidate);
            }
        }
        else
        {
            _observer.AdoptSession(captureSessionId, preservePlayerJob);
        }

        _draft = null;
        _draftAtMessage = -1;
        _state = CalibrationState.Observing;
        _generation++;
    }

    /// <summary>
    /// Starts counting a shared candidate in the current observer and in any observer this arm creates
    /// later (a discard, the first session). Idempotent; forgotten on disarm.
    /// </summary>
    /// <param name="candidate">Candidate rebuilt from a share code.</param>
    public void RegisterCandidate(DeclaredCandidate candidate)
    {
        ArgumentNullException.ThrowIfNull(candidate);
        if (_declared.All(known => !string.Equals(known.CandidateId, candidate.CandidateId, StringComparison.Ordinal)))
        {
            _declared.Add(candidate);
        }

        _observer?.RegisterCandidate(candidate);
    }

    /// <summary>Stops counting a shared candidate.</summary>
    /// <param name="candidateId">Identity it was registered under.</param>
    public void UnregisterCandidate(string candidateId)
    {
        ArgumentException.ThrowIfNullOrEmpty(candidateId);
        _declared.RemoveAll(known => string.Equals(known.CandidateId, candidateId, StringComparison.Ordinal));
        _observer?.UnregisterCandidate(candidateId);
    }

    /// <summary>Records a capture-health reading; false when nothing observes that session.</summary>
    /// <param name="health">Reading from the capture controller.</param>
    public bool RecordSessionHealth(CaptureSessionHealth health)
    {
        ArgumentNullException.ThrowIfNull(health);
        return _observer?.RecordSessionHealth(health) ?? false;
    }

    /// <summary>Says whether the profile in force infers the match from the queue (derived from the profile, not from memory).</summary>
    /// <param name="provisional">True for a queue-inferred local or shared profile.</param>
    /// <param name="profileId">
    /// Id of that profile. The status names it for as long as it is in force, because that is how
    /// the desktop tells "recording while the search goes on" from "not recording yet"; the id a
    /// confirmation leaves behind is gone after a restart or a discard, and the profile is not.
    /// </param>
    /// <param name="lacking">
    /// Optional messages that profile does not declare, out of <see cref="Upgradable"/>. A
    /// profile written before one of them could be named is offered the same inferred match
    /// again once it can: the draft then carries something the profile lacks, and without the
    /// offer the profile could never gain it for the life of the build - every record stays
    /// job-less, or every popup stays silent. Null or empty means it lacks nothing.
    /// </param>
    /// <param name="inForce">
    /// That profile's declared messages. Confirming an upgrade rewrites the profile from the draft
    /// alone, so a draft is offered only when it declares every one of them unchanged (audit
    /// 2026-10-20, C-1). Without them nothing can be compared and no upgrade is offered.
    /// </param>
    public void UseProvisional(
        bool provisional, string? profileId = null, IReadOnlySet<string>? lacking = null,
        IReadOnlyList<ProfileMessage>? inForce = null)
    {
        _provisionalProfileId = provisional ? profileId : null;
        var missing = provisional && lacking is { Count: > 0 }
            ? new HashSet<string>(lacking, StringComparer.Ordinal)
            : new HashSet<string>(StringComparer.Ordinal);
        var messages = provisional ? inForce : null;
        if (_provisional != provisional || !_provisionalLacks.SetEquals(missing) ||
            !ReferenceEquals(_provisionalInForce, messages))
        {
            _provisionalLacks = missing;
            _provisionalInForce = messages;
            _provisional = provisional;
            _draft = null;
            _draftAtMessage = -1;
        }
    }

    /// <summary>
    /// The optional messages an inferred profile can gain from a later draft without the match
    /// itself changing: the job, and the announcement recognised by its timing. Both are add-ons
    /// to a match the player already confirmed once.
    /// </summary>
    public static IReadOnlyList<string> Upgradable { get; } = Array.AsReadOnly(new[]
    {
        CalibratedShape.JobName, CalibratedShape.AnnouncedName,
    });

    /// <summary>Says whether a shared profile in force is still being watched.</summary>
    /// <param name="retaining">True while it has not recorded a complete duty.</param>
    public void UseRetention(bool retaining)
    {
        if (_retaining != retaining)
        {
            _retaining = retaining;
            _draft = null;
            _draftAtMessage = -1;
        }
    }

    /// <summary>
    /// Says whether a finished local profile is waiting to be completed: it reads the server's
    /// own match and records correctly, and it has no <c>PLAYER_JOB</c>, so every record it makes
    /// says 职业未知. Calibration runs on beside it, out of sight, until a draft turns up that can
    /// add the job without changing anything else.
    /// </summary>
    /// <param name="completing">True for such a profile.</param>
    /// <param name="inForce">
    /// That profile's declared messages, which a draft has to reproduce exactly before it may be
    /// offered. Without them nothing can be compared and nothing is ever offered.
    /// </param>
    public void UseCompleting(bool completing, IReadOnlyList<ProfileMessage>? inForce = null)
    {
        var messages = completing ? inForce : null;
        if (_completing == completing && ReferenceEquals(_completingInForce, messages))
        {
            return;
        }

        _completing = completing;
        _completingInForce = messages;
        _draft = null;
        _draftAtMessage = -1;
        if (completing && _state == CalibrationState.Done && _template is not null)
        {
            // The confirmation just written finished calibration without the job. The completing
            // role starts now, on the same template and build, not at the next start of the
            // Collector (audit 2026-11-03, C-3); the caller begins observing.
            _observer = null;
            _carried = null;
            _state = CalibrationState.Idle;
            _generation++;
        }
    }

    /// <summary>
    /// True when a draft may be put to the player as a completion of the profile in force: it
    /// brings the job, and every other message it declares is the message that profile already
    /// declares, name for name and byte for byte.
    ///
    /// The comparison is the one a share code is checked with, over the JSON each message is
    /// written as, so nothing - an opcode, a length, a learned offset, a selector value - can
    /// differ unnoticed. A draft that names the match differently is a replacement, not a
    /// completion: confirming it would swap out a match message that works today for one the
    /// player was never asked about, and 职业未知 is the lesser harm.
    /// </summary>
    /// <param name="draft">Draft just derived.</param>
    private bool Completes(CalibrationDraft? draft)
    {
        if (!_completing || _completingInForce is not { } inForce || draft is null ||
            draft.Status != CalibrationDraftStatus.Ready ||
            !draft.Messages.Any(message => string.Equals(message.Name, CalibratedShape.JobName, StringComparison.Ordinal)))
        {
            return false;
        }

        var proposed = draft.Messages
            .Where(message => !string.Equals(message.Name, CalibratedShape.JobName, StringComparison.Ordinal))
            .ToArray();
        // Neither side may carry a message the other lacks: one the draft dropped would be
        // written out of the profile by the confirmation, which is a loss, not a completion.
        if (proposed.Length != inForce.Count)
        {
            return false;
        }

        return proposed.All(message => inForce.Any(current =>
            string.Equals(current.Name, message.Name, StringComparison.Ordinal) &&
            string.Equals(
                CalibratedProfileDocument.Message(current).ToJsonString(),
                CalibratedProfileDocument.Message(message).ToJsonString(),
                StringComparison.Ordinal)));
    }

    /// <summary>
    /// True when a draft declares every message the queue-inferred profile in force declares, name for
    /// name and byte for byte, compared as <see cref="Completes"/> compares them. Confirming an upgrade
    /// writes the profile from the draft alone, so a draft that lost one of them - the job, ruled out by a
    /// gearset change inside a zone load, or a popup whose timing stopped qualifying - would write it out
    /// of the profile, and every later record would go without it (audit 2026-10-20, C-1).
    /// </summary>
    /// <param name="draft">Draft just derived.</param>
    private bool KeepsInForce(CalibrationDraft draft) =>
        _provisionalInForce is { } inForce &&
        inForce.All(current => draft.Messages.Any(message =>
            string.Equals(message.Name, current.Name, StringComparison.Ordinal) &&
            string.Equals(
                CalibratedProfileDocument.Message(current).ToJsonString(),
                CalibratedProfileDocument.Message(message).ToJsonString(),
                StringComparison.Ordinal)));

    /// <summary>
    /// True when a draft declares every optional message - the territory and the job - that the
    /// queue-inferred profile in force declares. A draft that found the server's announcement replaces
    /// the match the profile infers, so its match messages differ by design; but the confirmation writes
    /// the profile from the draft alone, and a draft that had lost the territory or the job would write
    /// it out of the profile: every later record would go without its duty or say 职业未知 (audit
    /// 2026-11-20, Cb-1). With no profile in force to compare against there is nothing to keep.
    /// </summary>
    /// <param name="draft">Draft just derived.</param>
    private bool KeepsOptionalInForce(CalibrationDraft draft) =>
        _provisionalInForce is not { } inForce ||
        inForce
            .Where(current => current.Name is CalibratedShape.TerritoryName or CalibratedShape.JobName)
            .All(current => draft.Messages.Any(message =>
                string.Equals(message.Name, current.Name, StringComparison.Ordinal)));

    /// <summary>Feeds one decoded message to the observer, when observing.</summary>
    /// <param name="message">Decoded message.</param>
    public void Accept(DecodedMessage message)
    {
        if (_state is CalibrationState.Observing or CalibrationState.Ready or CalibrationState.Blocked)
        {
            _observer?.Accept(message);
        }
    }

    /// <summary>The session ended: close open bursts and re-derive from the retained evidence on the next read.</summary>
    public void Stop()
    {
        if (_observer is null)
        {
            return;
        }

        _observer.Flush();
        // Flush changes cluster membership and outside counts without accepting a message.
        // The message-count cache must not reuse a draft made before those changes.
        _draft = null;
        _draftAtMessage = -1;
    }

    /// <summary>The draft for the evidence seen so far, re-derived when new messages arrived.</summary>
    public CalibrationDraft? CurrentDraft() =>
        _observer is null || _template is null || _state == CalibrationState.Done
            ? _draft
            : CurrentDraft(_observer.Snapshot());

    /// <summary>The draft for one already-taken snapshot, so a caller that also needs the
    /// evidence summary derives both from the same observations.</summary>
    /// <param name="snapshot">Frozen observations to derive from.</param>
    private CalibrationDraft? CurrentDraft(CalibrationSnapshot snapshot)
    {
        if (_observer is null || _template is null || _state == CalibrationState.Done)
        {
            return _draft;
        }

        if (_draft is null || snapshot.MessagesSeen != _draftAtMessage)
        {
            _draft = CalibrationDraft.Derive(snapshot, _template, _rejections, _roulettes);
            _draftAtMessage = snapshot.MessagesSeen;
            var brings = _draft.Messages.Any(message => _provisionalLacks.Contains(message.Name)) &&
                KeepsInForce(_draft);
            _state = StateFor(
                _draft.Status, _draft.MatchSource, _provisional, _retaining, brings, _completing, Completes(_draft),
                KeepsOptionalInForce(_draft));
        }

        return _draft;
    }

    /// <summary>The state a freshly derived draft puts calibration in.</summary>
    /// <param name="status">Status of the draft.</param>
    /// <param name="source">Where the draft gets the match from.</param>
    /// <param name="provisional">A queue-inferred profile is in force and recording.</param>
    /// <param name="retaining">A shared profile is in force and still being watched.</param>
    /// <param name="brings">The draft declares an optional message the profile in force lacks.</param>
    /// <param name="completing">A finished local profile without the job is in force and recording.</param>
    /// <param name="completes">That profile can take this draft's job without changing anything else.</param>
    /// <param name="keepsOptional">
    /// The draft declares every optional message (territory, job) the queue-inferred profile in force
    /// declares; one that does not would write it out of the profile on confirmation.
    /// </param>
    internal static CalibrationState StateFor(
        CalibrationDraftStatus status, CalibrationMatchSource source, bool provisional, bool retaining,
        bool brings = false, bool completing = false, bool completes = false, bool keepsOptional = true) => status switch
    {
        // A finished profile is already recording, so nothing here is urgent and nothing is
        // shown (Snapshot reports IDLE for every state but READY). Only a draft that adds the
        // job and leaves the rest alone is worth a question.
        _ when completing => completes ? CalibrationState.Ready : CalibrationState.Observing,
        CalibrationDraftStatus.Ready when provisional && source == CalibrationMatchSource.QueueRequest && brings
            => CalibrationState.Ready,
        // A provisional profile is already in force, so re-proposing the same inferred
        // match would ask the player to confirm what they confirmed once already. Only
        // a draft that found the server's own announcement is worth interrupting for.
        CalibrationDraftStatus.Ready when provisional && source == CalibrationMatchSource.QueueRequest
            => CalibrationState.Observing,
        // The announcement is worth interrupting for only when confirming it keeps the territory and
        // the job the profile in force records (audit 2026-11-20, Cb-1).
        CalibrationDraftStatus.Ready when provisional && !keepsOptional => CalibrationState.Observing,
        CalibrationDraftStatus.Ready when retaining => CalibrationState.Observing,
        CalibrationDraftStatus.Ready => CalibrationState.Ready,
        // BLOCKED reads "本机校准无法继续，当前不会生成记录" on the card. With a profile in force
        // and recording, a search underneath it that got stuck is a missed upgrade, not a
        // failure to record, and the card must not say otherwise.
        CalibrationDraftStatus.Blocked when provisional || retaining => CalibrationState.Observing,
        CalibrationDraftStatus.Blocked => CalibrationState.Blocked,
        _ => CalibrationState.Observing,
    };

    /// <summary>What the capture page shows.</summary>
    public CalibrationStatusSnapshot Snapshot()
    {
        // One snapshot feeds both halves: two would let a cached draft sit beside a freshly
        // counted evidence summary and contradict it.
        var observations = _observer is not null && _template is not null ? _observer.Snapshot() : null;
        var draft = observations is null ? CurrentDraft() : CurrentDraft(observations);
        if (_template is null && _state == CalibrationState.Idle)
        {
            return CalibrationStatusSnapshot.Idle;
        }

        var blockers = draft?.Blockers ?? Array.Empty<UserText>();
        if (_provisional)
        {
            // The player is recording already; what is left is an upgrade, so the card must not
            // read like a failure. The line replaces the draft's own blockers rather than
            // joining them: those describe a calibration that has not started working yet.
            //
            // Unless that upgrade is stuck. A blocked draft never unblocks by itself - an overflowed
            // table stays overflowed, and the evidence is carried from run to run - so telling the
            // player that two more roulettes will do it is a promise the software cannot keep.
            //
            // Party queues matter to calibration only: the mentor roulette can only be queued
            // alone, so the player always sends that request and no mentor run is ever missed
            // for being queued by someone else.
            //
            // And unless the search has found something: then the card asks the player to check a
            // timeline, and "still looking, will ask you once found" under that question contradicts
            // it (audit 2026-10-03, OCal-9).
            //
            // And what the search is for comes from what the profile in force lacks: beside one that
            // already recognises the popup, "still trying to recognise the popup" is untrue (audit
            // 2026-10-20, C-7).
            //
            // The same goes for the stuck card: beside a profile that reads the popup, "仅靠排队和进本核对时，记入的是
            // 排队时间" is untrue, so it says what that profile records instead (re-review 2026-10-20, RV1-3).
            var lacksPopup = _provisionalLacks.Contains(CalibratedShape.AnnouncedName);
            blockers = _state == CalibrationState.Ready && draft is not null
                ? ProvisionalOffer(draft)
                : draft?.Status == CalibrationDraftStatus.Blocked
                ? lacksPopup
                    ? new[]
                    {
                        CollectorTexts.CalibrationProvisionalRecording(),
                        CollectorTexts.CalibrationProvisionalBlocked(),
                    }
                    : new[]
                    {
                        CollectorTexts.CalibrationProvisionalRecordingPopup(),
                        CollectorTexts.CalibrationProvisionalBlockedMore(),
                    }
                : new[]
                {
                    lacksPopup
                        ? CollectorTexts.CalibrationProvisionalSearching()
                        : _provisionalLacks.Contains(CalibratedShape.JobName)
                            ? CollectorTexts.CalibrationProvisionalSearchingJob()
                            : CollectorTexts.CalibrationProvisionalSearchingMore(),
                };
        }
        else if (_retaining)
        {
            blockers = new[]
            {
                CollectorTexts.CalibrationSharedRetaining(),
            };
        }
        else if (_completing && _state == CalibrationState.Ready)
        {
            // The card's READY headline counts the lines to check and says recording can start
            // afterwards; here recording never stopped, so this line has to say what is really
            // on offer before the player reads the timeline.
            blockers = new[]
            {
                CollectorTexts.CalibrationCompletingJobFound(),
            };
        }

        return new CalibrationStatusSnapshot(
            // A finished profile that is quietly looking for the job reports IDLE, so the card
            // stays off the page: the player is recording, nothing is wrong, and there is
            // nothing for them to do until the job can actually be added. One this run of the
            // Collector just wrote still reads DONE, as any other confirmation does (C-3).
            _completing && _state != CalibrationState.Ready
                ? _localProfileId is null ? CalibrationState.Idle : CalibrationState.Done
                : _state == CalibrationState.Idle && Armed ? CalibrationState.Waiting : _state,
            _build,
            _template?.Source.ProfileId,
            draft?.Progress,
            blockers,
            draft?.Events ?? Array.Empty<CalibrationEvent>(),
            _boundAt,
            _localProfileId ?? _provisionalProfileId,
            observations is not null && _template is not null
                ? CalibrationEvidenceSummary.From(observations, _template)
                : null,
            _carriedSource);
    }

    /// <summary>
    /// The line a ready draft beside a recording, queue-inferred profile is put to the player with.
    /// The card's READY headline says recording can start once the lines are checked; here it never
    /// stopped, so the line says what confirming brings and that nothing waits on it.
    /// </summary>
    /// <param name="draft">The ready draft.</param>
    private UserText[] ProvisionalOffer(CalibrationDraft draft)
    {
        if (draft.MatchSource != CalibrationMatchSource.QueueRequest)
        {
            return new[]
            {
                CollectorTexts.CalibrationProvisionalPopFound(),
            };
        }

        bool Brings(string name) => _provisionalLacks.Contains(name) &&
            draft.Messages.Any(message => string.Equals(message.Name, name, StringComparison.Ordinal));
        var job = Brings(CalibratedShape.JobName);
        var announced = Brings(CalibratedShape.AnnouncedName);
        return new[]
        {
            job && announced
                ? CollectorTexts.CalibrationProvisionalJobAndPop()
                : job
                    // Beside a profile that reads the popup already, "recorded at queue time" is untrue,
                    // as on the searching and the stuck card (audit 2026-11-03, C-5).
                    ? _provisionalLacks.Contains(CalibratedShape.AnnouncedName)
                        ? CollectorTexts.CalibrationProvisionalJobOnly()
                        : CollectorTexts.CalibrationProvisionalJobOnlyPopup()
                    : CollectorTexts.CalibrationProvisionalPopOnly(),
        };
    }

    /// <summary>
    /// Checks the user's verdicts against the current draft. Returns the draft when every
    /// event that needs confirmation was marked correct; records the rejection and returns
    /// null when any was marked wrong. Missing verdicts are a bad request.
    /// </summary>
    /// <param name="verdicts">Verdict per event id: CORRECT or WRONG.</param>
    public CalibrationDraft? Judge(IReadOnlyDictionary<string, CalibrationVerdict> verdicts) =>
        Judge(verdicts, out _);

    /// <summary>
    /// Checks the user's verdicts against the current draft, and reports the names they
    /// corrected along the way.
    /// </summary>
    /// <param name="verdicts">Verdict per event id.</param>
    /// <param name="renamings">Roulettes the player named; empty unless they corrected one.</param>
    public CalibrationDraft? Judge(
        IReadOnlyDictionary<string, CalibrationVerdict> verdicts, out IReadOnlyList<RouletteRenaming> renamings)
    {
        ArgumentNullException.ThrowIfNull(verdicts);
        renamings = Array.Empty<RouletteRenaming>();
        var draft = CurrentDraft();
        if (draft is null || draft.Status != CalibrationDraftStatus.Ready || _state != CalibrationState.Ready)
        {
            throw new CollectorException(
                ErrorCodes.CalibrationNotReady,
                CollectorTexts.CalibrationNotReady(),
                new Dictionary<string, object?> { ["state"] = _state.ToString().ToUpperInvariant() });
        }

        var wrong = new List<CalibrationEvent>();
        var corrected = new List<RouletteRenaming>();
        foreach (var item in draft.Events.Where(item => item.RequiresConfirmation))
        {
            if (!verdicts.TryGetValue(item.EventId, out var verdict))
            {
                throw CollectorException.BadRequest(CollectorTexts.CalibrationVerdictMissing(item.Label), "payload.verdicts");
            }

            if (verdict.IsWrong)
            {
                wrong.Add(item);
                continue;
            }

            if (!verdict.IsRelabel)
            {
                continue;
            }

            // A name can only be corrected on a line that carries an id to attach it to. On
            // anything else the correction has nowhere to go, and silently dropping it would
            // tell the player their answer was taken when it was not.
            if (item.RouletteId is not { } rouletteId || rouletteId is < 0 or > int.MaxValue)
            {
                throw CollectorException.BadRequest(
                    CollectorTexts.CalibrationRelabelNotPossible(item.Label), "payload.verdicts");
            }

            corrected.Add(new RouletteRenaming((int)rouletteId, verdict.RouletteName!.Trim()));
        }

        renamings = corrected;

        if (wrong.Count == 0)
        {
            return draft;
        }

        _rejections = Rejecting(draft, wrong);
        _draft = null;
        _draftAtMessage = -1;
        _state = CalibrationState.Observing;
        _generation++;
        return null;
    }

    /// <summary>
    /// The rejections a set of wrong lines adds: each line costs the candidate it was built on and
    /// nothing else (audit 2026-10-03, OCal-2).
    ///
    /// A 排本 line is about the request/echo pairs it stood for. A 进入副本 or 离开副本 line is about
    /// that burst being the duty this match led to - when the match was inferred from a queue
    /// request, the line says so - and never about the zone marker, which takes far more than one
    /// burst to name: rejecting the marker over it blocked the draft with "需要新版本的软件". A 匹配
    /// 弹窗 line is about the message that announced the match: the timed announcement, the reply's
    /// "matched" state - not the reply opcode, which still answers every request - or the
    /// announcement found as a message of its own.
    /// </summary>
    /// <param name="draft">The draft the lines came from.</param>
    /// <param name="wrong">Lines marked wrong.</param>
    private CalibrationRejections Rejecting(CalibrationDraft draft, IReadOnlyList<CalibrationEvent> wrong)
    {
        var pops = new HashSet<ushort>(_rejections.PopOpcodes);
        var timed = new HashSet<ushort>(_rejections.TimedOpcodes);
        var states = new List<(ushort Opcode, IReadOnlyList<CalibrationSelectorReading> Selectors)>(_rejections.MatchStates);
        var requests = new HashSet<DateTimeOffset>(_rejections.Requests);
        var entries = new HashSet<DateTimeOffset>(_rejections.Entries);
        var exits = new HashSet<DateTimeOffset>(_rejections.Exits);
        var pop = draft.Messages.FirstOrDefault(message => message.Name == CalibratedShape.PopName);
        foreach (var line in wrong)
        {
            switch (line.Kind)
            {
                case "finder_request":
                    requests.Add(line.AtUtc);
                    break;
                case "duty_enter":
                    entries.Add(line.AtUtc);
                    break;
                case "duty_exit":
                    exits.Add(line.AtUtc);
                    break;
                // On a draft that recognised the announcement by its timing, every "匹配弹窗" line
                // came from that announcement - the queue request has its own lines - so a wrong
                // one costs the announcement and leaves the request, and the recording that rests
                // on it, alone.
                case "pop" when draft.TimedAnnouncement is { } announced:
                    timed.Add(announced.Shape.Opcode);
                    break;
                case "pop" when draft.MatchSource == CalibrationMatchSource.ReplyState && pop is not null:
                    if (!states.Any(state => state.Opcode == pop.Opcode &&
                            CalibrationObserver.SameSelectors(state.Selectors, draft.MatchSelectors)))
                    {
                        states.Add((pop.Opcode, draft.MatchSelectors));
                    }

                    break;
                case "pop" when pop is not null:
                    pops.Add(pop.Opcode);
                    break;
            }
        }

        return new CalibrationRejections(pops, _rejections.ZoneKeys)
        {
            TimedOpcodes = timed,
            MatchStates = states,
            Requests = requests,
            Entries = entries,
            Exits = exits,
        };
    }

    /// <summary>What two sets of rejections reject between them.</summary>
    /// <param name="left">One set.</param>
    /// <param name="right">The other.</param>
    private static CalibrationRejections Union(CalibrationRejections left, CalibrationRejections right) =>
        new(left.PopOpcodes.Union(right.PopOpcodes).ToHashSet(), left.ZoneKeys.Union(right.ZoneKeys).ToHashSet())
        {
            TimedOpcodes = left.TimedOpcodes.Union(right.TimedOpcodes).ToHashSet(),
            MatchStates = left.MatchStates
                .Concat(right.MatchStates.Where(state => !left.MatchStates.Any(known =>
                    known.Opcode == state.Opcode && CalibrationObserver.SameSelectors(known.Selectors, state.Selectors))))
                .ToArray(),
            Requests = left.Requests.Union(right.Requests).ToHashSet(),
            Entries = left.Entries.Union(right.Entries).ToHashSet(),
            Exits = left.Exits.Union(right.Exits).ToHashSet(),
        };

    /// <summary>
    /// Refuses a CONTENT_FINDER_POP opcode for good, the way a WRONG verdict refuses one the
    /// player rejected: the traffic itself disproved it - a message that carried three different
    /// roulette ids inside one second is a list, not an announcement - so proposing it again
    /// would walk the same machine back into the same wrong profile.
    ///
    /// Arming for another build or template forgets it, exactly as it forgets what the player
    /// rejected, because an opcode means nothing across builds. Callers withdrawing a profile
    /// therefore reject after re-arming, not before.
    /// </summary>
    /// <param name="opcode">Opcode the traffic disproved.</param>
    public void RejectPopOpcode(ushort opcode)
    {
        _disproved.Add(opcode);
        if (_rejections.PopOpcodes.Contains(opcode))
        {
            return;
        }

        _rejections = _rejections with
        {
            PopOpcodes = new HashSet<ushort>(_rejections.PopOpcodes) { opcode },
        };
        _draft = null;
        _draftAtMessage = -1;
        _generation++;
    }

    /// <summary>
    /// The local profile was written; remember it. A profile that reads the server's own
    /// announcement finishes calibration. One that infers the match from the queue keeps the
    /// observer alive instead, because the announcement is still worth finding and the evidence
    /// collected so far is the head start.
    /// </summary>
    /// <param name="localProfileId">Profile id written.</param>
    /// <param name="boundAtUtc">When it was bound inside the running session, or null.</param>
    /// <param name="provisional">True when the written profile infers the match from the queue.</param>
    public void MarkDone(string localProfileId, DateTimeOffset? boundAtUtc, bool provisional = false)
    {
        _localProfileId = localProfileId;
        _boundAt = boundAtUtc;
        _provisional = provisional;
        if (provisional)
        {
            _draft = null;
            _draftAtMessage = -1;
            _state = _observer is null ? CalibrationState.Waiting : CalibrationState.Observing;
            _generation++;
            return;
        }

        _observer = null;
        _retaining = false;
        _completing = false;
        _completingInForce = null;
        _state = CalibrationState.Done;
    }

    /// <summary>
    /// Replaces the roulette names the timeline is written with, and drops the cached draft so
    /// the next read renders under them.
    /// </summary>
    /// <param name="roulettes">Catalogue to use from now on.</param>
    public void UseRoulettes(RouletteCatalog roulettes)
    {
        ArgumentNullException.ThrowIfNull(roulettes);
        _roulettes = roulettes;
        _draft = null;
        _draftAtMessage = -1;
    }

    /// <summary>Throws away the evidence of the current session and starts observing again.</summary>
    /// <param name="captureSessionId">Running session, or null when none is running.</param>
    public void Discard(string? captureSessionId)
    {
        if (_template is null || _state == CalibrationState.Done)
        {
            return;
        }

        _draft = null;
        _draftAtMessage = -1;
        _generation++;
        _observer = null;
        // 重新观察 means "forget what you saw", and evidence read back from disk is exactly
        // that; leaving it to be adopted by the next observer would make the button a no-op.
        _carried = null;
        // What the player rejected goes with it: kept, a line marked wrong outlived the button that
        // promises a fresh start (audit 2026-10-03, OCal-2). What the traffic disproved stays.
        _rejections = CalibrationRejections.None with { PopOpcodes = new HashSet<ushort>(_disproved) };
        if (captureSessionId is not null)
        {
            Begin(captureSessionId);
        }
        else
        {
            _observer = null;
            _state = CalibrationState.Idle;
        }
    }
}
