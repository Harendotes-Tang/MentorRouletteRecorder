using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Protocol.Calibration;
using System.Diagnostics;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.StateMachine;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Parsing;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Protocol.Sharing;
using MentorRecorder.Collector.Reference;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Storage;
using MentorRecorder.Collector.Storage.Repositories;
using CaptureLifecycleListener = MentorRecorder.Collector.Capture.ICaptureLifecycleListener;
using CaptureParserErrorView = MentorRecorder.Collector.Capture.ParserErrorView;
using CaptureParserStats = MentorRecorder.Collector.Capture.IParserStats;
using CaptureProfileProvider = MentorRecorder.Collector.Capture.IGameAwareProfileStatusProvider;
using CaptureProfileSnapshot = MentorRecorder.Collector.Capture.ProfileStatusSnapshot;

namespace MentorRecorder.Collector.Protocol.Pipeline;

/// <summary>A consistent answer for the <c>GetCurrentRun</c> IPC message.</summary>
/// <param name="State">Current state-machine state.</param>
/// <param name="Run">Run in flight, or null when no run is active.</param>
/// <param name="ElapsedMs">
/// Time the run in flight has spent in its duty: monotonic time since its entry, null until it
/// entered one (audit 2026-10-20, D1-3).
/// </param>
/// <param name="DutyPhase">Optional overlay stage for a supported active run.</param>
public sealed record LiveRunSnapshot(RunState State, MentorRun? Run, long? ElapsedMs, string? DutyPhase);

/// <summary>
/// Production bridge from the Phase-2 capture queue to the Phase-3 profile parser, state
/// machine and persistence path.
///
/// A profile is selected from the exact <see cref="GameProcessDetection"/> used by capture
/// pre-flight, and a capture session never re-selects on its own: a client update or a changed
/// profile directory cannot silently reinterpret packets halfway through a run. The parser does
/// change inside a session, always over a file re-loaded from disk and never over an in-memory
/// draft, on these occasions only:
/// <list type="bullet">
/// <item>a session that has been a pure counting sink binds a local profile the player just
/// confirmed (<see cref="ConfirmCalibration"/>), replaying first what it saw of that profile's
/// messages while the card waited, or a shared profile that passed verification, draining what
/// it staged meanwhile;</item>
/// <item>a confirmation that rewrites the profile in force, or takes over from a shared one, and a
/// shared profile that outranks the one in force are swapped in only between runs - owed while a
/// run is in flight or a queue request is parked, and settled after the message that ends it;</item>
/// <item>a profile taken out of use - disproved by this machine's traffic, revoked or
/// contradicted as a shared code, refused or retired by the player, or set aside for a retired
/// local profile the player restores - stops recording at once, the run in flight closed as a
/// stopped capture closes it, and whatever the reloaded catalogue then selects binds in its
/// place.</item>
/// </list>
/// When no verified profile matches, this bridge behaves as a bounded counting sink and writes no
/// run data, preserving the diagnostics-only fail-closed path.
/// </summary>
public sealed partial class LiveProtocolPipeline :
    IDecodedMessageSink,
    CaptureParserStats,
    CaptureProfileProvider,
    CaptureLifecycleListener,
    MentorRecorder.Collector.Capture.ICaptureHealthListener,
    ISharedCalibrationHost
{
    private readonly object _gate = new();
    private readonly SqliteDatabase _database;
    private readonly IClock _clock;
    private readonly LiveEventBus _liveEvents;
    private readonly RunRepository _runs;
    private readonly ParserErrorRepository _parserErrors;
    private Func<GameProcessDetection, ProfileSelection> _select;
    private readonly Func<GameProcessDetection, ProtocolProfile?>? _selectCandidate;
    private readonly CalibrationServices _calibrationServices;
    private readonly CalibrationCoordinator _calibration = new();
    private bool _autoCalibrationEnabled;
    private DateTimeOffset? _calibrationBoundAt;
    private TimeSpan _calibrationLastDerive;
    private TimeSpan _calibrationLastSave;

    private readonly CalibrationEvidencePersistence _evidencePersistence;

    private string _calibrationSignature = string.Empty;
    private readonly SharedCalibrationSession _shared;
    private string? _boundProfileId;
    private StateMachineMemory? _sessionCarried;
    private GameProcessDetection? _sessionGame;

    /// <summary>
    /// A run just ended inside the message being parsed, so shared calibration is owed a look the moment
    /// that message is finished with: what it may do - withdraw a revoked profile, swap in a better one -
    /// replaces the parser, which must never happen underneath the event being applied.
    /// </summary>
    private bool _sharedIdleAgain;

    /// <summary>
    /// Id of a shared profile that was selected while the profile it outranks could not be taken out of
    /// the running session - a run was under way, or a queue request was parked. Settled after the first
    /// message that leaves the machine between runs (<c>SettleOwedSharedSwap</c>); never outlives the session.
    /// </summary>
    private string? _sharedSwapOwed;

    /// <summary>
    /// A shared profile selected for the counting session whose row would not take it when the bind was committed, the
    /// staging that bind was to drain, fed since like a candidate's, and how many entries it held at the last try. Bound
    /// after a later message (<c>SettleOwedSharedBind</c>); forgotten once any parser is bound and with the session
    /// (review 2026-12-16).
    /// </summary>
    private (ProtocolProfile Profile, SharedCandidateStage Stage, int Tried)? _sharedBindOwed;

    /// <summary>Raised under the pipeline lock whenever calibration changes state.</summary>
    public event Action<CalibrationState>? CalibrationChanged;

    /// <summary>
    /// Raised under the pipeline lock when the parser in force saw the clear signal (CN and GLOBAL), and when the
    /// player left a duty the signal completed (<see cref="DutyClearTally"/>). For the diagnostic log.
    /// </summary>
    public event Action<DutyClearNote>? DutyClearObserved;

    /// <summary>
    /// Raised under the pipeline lock when a duty-start signal (CN and GLOBAL) met a run in a duty and decided how
    /// the player got in, or contradicted an earlier decision (<see cref="DutyStartTally"/>). For the
    /// diagnostic log.
    /// </summary>
    public event Action<DutyStartNote>? DutyStartObserved;

    /// <summary>
    /// Raised when a confirmed calibration could not be written or selected: an event name, the
    /// selector's English reason when there is one, and the exception when there is one. For the local
    /// diagnostic log only; the player is told in a catalogue sentence that carries neither the
    /// system's words nor a path (audit 2026-11-03, C-7).
    /// </summary>
    public event Action<string, string?, Exception?>? CalibrationFault;

    /// <summary>
    /// How much captured time passes between two re-derivations of the calibration draft.
    /// Measured on the capture source's own clock, the one every message carries, so the
    /// throttle is the same whether the traffic is live or replayed.
    /// </summary>
    public static readonly TimeSpan CalibrationDeriveInterval = TimeSpan.FromSeconds(2);

    /// <summary>
    /// How often the evidence is written to disk while observing. Evidence is also written
    /// when capture stops, which covers the ordinary "quit the software" case; this covers the
    /// ones that do not ask - a crash, a power cut, a machine that went to sleep - and is slow
    /// enough that a two-hour session costs a couple of dozen small writes.
    /// </summary>
    public static readonly TimeSpan CalibrationSaveInterval = TimeSpan.FromMinutes(2);
    private GameProcessDetection _game = GameProcessDetection.NotRunning;
    private bool _candidateEnabled;
    private ProtocolProfile? _candidateProfile;
    private CandidateObserver? _candidateObserver;

    /// <summary>只向候选账本发布，不能接入语义事件/正式统计路径。</summary>
    public event Action<CandidateObservation>? CandidateObserved;
    private IReadOnlySet<ushort> _researchOpcodes = new HashSet<ushort>();

    public string? CandidateProfileId { get { lock (_gate) return _candidateProfile?.ProfileId; } }
    public bool CandidateValidationEnabled { get { lock (_gate) return _candidateEnabled; } }

    private (Region Region, string? GameBuild) _hypothesisKey;
    private IReadOnlyList<CandidateHypothesisView>? _hypothesisCache;
    private ProtocolProfile? _hypothesisProfile;

    /// <summary>The candidate profile <see cref="DescribeCandidateHypotheses"/> describes, or null.</summary>
    public ProtocolProfile? CandidateDisplayProfile()
    {
        lock (_gate)
        {
            DescribeCandidateHypotheses();
            return _hypothesisProfile;
        }
    }

    /// <summary>
    /// Every CANDIDATE profile the catalogue holds, used only to label the whitelist while the
    /// client build is unknown - no client running and none remembered as installed - and
    /// exactly one candidate exists. Injectable so tests never depend on the shipped catalogue.
    /// </summary>
    public Func<IReadOnlyList<ProtocolProfile>> ListCandidateProfiles { get; init; } = static () =>
        ProfileCatalog.LoadDefault(allowCandidate: true).Entries
            .Select(entry => entry.Profile)
            .Where(profile => profile is { Status: ProfileCompatibilityStatus.Candidate })
            .Select(profile => profile!)
            .ToArray();

    /// <summary>
    /// Hypotheses of the candidate profile for the current client, for display. Resolved
    /// whether or not candidate validation is on, so the whitelist can be labelled before
    /// the switch is flipped; cached per (region, build) because the selector reads the
    /// catalogue from disk. Never touches the formal selection.
    /// </summary>
    public IReadOnlyList<CandidateHypothesisView> DescribeCandidateHypotheses()
    {
        lock (_gate)
        {
            var key = (_game.Region, _game.GameBuild);
            if (_hypothesisCache is not null && key == _hypothesisKey)
            {
                return _hypothesisCache;
            }

            var profile = _candidateProfile;
            if (profile is null)
            {
                try
                {
                    profile = string.IsNullOrWhiteSpace(_game.GameBuild)
                        ? SingleCandidateOrNull(ListCandidateProfiles())
                        : _selectCandidate?.Invoke(_game);
                }
                catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
                {
                    profile = null;
                }
            }

            _hypothesisKey = key;
            _hypothesisProfile = profile;
            _hypothesisCache = profile is null
                ? Array.Empty<CandidateHypothesisView>()
                : profile.Hypotheses.Select(h => CandidateHypothesisView.From(profile, h)).ToArray();
            return _hypothesisCache;
        }
    }

    private ProfileSelection _selection;
    private CountingSink _counting = new();
    private ProfileMessageParser? _parser;
    private IDutyStage? _dutyStage;
    private readonly DutyStageCalibrationStore _stageCalibration;
    // Only the bound CN build supplies the supplemental encounter signals.
    private ProtocolProfile? _dutyStageProfile;
    private string? _dutyStageConnection;
    private SemanticEventProcessor? _processor;

    /// <summary>
    /// The sink the bound parser feeds: the processor, a watch in front of it, or the duty-clear tally in
    /// front of either. The drain of a shared bind's staging goes through it too, so a staged clear is
    /// counted the way a live one is (<see cref="DrainStaged"/>). Null while no parser is bound.
    /// </summary>
    private ISemanticEventSink? _boundSink;

    /// <summary>
    /// Watches the clear signal (CN and GLOBAL) for the parser in force, when its profile observes the signal, and
    /// adds what it sees to <see cref="_dutyClearCounts"/>; null otherwise and while no parser is bound
    /// (<see cref="DutyClearTally"/>).
    /// </summary>
    private DutyClearTally? _dutyClear;

    /// <summary>
    /// Reports the duty-start signals (CN and GLOBAL) for the parser in force, when its profile observes them
    /// (<see cref="DutyStartTally"/>); null otherwise and while no parser is bound.
    /// </summary>
    private DutyStartTally? _dutyStart;

    /// <summary>
    /// The clear counts (CN and GLOBAL) of the capture session: new when a session starts, kept across every rebind,
    /// swap and withdrawal within it, and still readable once it has stopped, for its closing log line.
    /// </summary>
    private DutyClearCounts _dutyClearCounts = new();

    private Stopwatch? _sessionTimer;

    /// <summary>Runs from the moment the run in flight was seen entering its duty; null before that.</summary>
    private Stopwatch? _runTimer;

    /// <summary>The run <see cref="_runTimer"/> times.</summary>
    private string? _runTimerRunId;

    /// <summary>
    /// How long the run had already been in its duty when <see cref="_runTimer"/> started,
    /// including any silence before a delayed calibration bound.
    /// </summary>
    private TimeSpan _runTimerOffset;
    private TimeSpan? _lastMessageMono;
    private (IClock? Clock, TimeSpan At) _lastMessageReceivedAt;
    private string? _sessionId;
    private bool _active;
    // Unlike the processor's last transaction result, a lost observation fences the entire
    // session. Only the stop may still write, with the time and reason of its first attempt.
    private string? _sessionStorageError;
    private (CaptureEndReason Reason, DateTimeOffset AtUtc, TimeSpan Mono)? _pendingStop;

    /// <summary>
    /// Directions of connections, by the opaque key their messages carry, that delivered at least one
    /// message the bound parser - or the staging a shared bind drained - turned into an event this
    /// session. Giving up one of them is a gap in the run's sequence; giving up any other - the chat
    /// server's connection, or the zone connection's outbound direction on a profile that parses
    /// nothing the client sends - is not (see <see cref="OnDirectionDamaged"/>; audit 2026-10-03, V2-1).
    /// </summary>
    private readonly HashSet<(string ConnectionKey, MessageDirection Direction)> _profileConnections = new();

    /// <summary>
    /// Directions remembered in <see cref="_profileConnections"/> before every damaged direction
    /// counts as a gap again: past it the set can no longer say which direction carries the run.
    /// </summary>
    internal const int MaxProfileConnections = 256;

    /// <summary>Creates a bridge with an injectable, deterministic profile selector.</summary>
    /// <param name="database">Collector database; the sole writer remains this process.</param>
    /// <param name="clock">Clock for persisted diagnostics and lifecycle events.</param>
    /// <param name="liveEvents">Event bus used to invalidate the Desktop's cached views.</param>
    /// <param name="select">
    /// Selection function. Production supplies the on-disk profile catalogue; tests may
    /// supply an in-memory verified profile without putting synthetic data on the live path.
    /// </param>
    public LiveProtocolPipeline(
        SqliteDatabase database,
        IClock clock,
        LiveEventBus liveEvents,
        Func<GameProcessDetection, ProfileSelection> select,
        Func<GameProcessDetection, ProtocolProfile?>? selectCandidate = null,
        CalibrationServices? calibration = null)
    {
        ArgumentNullException.ThrowIfNull(database);
        ArgumentNullException.ThrowIfNull(clock);
        ArgumentNullException.ThrowIfNull(liveEvents);
        ArgumentNullException.ThrowIfNull(select);

        _database = database;
        // Whoever holds this pipeline's lock holds the capture thread behind it, so a wait for the database under the
        // lock is a live-capture wait on every thread, not only inside the scopes below (review 2026-12-16 M5).
        database.AnnounceWaitsUnder(_gate);
        _clock = clock;
        _liveEvents = liveEvents;
        _runs = new RunRepository(database);
        _stageCalibration = new DutyStageCalibrationStore(database.Path,
            (eventName, error) => RaiseCalibrationFault(eventName, null, error));
        _parserErrors = new ParserErrorRepository(database, clock);
        // Wrapped like every reloaded selector: should a withdrawal find no catalogue to re-read, this one stays in
        // force and must not hand the withdrawn profile back (review 2026-12-14, item 41).
        _select = WithoutWithdrawn(select);
        _selectCandidate = selectCandidate ?? (game => new ProfileSelector(ProfileCatalog.LoadDefault(allowCandidate: true))
            .SelectCandidate(game.Region, game.GameBuild, enabled: true));
        var settingsRepository = new SettingsRepository(database, clock);
        var settings = CaptureSettingsStore.Read(settingsRepository);
        _candidateEnabled = settings.CandidateValidationEnabled;
        _researchOpcodes = ParseResearchOpcodes(settings.ResearchPayloadOpcodes);
        _calibrationServices = calibration ?? CalibrationServices.Default;
        _evidencePersistence = new CalibrationEvidencePersistence(
            _gate, _calibrationServices.SaveEvidence, _calibrationServices.DeleteEvidence);
        _autoCalibrationEnabled = settings.AutoCalibrationEnabled;
        _shared = new SharedCalibrationSession(
            _gate, this, _calibrationServices, clock, settingsRepository, settings.SharedCalibrationEnabled);
        InitializeCharacterIdentity(settingsRepository, settings.CharacterIdentificationEnabled);
        _selection = SafeSelect(GameProcessDetection.NotRunning);
        if (_candidateEnabled) SelectProfiles();
    }

    /// <summary>Creates the shipping bridge over the installed profile directory.</summary>
    public static LiveProtocolPipeline CreateDefault(
        SqliteDatabase database, IClock clock, LiveEventBus liveEvents)
    {
        // The formal selector sees the shipped, local (calibrated) and shared directories; only an
        // entry whose binding is usable shadows another for the same build (ProfileCatalog). A maintainer's
        // rehearsal switch withholds one shipped build from it (CalibrationRehearsal).
        var selector = new ProfileSelector(ProfileCatalog.LoadMergedDefault());
        // The shipping pipeline, and only it, downloads shared calibrations and writes shared profiles.
        var services = CalibrationServices.Default
            .WithSharedCalibrationIn(SharedCalibrationStore.RootPath)
            .WithSharedProfilesIn(ProfileCatalog.SharedRootPath);
        return new LiveProtocolPipeline(
            database,
            clock,
            liveEvents,
            game => selector.Select(game.Region, game.GameBuild),
            game => new ProfileSelector(ProfileCatalog.LoadDefault(allowCandidate: true))
                .SelectCandidate(game.Region, game.GameBuild, enabled: true),
            services);
    }

    /// <summary>候选观察器只在捕获会话开始时建立，因此捕获进行中不能开启候选档案验证，须先停止捕获；关闭不受此限。</summary>
    public void ValidateCandidateModeChange(bool enabled)
    {
        lock (_gate)
            if (enabled && !_candidateEnabled && _active)
                throw new CollectorException(ErrorCodes.CaptureAlreadyRunning, CollectorTexts.CaptureSettingsStopBeforeValidation());
    }

    /// <summary>关闭前提交已缓冲的排队和副本窗口元数据，再丢弃观测器。不会为仍在运行的候选会话创建正式解析器。</summary>
    public void ApplyCandidateSettings(bool? enabled, Action? persist = null, IReadOnlyList<string>? researchPayloadOpcodes = null)
    {
        lock (_gate)
        {
            var effectiveEnabled = enabled ?? _candidateEnabled;
            ValidateCandidateModeChange(effectiveEnabled);
            // The ledger rejects writes after the persisted switch is off. Only window summaries
            // are buffered here; no new messages can enter while the pipeline gate is held.
            if (!effectiveEnabled)
                _candidateObserver?.FlushPendingSamples();
            persist?.Invoke();
            _candidateEnabled = effectiveEnabled;
            if (researchPayloadOpcodes is not null) _researchOpcodes = ParseResearchOpcodes(researchPayloadOpcodes);
            _candidateObserver?.SetResearchOpcodes(_researchOpcodes);
            if (!effectiveEnabled)
            {
                _candidateObserver = null;
                _candidateProfile = null;
            }
            if (!_active) SelectProfiles();
        }
    }

    private static ProtocolProfile? SingleCandidateOrNull(IReadOnlyList<ProtocolProfile> candidates) =>
        candidates.Count == 1 ? candidates[0] : null;

    private static IReadOnlySet<ushort> ParseResearchOpcodes(IReadOnlyList<string>? values) =>
        (values ?? Array.Empty<string>()).Where(value => ResearchPayloadPolicy.TryParse(value, out _))
            .Select(value => { ResearchPayloadPolicy.TryParse(value, out var opcode); return opcode; }).ToHashSet();

    private void SelectProfiles()
    {
        try
        {
            _candidateProfile = _candidateEnabled ? _selectCandidate?.Invoke(_game) : null;
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            _candidateProfile = null;
        }
        // Candidate validation observes alongside the formal profile, never instead of it:
        // a VERIFIED profile keeps writing formal records while the candidate ledger samples.
        _selection = SafeSelect(_game);
        ArmCalibration();
    }

    /// <inheritdoc />
    public CaptureProfileSnapshot Current
    {
        get
        {
            lock (_gate)
            {
                return ToCaptureStatus(_selection);
            }
        }
    }

    /// <inheritdoc />
    public CaptureProfileSnapshot Refresh(GameProcessDetection game)
    {
        ArgumentNullException.ThrowIfNull(game);
        lock (_gate)
        {
            if (!_active)
            {
                _game = game;
                SelectProfiles();
            }

            return ToCaptureStatus(_selection);
        }
    }

    /// <summary>Current state-machine state, for capture diagnostics.</summary>
    public RunState RunState
    {
        get
        {
            lock (_gate)
            {
                return _processor?.Machine.State ?? Domain.RunState.Idle;
            }
        }
    }

    /// <summary>
    /// True while a run is matched or in its duty, or a queue request is parked that the machine would still
    /// turn into a run when the duty loads; false with no state machine. The test profile swaps and rebinds
    /// already wait on (<see cref="RunUnderWay"/>), read under the gate for the capture controller, which must not
    /// replace a reading session while it holds (audit 2026-11-03, A1-1).
    /// </summary>
    public bool RunUnderWayNow
    {
        get
        {
            lock (_gate)
            {
                return _processor is { } recording && RunUnderWay(recording);
            }
        }
    }

    /// <summary>Reports whether the live state machine is still tracking this run.</summary>
    /// <param name="runId">Persisted record identity.</param>
    public bool IsTrackingRun(string runId)
    {
        lock (_gate)
        {
            var machine = _processor?.Machine;
            return machine is not null && !IsTerminal(machine.State) && machine.CurrentRunId == runId;
        }
    }

    /// <summary>Returns the current run without exposing mutable state-machine objects.</summary>
    public LiveRunSnapshot GetCurrentRun()
    {
        lock (_gate)
        {
            var machine = _processor?.Machine;

            // A finished run reads IDLE immediately instead of waiting for the next declared
            // opcode to normalise the terminal state (review finding L-9). The collapse goes
            // through the same publication path as every other state change: done silently on
            // a read, a client that polls once between the terminal state and the next
            // declared message never saw run_state_changed(IDLE) at all, because by the time
            // the message arrived the before-state was already IDLE (review finding R-9).
            // Idempotent: the second call finds IDLE and publishes nothing. On a pipe's read loop
            // this request waits only briefly for the database, which is harmless: a terminal state
            // holds no run, so the collapse reads no row.
            if (machine is not null && IsTerminal(machine.State))
            {
                try
                {
                    ApplyAndPublish(machine.NormalizeIfTerminal);
                }
                catch (InvalidOperationException)
                {
                    // A latched storage failure must not turn reading the current run into an
                    // error; the latch is reported through capture status instead.
                    machine.NormalizeIfTerminal();
                }
            }

            var state = machine?.State ?? Domain.RunState.Idle;
            var runId = machine?.CurrentRunId;
            // The run in flight is read on a reader of its own, not behind the writer's gate: waiting there under this
            // lock held the capture thread too, up to the read loop's second on every poll during a long database hold
            // (review 2026-12-16). Each write of the pipeline commits before its lock is let go, so the row read is the
            // one the machine left.
            var run = runId is null
                ? null
                : _database.ReadConsistent((view, transaction) => new RunRepository(view).GetInternal(runId, transaction));
            var elapsed = runId is null || _runTimer is null
                ? (long?)null
                : Math.Max(0, (long)_runTimerOffset.TotalMilliseconds + _runTimer.ElapsedMilliseconds);
            var phase = state == RunState.EnteredDuty ? _dutyStage?.Phase : null;
            return new LiveRunSnapshot(state, run, elapsed, phase);
        }
    }

    /// <inheritdoc />
    public long ParseOkCount => ParserStats().ParseOk;

    /// <inheritdoc />
    public long ParseFailCount => ParserStats().ParseFailed;

    /// <inheritdoc />
    public long DuplicateCount => ParserStats().Duplicates;

    /// <inheritdoc />
    public long IgnoredCount => ParserStats().Ignored;

    /// <inheritdoc />
    public DateTimeOffset? LastValidEventAtUtc => ParserStats().LastValidEventAtUtc;

    /// <inheritdoc />
    public string? LastValidEventKind => ParserStats().LastValidEventKind;

    /// <inheritdoc />
    public long DutyClearSignalCount
    {
        get
        {
            lock (_gate)
            {
                return _dutyClearCounts.Signals;
            }
        }
    }

    /// <inheritdoc />
    public long DutyClearCompletionCount
    {
        get
        {
            lock (_gate)
            {
                return _dutyClearCounts.Completions;
            }
        }
    }

    /// <inheritdoc />
    public IReadOnlyList<CaptureParserErrorView> RecentErrors
    {
        get
        {
            var recent = ParserStats().RecentErrors;
            var views = new List<CaptureParserErrorView>(recent.Count);
            foreach (var error in recent)
            {
                views.Add(new CaptureParserErrorView(
                    error.AtUtc, error.Kind, error.Opcode, DirectionToken(error.Direction), error.Message));
            }

            return views;
        }
    }

    /// <inheritdoc />
    public void OnCaptureStarted(string captureSessionId)
    {
        ArgumentException.ThrowIfNullOrEmpty(captureSessionId);

        // A capture start is live capture: reading the character key (and clearing rows of a key that is gone)
        // makes a long batch give way rather than holding this lock behind it, and is never refused part-way,
        // which would leave the whole session without identification (audit 2026-12-02, RV-C2).
        using var liveCapture = _database.AnnounceLiveCaptureWaits();
        lock (_gate)
        {
            if (_pendingStop is not null || _sessionStorageError is not null)
                throw new InvalidOperationException("the previous capture still has a pending stop");
            _active = true;
            _sessionId = captureSessionId;
            _sessionTimer = Stopwatch.StartNew();
            _runTimer = null;
            _lastMessageMono = null;
            _lastMessageReceivedAt = default;
            _profileConnections.Clear();
            _counting = new CountingSink();
            BeginCharacterIdentification();

            // The player's job survives a capture retry only when both sessions belong to
            // the same live process. A different client, a reused PID, or unreadable start
            // time must never seed its first run with another client's job.
            var sameClient = _sessionGame is { Running: true, ProcessId: > 0, StartedAtUtc: { } started } previous &&
                _game.Running && _game.ProcessId == previous.ProcessId && _game.StartedAtUtc == started;
            var carried = sameClient ? _processor?.Machine.Memory : null;
            _sessionGame = _game;
            _parser = null;
            _processor = null;
            _dutyStage = null;
            _dutyStageProfile = null;
            _dutyStageConnection = null;
            _boundSink = null;
            _dutyClear = null;
            _dutyStart = null;
            _dutyClearCounts = new DutyClearCounts();
            _boundProfileId = null;
            _sharedSwapOwed = null;
            _localRebindOwed = null;
            _sharedIdleAgain = false;
            ForgetPopWatch();
            ForgetCardWait();
            _sessionCarried = carried;
            _candidateObserver = _candidateEnabled && _candidateProfile is { } candidate
                ? new CandidateObserver(candidate, captureSessionId, observation => CandidateObserved?.Invoke(observation), _researchOpcodes)
                : null;

            _calibrationBoundAt = null;
            // Observation starts whenever calibration is armed, which now includes a session
            // running under a provisional profile: that profile records mentor roulettes today
            // and the search for the server's own match message goes on underneath it.
            if (_calibration.Armed)
            {
                _calibration.Begin(captureSessionId, preservePlayerJob: sameClient);
                _calibrationLastDerive = TimeSpan.Zero;
                _calibrationLastSave = TimeSpan.Zero;
                NotifyCalibrationChanged();
            }

            // Shared candidates stage this session whenever no parser is about to be bound.
            _shared.OnCaptureStarted(captureSessionId, staging: !_selection.IsUsable || _selection.Profile is null);
            if (!_selection.IsUsable || _selection.Profile is not { } profile)
            {
                return;
            }

            BindParser(profile, captureSessionId, carried);
        }
    }

    /// <summary>
    /// What the calibration observer last read from the job message the profile just declared,
    /// as the memory a fresh state machine is seeded with; null when the profile has no job
    /// message or the observer never read a value from it.
    /// </summary>
    /// <param name="profile">The profile about to be bound: a confirmed local one, or a shared one whose staging held no job.</param>
    private StateMachineMemory? JobRemembered(ProtocolProfile profile)
    {
        if (profile.Message("PLAYER_JOB") is not { } job || _calibration.Evidence() is not { } evidence ||
            !evidence.LatestJobValues.TryGetValue(job.Opcode, out var value) || value < 0 || value > int.MaxValue)
        {
            return null;
        }

        return new StateMachineMemory((int)value);
    }

    private void BindParser(ProtocolProfile profile, string captureSessionId, StateMachineMemory? carried)
    {
        _queueConnection = default;
        var machine = new MentorRunStateMachine(
            _selection.Binding,
            new StateMachineOptions
            {
                MatchWindow = profile.MatchWindow,
                // Only a profile that infers the match from the queue asks this question, and
                // it must be answerable before such a profile can call a zone change an entry.
                IsKnownDuty = territory =>
                    DutyCatalog.Default.FindByTerritory(territory, _selection.Region) is not null,
            });
        machine.Seed(carried);
        _processor = new SemanticEventProcessor(
            _database,
            machine,
            new SemanticEventProcessorOptions(
                captureSessionId,
                _selection.Region,
                profile.ProfileId,
                captureSessionId,
                _selection.GameBuild),
            _clock,
            identityAtMatch: IdentityAtMatch);
        // A local profile that reads every message of an opcode as a match is watched while it
        // records, so traffic that disproves it can take it out of use (WatchPops). A profile that
        // observes the clear (CN and GLOBAL) has it counted on the way, for the diagnostics (DutyClearTally), into the
        // session's counts.
        var sink = WatchPops(profile, _processor);
        _dutyClear = profile.ObservesDutyClear
            ? new DutyClearTally(sink, machine, NoteDutyClear, _dutyClearCounts)
            : null;
        var afterClear = (ISemanticEventSink?)_dutyClear ?? sink;
        // A profile that observes the duty-start content has the two signals reported on the way too.
        _dutyStart = profile.ObservesDutyStart
            ? new DutyStartTally(afterClear, machine, NoteDutyStart)
            : null;
        _boundSink = (ISemanticEventSink?)_dutyStart ?? afterClear;
        _parser = new ProfileMessageParser(profile, _boundSink);
        _dutyStageProfile = profile.Region == Region.Cn ? profile : null;
        _dutyStage = null;
        _dutyStageConnection = null;
        _boundProfileId = profile.ProfileId;
        // Kept only for a parser bound by a confirmation, and only until one is bound by any path.
        ForgetCardWait();
        _sharedBindOwed = null;
    }

    /// <inheritdoc />
    public void Accept(DecodedMessage message)
    {
        ArgumentNullException.ThrowIfNull(message);

        // Direct deliveries have no queue. Stamp them before waiting for the pipeline lock.
        var receivedAt = message.QueuedAt;
        if (receivedAt.Clock is null) receivedAt = (_clock, _clock.Elapsed);

        // Every database write this message causes - the login identification, a parser-error row, a
        // candidate row, a shared-calibration flag, not only the semantic write - waits for the database
        // as live capture, so a long batch, purge or import gives way to it (SqliteDatabase.YieldToLiveCapture).
        using var liveCapture = _database.AnnounceLiveCaptureWaits();
        try
        {
            lock (_gate)
            {
                if (!_active || !string.Equals(message.CaptureSessionId, _sessionId, StringComparison.Ordinal))
                {
                    return;
                }

                // Refuse the backlog before it can change calibration, identity or the capture
                // clock after a failed transaction, even if the bound parser has since changed.
                ThrowIfStorageFailed(_sessionStorageError);
                if (_pendingStop is not null) return;

                // Durations are measured against readings taken by the capture source's own
                // stopwatch, so the last one observed is what a lifecycle event must be stamped
                // with (see LifecycleMono).
                _lastMessageMono = message.Mono;
                _lastMessageReceivedAt = receivedAt;
                // Before the parser: the message that matches a run is already counted when the
                // run asks who is logged in.
                ObserveCharacter(message);
                _shared.ObservePublicEvidence(message);
                _candidateObserver?.Accept(message);
                _calibration.Accept(message);
                if (_parser is null || _processor is null)
                {
                    // Staged before verification runs, so the message that completes a pass is in the stage.
                    _shared.Stage(message);
                    _sharedBindOwed?.Stage.Accept(message);
                }

                MaybeRefreshCalibration(message.Mono);
                if (_parser is null || _processor is null)
                {
                    _counting.Accept(message);
                    KeepWhileCardWaits(message);
                    // Staged above, so a bind that goes ahead now hands this message over in its place.
                    SettleOwedSharedBind();
                    return;
                }

                // A calibration bind on this very message may have failed to replay its backlog.
                ThrowIfStorageFailed(_sessionStorageError);
                // A run this message matches belongs to the character that logged in on its connection.
                if (ParseAndPublish(_parser, message) is { } error)
                {
                    PersistParserError(error);
                }

                // Only once the parser is done with the message: withdrawing replaces the parser and
                // the state machine, which must not happen underneath the event being applied.
                if (_popWatch is { Contradicted: true })
                {
                    WithdrawContradictedLocalProfile();
                    // Finish retiring the file and flagging its runs before faulting the worker.
                    ThrowIfStorageFailed(_sessionStorageError);
                }

                if (_sharedIdleAgain)
                {
                    _sharedIdleAgain = false;
                    _shared.Evaluate();
                }

                SettleOwedSharedSwap();
                SettleOwedLocalRebind();
                // After everything that can create a run for this message, replays included.
                PublishOwedIdentityStats();
            }
        }
        finally
        {
            // The periodic evidence save is frozen under the lock (StageCalibrationEvidence)
            // and handed to a pool thread here. In a finally because a message that throws its
            // way out - a latched storage failure, a parser fault - must not leave a staged
            // snapshot behind and the in-flight flag set, which would stop every later save
            // for the rest of the session.
            _evidencePersistence.StartPending(ReconcileCalibrationEvidence);
        }
    }

    /// <inheritdoc />
    public void OnEventsDropped(string captureSessionId, long droppedCount)
    {
        lock (_gate)
        {
            if (!SessionMatches(captureSessionId) || droppedCount <= 0 || _pendingStop is not null)
            {
                return;
            }

            // Missing messages cannot contradict a calibration, even when the driver lost
            // nothing. Merge this before any staging or parser work can judge the evidence.
            _calibration.RecordSessionHealth(new CaptureSessionHealth(
                captureSessionId, CaptureSilentReason.None, null, 0, DecodedMessagesDropped: droppedCount));
            _shared.PublicEvidenceLoss(decoded: droppedCount);
            if (_sessionStorageError is not null) return;

            if (_processor is null)
            {
                // Nothing bound yet: the hole goes into every candidate's staging, in sequence, and
                // among the messages kept while the calibration card waits.
                _shared.EventsDropped(droppedCount, _clock.UtcNow, LifecycleMono());
                _sharedBindOwed?.Stage.EventsDropped(droppedCount, _clock.UtcNow, LifecycleMono());
                KeepLossWhileCardWaits(CardWaitKind.EventsDropped, droppedCount);
                return;
            }

            ForgetDutyClearExit();
            ApplyAndPublish(() => _processor.OnEventsDropped(
                droppedCount, _clock.UtcNow, LifecycleMono()));
        }
    }

    /// <inheritdoc />
    /// <remarks>
    /// The live producer of DISCONNECTED: no other path reaches that terminal state outside
    /// tests that call the processor directly (review finding H-6).
    /// </remarks>
    public void OnConnectionLost(string captureSessionId)
    {
        lock (_gate)
        {
            if (!SessionMatches(captureSessionId) || _pendingStop is not null || _sessionStorageError is not null)
            {
                return;
            }

            if (_processor is null)
            {
                _shared.ConnectionLost(_clock.UtcNow, LifecycleMono());
                _sharedBindOwed?.Stage.ConnectionLost(_clock.UtcNow, LifecycleMono());
                KeepLossWhileCardWaits(CardWaitKind.ConnectionLost);
                return;
            }

            ForgetDutyClearExit();
            ApplyAndPublish(() => _processor.OnConnectionLost(_clock.UtcNow, LifecycleMono()));
        }
    }

    /// <inheritdoc />
    /// <remarks>
    /// A direction given up delivers nothing more this session, so a match or a duty that
    /// connection was carrying can no longer be followed to its end: the same loss as a queue
    /// overflow, handed to the state machine the same way (docs/state-machine.md 3.3 rule 3, 3.7
    /// rule 3; audit 2026-10-03, ODp-2). The client keeps several connections open, though, and a
    /// direction that never delivered a message the bound profile parses - either direction of the
    /// chat server's connection, or the outbound direction of the zone connection when the profile
    /// reads only what the server sends - loses nothing a run is followed by (CS3a-X1, V2-1). With
    /// nothing bound yet no parser has said which direction carries the run, so the loss is kept with
    /// its connection and direction in its place: in every candidate's staging, and among the messages
    /// the calibration card waits with. Either is judged by direction when it reaches the state machine,
    /// against what was handed over before it (V2-2, S33-5).
    /// </remarks>
    public void OnDirectionDamaged(string captureSessionId, string connectionKey, MessageDirection direction)
    {
        ArgumentNullException.ThrowIfNull(connectionKey);
        lock (_gate)
        {
            if (!SessionMatches(captureSessionId) || _pendingStop is not null)
            {
                return;
            }

            _shared.PublicEvidenceLoss(damaged: 1);
            if (_sessionStorageError is not null) return;

            if (_processor is null)
            {
                _shared.DirectionDamaged(connectionKey, direction, _clock.UtcNow, LifecycleMono());
                _sharedBindOwed?.Stage.DirectionDamaged(connectionKey, direction, _clock.UtcNow, LifecycleMono());
                KeepLossWhileCardWaits(CardWaitKind.DirectionDamaged, connectionKey: connectionKey, direction: direction);
                return;
            }

            if (!CarriesProfileMessages(connectionKey, direction))
            {
                return;
            }

            ForgetDutyClearExit();
            ApplyAndPublish(() => _processor.OnEventsDropped(1, _clock.UtcNow, LifecycleMono()));
        }
    }

    /// <summary>
    /// Remembers a direction that delivered a message turned into an event: by the bound parser, or by
    /// the staging a shared bind drains (<see cref="DrainStaged"/>).
    /// </summary>
    /// <param name="connectionKey">Opaque key of the connection the message arrived on.</param>
    /// <param name="direction">The direction it travelled in.</param>
    private void NoteProfileConnection(string connectionKey, MessageDirection direction)
    {
        if (_profileConnections.Count < MaxProfileConnections)
        {
            _profileConnections.Add((connectionKey, direction));
        }
    }

    /// <summary>
    /// True when giving up <paramref name="direction"/> of <paramref name="connectionKey"/> may have
    /// cost the run something: that direction delivered a message the bound parser, or the staging a
    /// shared bind drained, turned into an event. Also true while no direction has done so yet this
    /// session - nothing has said yet which direction carries a run - and once too many directions were
    /// remembered to tell.
    /// </summary>
    /// <param name="connectionKey">Opaque key of the connection that lost a direction.</param>
    /// <param name="direction">The direction it lost.</param>
    private bool CarriesProfileMessages(string connectionKey, MessageDirection direction) =>
        _profileConnections.Count == 0 ||
        _profileConnections.Count >= MaxProfileConnections ||
        _profileConnections.Contains((connectionKey, direction));

    /// <inheritdoc />
    public void OnCaptureStopped(string captureSessionId, CaptureEndReason reason)
    {
        _evidencePersistence.WaitForPendingWrite();
        // Ending the run in flight and flushing the session's rows is live capture too (see OnCaptureStarted).
        using var liveCapture = _database.AnnounceLiveCaptureWaits();
        lock (_gate)
        {
            if (!SessionMatches(captureSessionId)) return;

            // The queue can still deliver a failing entry after the controller started a normal
            // stop. FinishRecording preserves an earlier stop's reason and timestamp on retry.
            if (_pendingStop is null && _sessionStorageError is not null) reason = CaptureEndReason.Error;
            if (_processor is { } processor)
                FinishRecording(processor, reason);

            // A withdrawal can predate the actual capture failure. Never use the withdrawal's
            // normal end reason to certify a faulted capture's evidence.
            _shared.CompletePublicEvidence(captureSessionId, reason);
            _active = false;
            _sessionId = null;
            _pendingStop = null;
            _sessionStorageError = null;
            _queueConnection = default;
            ForgetLogins();
            _sharedSwapOwed = null;
            _sharedBindOwed = null;
            _localRebindOwed = null;
            ForgetCardWait();
            _candidateObserver?.Flush();
            _candidateObserver = null;
            _calibration.Stop();
            SaveCalibrationEvidence();
            // Staging belongs to the session that just ended; the flushed bursts may complete a verdict.
            _shared.OnCaptureStopped();
            _shared.Evaluate();
            _sessionTimer?.Stop();
        }
    }

    /// <summary>
    /// A withdrawal ends the run the same way as a normal capture stop. If either fails, the
    /// controller retries the original observation, even when the retry itself is a fault stop.
    /// </summary>
    private void FinishRecording(SemanticEventProcessor processor, CaptureEndReason reason)
    {
        _pendingStop ??= (reason, _clock.UtcNow, LifecycleMono());
        var stop = _pendingStop.Value;
        _runTimer?.Stop();
        ApplyAndPublish(() => processor.OnCaptureStopped(
            stop.Reason == CaptureEndReason.ProcessExit, stop.AtUtc, stop.Mono,
            faulted: stop.Reason == CaptureEndReason.Error));
    }

    /// <summary>
    /// Monotonic reading to stamp a lifecycle event with.
    ///
    /// A run's duration is the distance between two monotonic readings, and the entry reading
    /// came off the capture source's stopwatch, which starts when the source is created, not
    /// when this pipeline's session timer starts. Stamping a lifecycle event with the session
    /// timer would subtract two different clocks and make an interrupted duty come out short or
    /// clamped to zero. The last reading observed on the message clock is used instead; the
    /// session timer is only a fallback for a session that never saw a message, where no run
    /// can be in flight to have a duration at all.
    /// </summary>
    private TimeSpan LifecycleMono() => _lastMessageMono ?? _sessionTimer?.Elapsed ?? TimeSpan.Zero;

    /// <summary>
    /// Only the live display and announcements advance through queueing and silence. Earlier
    /// intervals come from the messages, so delivery delays are never counted twice.
    /// Persisted lifecycle events stay on the unmodified capture clock.
    /// </summary>
    private TimeSpan PresentationAge(TimeSpan observed)
    {
        var (clock, at) = _lastMessageReceivedAt;
        var sinceArrival = clock is null ? TimeSpan.Zero : clock.Elapsed - at;
        return (LifecycleMono() - observed) + (sinceArrival > TimeSpan.Zero ? sinceArrival : TimeSpan.Zero);
    }

    /// <summary>
    /// How old a replayed match may be and still be announced as the popup on the player's screen. Staged
    /// events are handed over in one go when a shared calibration binds, so a popup from before the loading
    /// screen would otherwise be spoken at entry time, seconds late and back to back with the entry.
    /// </summary>
    public static readonly TimeSpan FreshMatchAge = TimeSpan.FromSeconds(5);

    /// <summary>Only verified semantic events can change a run. Unrelated packets still update parser diagnostics.</summary>
    private ParserError? ParseAndPublish(ProfileMessageParser parser, DecodedMessage message, bool replayed = false)
    {
        var semanticEvent = parser.ParseEvent(message, out var error);
        if (semanticEvent is not null)
        {
            error = PublishVerified(parser, message, semanticEvent, replayed);
        }
        ObserveDutyStage(message, partialCombatHistory: replayed);
        // A verified event marks its direction even if the sink refused it. Ignore and parse failures do not.
        if (semanticEvent is not null) NoteProfileConnection(message.ConnectionKey, message.Direction);
        return error;
    }

    private ParserError? PublishVerified(ProfileMessageParser parser, DecodedMessage message,
        SemanticEvent semanticEvent, bool replayed)
    {
        ParserError? error = null;
        var pending = _dutyStage as DutyStageCalibration;
        var stageProfile = _dutyStageProfile;
        MatchingFrom(message.ConnectionKey, message.TcpStream, () =>
            ApplyAndPublish(() => error = parser.DeliverVerified(semanticEvent, message),
                stagedMono: replayed ? message.Mono : null));
        if (!replayed && semanticEvent is DutyResult { Victory: true } &&
            _processor?.Machine.State == RunState.Completed && pending is not null &&
            stageProfile is not null && pending.Complete(message) is { } carriers)
        {
            _stageCalibration.Save(stageProfile.GameBuild, pending.Recipe, carriers);
        }
        return error;
    }

    /// <summary>Updates the optional in-memory overlay projection for one active supported run.</summary>
    private void ObserveDutyStage(DecodedMessage message, bool partialCombatHistory)
    {
        if (_dutyStage is not { } stage)
            return;

        if (partialCombatHistory ? stage.ObserveReplayed(message) : stage.Observe(message))
            _liveEvents.Publish(LiveEventKind.RunPhaseChanged, static _ => { });
    }

    /// <summary>Selects the tracker from the verified entry, off the packet hot path.</summary>
    private IDutyStage? CreateDutyStage(MentorRun? run)
    {
        if (_dutyStageProfile is not { } profile || _dutyStageConnection is not { Length: > 0 } connection ||
            run is not { Region: Region.Cn } || run.GameBuild != profile.GameBuild ||
            DutyStageRecipe.For(run) is not { } recipe)
            return null;

        var build = profile.GameBuild;
        if (build == CnDutyCombatPackets.ClientBuild)
            return recipe.AllowsOriginalCarriers(profile)
                ? new ContinuousDutyStage(recipe.CreateTracker(connection), connection) : null;

        // Fixed-width client builds sort in release order. Earlier untested clients have no stage rules.
        if (build.Length != CnDutyCombatPackets.ClientBuild.Length ||
            string.CompareOrdinal(build, CnDutyCombatPackets.ClientBuild) < 0)
            return null;

        if (_stageCalibration.Load(build, recipe) is { } carriers && !carriers.Values.Any(opcode => profile.IsObfuscated(opcode)))
            return new ContinuousDutyStage(new CalibratedDutyStage(recipe, connection, carriers), connection);

        return new DutyStageCalibration(recipe, connection, profile);
    }

    /// <summary>Applies one step to the state machine and publishes what it changed.</summary>
    /// <param name="action">The step to apply.</param>
    /// <param name="stagedMono">
    /// Original observation time for a staged event, null for live traffic. A replayed match that has
    /// aged past <see cref="FreshMatchAge"/> at publication omits its source to suppress the announcement.
    /// </param>
    private void ApplyAndPublish(Action action, TimeSpan? stagedMono = null)
    {
        // The reads after the step publish what it did. They wait for the database as live capture, whoever
        // applies the step - the capture thread, or a request handler replaying what a confirmation or a shared
        // code waited through, or ending the run of a withdrawn profile - so a long batch gives way to them
        // while the pipeline's lock is held, and a short wait (SqliteDatabase.BoundGateWaits) never refuses
        // them once the machine has moved (re-review 2026-12-02, RV-C1).
        using var liveCapture = _database.AnnounceLiveCaptureWaits();
        var processor = _processor!;
        var machine = processor.Machine;
        var beforeState = machine.State;
        var beforeId = machine.CurrentRunId;
        var beforeRun = beforeId is null ? null : _runs.Get(beforeId);
        var beforeOffers = machine.MatchOffers;
        var beforeRequest = machine.StandingRequest;

        action();
        // A successful final write may settle a run even after a previous observation was lost.
        ThrowIfStorageFailed(processor.LastStorageError);

        // Follow only committed changes to the request. Duplicates, rollbacks and a lapsed
        // announcement restoring its request must not overwrite the original TCP lifetime.
        if (!ReferenceEquals(beforeRequest, machine.StandingRequest))
            _queueConnection = machine.StandingRequest is null ? default : _matchingConnection;

        var stateChanged = PublishTransition(machine, beforeState, beforeId, beforeOffers, stagedMono);
        var changed = beforeId is not null && PublishRunBefore(
            machine, beforeId, beforeRun, stateChanged, processor.LastFinishedRunId == beforeId);
        changed |= PublishRunCreated(machine.CurrentRunId, beforeId);
        if (changed)
        {
            _liveEvents.PublishStatsInvalidated("自动记录已更新，统计需要重新查询。");
        }
    }

    /// <summary>
    /// The first part of <see cref="ApplyAndPublish"/>: moves the duty stage and the run timer with the machine, and
    /// publishes its new state when the step changed it, offered the match again or opened another run.
    /// </summary>
    /// <returns>True when the state or the run in flight changed.</returns>
    private bool PublishTransition(
        MentorRunStateMachine machine, RunState beforeState, string? beforeId, int beforeOffers, TimeSpan? stagedMono)
    {
        var afterState = machine.State;
        var afterId = machine.CurrentRunId;
        var stateChanged = beforeState != afterState || beforeId != afterId;
        if (stateChanged)
        {
            _dutyStage = null;
            _dutyStageConnection = afterState == RunState.EnteredDuty ? _matchingConnection.Key : null;
        }
        UpdateRunTimer(machine);

        // A match offered again - somebody withdrew and the finder re-formed the party - is the
        // same run in the same state, so nothing would be published and the desktop would have
        // nothing to speak for. The offer count is what changed.
        var offeredAgain = afterState == RunState.MentorMatched && afterId == beforeId &&
            machine.MatchOffers > beforeOffers;
        // A pop long after the last one closes the lapsed run and opens another in one step:
        // MENTOR_MATCHED before and after, but a different run, and just as much a new popup.
        var anotherRun = afterState == RunState.MentorMatched && afterId is not null && afterId != beforeId;
        if (beforeState != afterState || offeredAgain || anotherRun)
        {
            // The run travels with the state. Read after the action, so the entry event
            // carries the row as it now stands rather than the snapshot taken at the pop --
            // which on the CN client has no duty name in it at all (review finding H-3).
            // Use the bound machine, not the latest catalogue or calibration state: a newly
            // confirmed profile can be selected before the current parser is replaced.
            // The match source the desktop is told about is about this transition, not about the
            // profile: a queue-inferred profile that also recognised the server's announcement
            // observed THIS match, and the desktop speaks only for an observed one. Every other
            // state it publishes stays inferred, because every other state still is.
            var observed = afterState == RunState.MentorMatched && machine.MatchObserved;
            var currentRun = afterId is null ? null : _runs.Get(afterId);
            if (stateChanged && afterState == RunState.EnteredDuty)
                _dutyStage = CreateDutyStage(currentRun);

            // Committing the match and reading back its row can take it past the announcement window.
            var staleMatch = afterState == RunState.MentorMatched && stagedMono is { } mono &&
                PresentationAge(mono) > FreshMatchAge;
            _liveEvents.PublishState(afterState, currentRun,
                staleMatch ? null : machine.MatchFromQueue && !observed,
                afterState == RunState.MentorMatched ? machine.MatchOffers : null);
        }

        return stateChanged;
    }

    /// <summary>
    /// The second part of <see cref="ApplyAndPublish"/>: publishes what the step did to the run that was in flight
    /// before it - its row updated, or the run finished.
    /// </summary>
    /// <returns>True when its row changed.</returns>
    private bool PublishRunBefore(MentorRunStateMachine machine, string beforeId, MentorRun? beforeRun,
        bool stateChanged, bool finished)
    {
        var changed = false;
        var updated = _runs.Get(beforeId);

        // Automatic writes retain their audit revision, and separate observations may
        // have the same millisecond timestamp. Compare the immutable row values so
        // entry, job and territory changes still invalidate the client's cached views.
        if (updated is not null && updated != beforeRun)
        {
            if (!stateChanged && machine.State == RunState.EnteredDuty &&
                (updated.TerritoryId != beforeRun?.TerritoryId || updated.ContentId != beforeRun?.ContentId))
            {
                _dutyStage = CreateDutyStage(updated);
            }

            _liveEvents.PublishRun(LiveEventKind.RunUpdated, updated);
            changed = true;
        }

        // A manual end time can predate the actual finish, and RestartOn can already have
        // opened a new run. The committed command identifies the finish, the row its result.
        if (updated is not null && finished)
        {
            _liveEvents.PublishRunFinished(updated, RunStateProjection.TerminalFromResult(updated.Result));
            if (_shared.OnRunFinished(updated))
            {
                FinishSharedRetention(updated.ProtocolProfileId!, machine.MatchFromQueue);
            }

            // The machine is between runs again, so a withdrawal or a swap held back while the run was
            // under way may go ahead. Not here: this is inside the parser's own message, and both
            // replace the parser. Asked for instead, and answered once the message is finished with.
            // Calibration may already have ended here, which stops the two-second refresh from ever
            // asking again, so the question has to be raised from this side.
            _sharedIdleAgain = true;
        }

        return changed;
    }

    /// <summary>The third part of <see cref="ApplyAndPublish"/>: publishes a run the step opened.</summary>
    /// <returns>True when one was opened and could be read.</returns>
    private bool PublishRunCreated(string? afterId, string? beforeId)
    {
        if (afterId is null || string.Equals(afterId, beforeId, StringComparison.Ordinal) ||
            _runs.Get(afterId) is not { } created)
        {
            return false;
        }

        _liveEvents.PublishRun(LiveEventKind.RunCreated, created);
        return true;
    }

    /// <summary>True for the states a run rests in once it is over.</summary>
    /// <param name="state">State to classify.</param>
    private static bool IsTerminal(RunState state) =>
        state is not (Domain.RunState.Idle or Domain.RunState.MentorMatched or Domain.RunState.EnteredDuty);

    private void ThrowIfStorageFailed(string? error)
    {
        if (!string.IsNullOrWhiteSpace(error))
        {
            _sessionStorageError ??= error;
            throw new InvalidOperationException("live protocol storage failed: " + error);
        }
    }

    /// <summary>
    /// Times the run in flight from its duty entry, which is what the desktop shows as its time in the
    /// duty and holds against the duty's average (audit 2026-10-20, D1-3). An entry replayed after the
    /// fact - what the card wait kept, or what a shared bind staged - starts the timer where the entry
    /// was on the message clock, not where the replay is.
    /// </summary>
    /// <param name="machine">The machine a step was just applied to.</param>
    private void UpdateRunTimer(MentorRunStateMachine machine)
    {
        var runId = machine.CurrentRunId;
        if (runId is null || machine.State != Domain.RunState.EnteredDuty || machine.EnteredMono is not { } entered)
        {
            _runTimer?.Stop();
            _runTimer = null;
            _runTimerRunId = null;
            return;
        }

        if (_runTimer is null || !string.Equals(_runTimerRunId, runId, StringComparison.Ordinal))
        {
            var behind = PresentationAge(entered);
            _runTimerOffset = behind > TimeSpan.Zero ? behind : TimeSpan.Zero;
            _runTimerRunId = runId;
            _runTimer = Stopwatch.StartNew();
        }
    }

    private void PersistParserError(ParserError error)
    {
        try
        {
            _database.RunInTransaction(transaction =>
                _parserErrors.Record(error.Kind, error.Message, _sessionId, transaction));
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            // Parser diagnostics must never take down the parser loop. The primary capture
            // counters still expose the refusal even when the optional diagnostic row fails.
            _ = ex;
        }
    }

    /// <summary>Wire token of a packet direction, as the diagnostics page spells it.</summary>
    /// <param name="direction">Direction to render.</param>
    private static string DirectionToken(PacketDirection direction) => direction switch
    {
        PacketDirection.ServerToClient => "S2C",
        PacketDirection.ClientToServer => "C2S",
        _ => "NONE",
    };

    private ParserStatsSnapshot ParserStats()
    {
        lock (_gate)
        {
            return _parser?.GetParserStats()
                ?? new ParserStatsSnapshot(0, 0, 0, 0, null, Array.Empty<ParserError>());
        }
    }

    private bool SessionMatches(string captureSessionId) =>
        string.Equals(captureSessionId, _sessionId, StringComparison.Ordinal);

    private ProfileSelection SafeSelect(GameProcessDetection game) => SafeSelect(_select, game);

    /// <summary>Asks <paramref name="select"/>; a selector that throws selects nothing.</summary>
    /// <param name="select">Selector to ask, not necessarily the one in force.</param>
    /// <param name="game">Client to select for.</param>
    private static ProfileSelection SafeSelect(
        Func<GameProcessDetection, ProfileSelection> select, GameProcessDetection game)
    {
        try
        {
            return select(game);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            return new ProfileSelection(
                ProfileCompatibilityStatus.Unsupported,
                ProfileBinding.FailClosed,
                null,
                game.Region,
                game.GameBuild,
                "profile selection failed: " + ex.GetType().Name,
                ReasonCode: ProfileSelectionReason.Failed);
        }
    }

    /// <summary>
    /// What a confirmation that could not be written is refused with: a catalogue sentence per kind of
    /// failure. The system's explanation - for a file another program holds, the profile's path under the
    /// player's Windows user name - goes to <see cref="CalibrationFault"/> for the local log only (audit
    /// 2026-11-03, C-7). The draft stays ready to be confirmed again.
    /// </summary>
    /// <param name="ex">What preparing or publishing the profile threw.</param>
    private CollectorException CalibrationWriteRefused(Exception ex)
    {
        RaiseCalibrationFault("calibration_write_failed", null, ex);
        const int sharingViolation = 32;
        const int lockViolation = 33;
        var text = ex switch
        {
            InvalidOperationException => CollectorTexts.CalibrationWriteFailedRefused(),
            UnauthorizedAccessException => CollectorTexts.CalibrationWriteFailedBusy(),
            IOException io when (io.HResult & 0xFFFF) is sharingViolation or lockViolation =>
                CollectorTexts.CalibrationWriteFailedBusy(),
            _ => CollectorTexts.CalibrationWriteFailedDisk(),
        };
        return new CollectorException(ErrorCodes.ExportFailed, text, inner: ex);
    }

    /// <summary>Tells the log about a calibration fault; a listener that throws costs nothing here.</summary>
    /// <param name="eventName">What went wrong, as a log event name.</param>
    /// <param name="reason">The selector's English reason, when there is one.</param>
    /// <param name="error">The exception, when there is one.</param>
    private void RaiseCalibrationFault(string eventName, string? reason, Exception? error)
    {
        try
        {
            CalibrationFault?.Invoke(eventName, reason, error);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
        }
    }

    /// <summary>
    /// The player's sentence for why nothing records under <paramref name="selection"/>: one catalogue text
    /// per reason, never the selector's English, which is for logs and diagnostics (audit 2026-11-03, D2-1).
    /// </summary>
    /// <param name="selection">A selection that does not record.</param>
    private static UserText ProfileUnavailableText(ProfileSelection selection) => selection.ReasonCode switch
    {
        ProfileSelectionReason.BuildUnknown => CollectorTexts.ProfileUnavailableBuildUnknown(),
        ProfileSelectionReason.RegionUnknown => CollectorTexts.ProfileUnavailableRegionUnknown(),
        ProfileSelectionReason.Ambiguous => CollectorTexts.ProfileUnavailableAmbiguous(),
        ProfileSelectionReason.NoMatch => CollectorTexts.ProfileUnavailableNoMatch(),
        ProfileSelectionReason.RegionUnsupported => CollectorTexts.ProfileUnavailableRegionUnsupported(),
        ProfileSelectionReason.Selected or ProfileSelectionReason.NotUsable => CollectorTexts.ProfileUnavailableNotUsable(),
        _ => CollectorTexts.ProfileUnavailableFailed(),
    };

    private CaptureProfileSnapshot ToCaptureStatus(ProfileSelection selection)
    {
        var status = selection.Status switch
        {
            ProfileCompatibilityStatus.Verified when selection.IsUsable => ProfileStatus.Verified,
            ProfileCompatibilityStatus.Candidate => ProfileStatus.Unverified,
            _ when string.IsNullOrWhiteSpace(selection.GameBuild) && selection.Profile is null => ProfileStatus.None,
            _ => ProfileStatus.UnsupportedBuild,
        };

        var profile = selection.Profile;
        return new CaptureProfileSnapshot(
            status,
            profile?.ProfileId,
            selection.Region,
            selection.GameBuild,
            null,
            status == ProfileStatus.Verified ? profile?.ProvenanceSummary : null,
            status == ProfileStatus.Verified
                ? null
                : ProfileUnavailableText(selection),
            selection.Origin,
            _calibration.Armed);
    }

    // ------------------------------------------------------------------ calibration

    /// <summary>Calibration status for the capture page and the diagnostics report.</summary>
    public CalibrationStatusSnapshot CalibrationStatus()
    {
        lock (_gate)
        {
            return _calibration.Snapshot() with
            {
                Shared = _shared.Snapshot(),
                RetiredLocalProfileAvailable = RetiredLocalProfileAvailable(),
            };
        }
    }

    /// <summary>True when the running build has no profile but a template to calibrate from.</summary>
    public bool CalibrationArmed
    {
        get
        {
            lock (_gate)
            {
                return _calibration.Armed;
            }
        }
    }

    /// <summary>Turns automatic calibration on or off; off forgets any evidence at once.</summary>
    /// <param name="enabled">Setting value.</param>
    public void ApplyCalibrationSetting(bool enabled)
    {
        lock (_gate)
        {
            if (_autoCalibrationEnabled == enabled)
            {
                return;
            }

            _autoCalibrationEnabled = enabled;
            if (!enabled)
            {
                _calibration.Disarm();
                _shared.Sync();
                NotifyCalibrationChanged();
            }
            else if (!_active)
            {
                SelectProfiles();
            }
        }
    }

    /// <summary>
    /// The user confirmed the calibration timeline. Writes the local profile, re-selects from
    /// disk, and binds a parser inside the running session when it has been a pure counting
    /// sink and its session row can be updated, replaying first what the session saw of the
    /// profile's messages while the card waited. A session already recording with an earlier
    /// version of the same profile is rebuilt over the new one between runs (see
    /// <see cref="RebindConfirmed"/>). Any "wrong" verdict voids the draft instead.
    /// </summary>
    /// <param name="verdicts">CORRECT, WRONG or RELABEL per event id.</param>
    public CalibrationConfirmation ConfirmCalibration(IReadOnlyDictionary<string, CalibrationVerdict> verdicts)
    {
        ArgumentNullException.ThrowIfNull(verdicts);
        // The session row and the replay below write while the pipeline's lock is held: they wait as live capture,
        // so a long batch gives way instead of holding the capture thread behind the confirmation (RV-C1).
        using var liveCapture = _database.AnnounceLiveCaptureWaits();
        CalibrationDraft draft;
        CalibrationTemplate template;
        string build;
        int generation;
        lock (_gate)
        {
            var judged = _calibration.Judge(verdicts, out var renamings);
            // A name the player corrected is kept whatever becomes of the draft: they told the
            // software something true about their own client, and it is true again tomorrow.
            RecordRenamings(renamings);
            if (judged is null)
            {
                NotifyCalibrationChanged();
                throw new CollectorException(
                    ErrorCodes.CalibrationRejected,
                    CollectorTexts.CalibrationRejected());
            }

            draft = judged;
            template = _calibration.Template!;
            build = _game.GameBuild ?? throw new CollectorException(
                ErrorCodes.CalibrationNotReady, CollectorTexts.CalibrationBuildUnknown());
            generation = _calibration.Generation;
        }

        // Build, validate and write only an unpublished temporary file outside the lock.
        // A discard can complete while this runs; it wins before the atomic publication below.
        PreparedLocalProfile prepared;
        try
        {
            prepared = _calibrationServices.PrepareWrite(draft, template, build, _clock.UtcNow);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidOperationException)
        {
            throw CalibrationWriteRefused(ex);
        }

        using var pending = prepared;
        lock (_gate)
        {
            if (_calibration.Generation != generation || _calibration.State != CalibrationState.Ready)
            {
                throw new CollectorException(
                    ErrorCodes.CalibrationNotReady,
                    CollectorTexts.CalibrationStateChanged(),
                    new Dictionary<string, object?> { ["profile_id"] = prepared.Result.ProfileId });
            }

            LocalProfileWriteResult written;
            try
            {
                // Only the rename publishes the file. A refusal above disposes the temporary
                // file without overwriting, deleting or resurrecting any earlier local profile.
                written = prepared.Commit();
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidOperationException)
            {
                throw CalibrationWriteRefused(ex);
            }

            _withdrawnLocalProfiles.Remove(written.ProfileId);
            var select = WithoutWithdrawn(_calibrationServices.ReloadSelect());
            _select = select;
            var selection = SafeSelect(_game);
            if (!selection.IsUsable || selection.Profile is not { } profile ||
                profile.Status != ProfileCompatibilityStatus.Verified ||
                !string.Equals(profile.ProfileId, written.ProfileId, StringComparison.Ordinal))
            {
                RaiseCalibrationFault("calibration_written_not_selected", selection.Reason, null);
                throw new CollectorException(
                    ErrorCodes.Internal,
                    CollectorTexts.CalibrationWrittenNotSelected(),
                    new Dictionary<string, object?> { ["profile_id"] = written.ProfileId, ["reason"] = selection.Reason });
            }

            var replaced = _selection;
            _selection = selection;
            var bound = false;
            if (_active && _parser is null && _processor is null && _sessionId is { } sessionId)
            {
                var updated = new CaptureSessionRepository(_database)
                    .UpdateProfile(sessionId, profile.ProfileId, ProfileStatus.Verified);
                if (updated)
                {
                    // The job was announced at login and on every zone change while the
                    // observer watched, so the machine need not wait for the next one; a pop
                    // straight after binding would otherwise make a job-less record.
                    var waited = TakeCardWait();
                    BindParser(profile, sessionId, JobRemembered(profile));
                    _calibrationBoundAt = _clock.UtcNow;
                    bound = true;
                    // A player who confirmed while queued, or while the duty loaded, is already in
                    // the run this machine is about to record (audit 2026-10-03, ODp-1).
                    ReplayWhileCardWaited(waited);
                }
            }
            else if (_active && _processor is { } recording && _sessionId is not null &&
                     (string.Equals(_boundProfileId, profile.ProfileId, StringComparison.Ordinal) ||
                      (replaced is { Origin: ProfileOrigin.Shared, Profile: { } shared } &&
                       string.Equals(_boundProfileId, shared.ProfileId, StringComparison.Ordinal))))
            {
                // The confirmation rewrote the profile this session is already recording with (it
                // gained a message it lacked), or wrote the local profile that takes over from the
                // shared one in force (audit 2026-10-03, OCal-3): rebuilt now between runs, owed
                // while a run is in flight or a queue request is parked (audit 2026-10-03, ODp-1).
                bound = RebindConfirmed(recording, profile);
            }

            var provisional = draft.MatchSource == CalibrationMatchSource.QueueRequest;
            if (provisional)
            {
                // Still looking for the server's own announcement, so the evidence still matters.
                SaveCalibrationEvidence();
            }
            else
            {
                ForgetCalibrationEvidence();
            }

            _calibration.MarkDone(written.ProfileId, bound ? _calibrationBoundAt : null, provisional);
            // The role is read off the profile in force, and that profile has just changed: one
            // that gained the job must stop being offered the job.
            var (_, upgrading, retaining, completing) = CalibrationRoles();
            UseCalibrationRole(upgrading, retaining, completing);
            if (completing && _active && _sessionId is { } observed && _calibration.Armed && !_calibration.Active)
            {
                // A profile written without the job goes on looking for it at once, in this very
                // session, rather than after the next start of the Collector (audit 2026-11-03, C-3).
                _calibration.Begin(observed);
                _calibrationLastDerive = TimeSpan.Zero;
                _calibrationLastSave = TimeSpan.Zero;
            }

            _shared.Sync();
            NotifyCalibrationChanged();
            return new CalibrationConfirmation(written.ProfileId, written.Path, bound);
        }
    }

    /// <summary>
    /// Arms or disarms calibration for the selection in force, then brings shared calibration in line with that
    /// same selection. The only way calibration is armed: no path can arm beside a shared profile the shared
    /// session has not adopted and registered for verification (B2a review finding 2).
    /// </summary>
    private void ArmCalibration()
    {
        ArmCalibrationForSelection();
        _shared.Sync();
    }

    private void ArmCalibrationForSelection()
    {
        if (!_autoCalibrationEnabled)
        {
            _calibration.Disarm();
            return;
        }

        // The client version is unknown. With no client running and none remembered as installed,
        // keep whatever was armed, so a client that comes back on the same build does not lose its
        // template. A client that IS running with an unreadable version file may be another
        // region's: its traffic must never feed, or be saved into, the evidence armed for the
        // first one, and without a build nothing it shows could be confirmed anyway (audit
        // 2026-11-03, C-1). The evidence was saved when the earlier session stopped, and comes
        // back when its client does.
        if (string.IsNullOrWhiteSpace(_game.GameBuild))
        {
            if (_game.Running && _calibration.Template is not null)
            {
                _calibration.Disarm();
            }

            return;
        }

        var (eligible, upgrading, retaining, completing) = CalibrationRoles();
        if (!eligible)
        {
            _calibration.Disarm();
            return;
        }

        if (_calibration.Armed && _calibration.Region == _game.Region &&
            string.Equals(_calibration.GameBuild, _game.GameBuild, StringComparison.Ordinal))
        {
            UseCalibrationRole(upgrading, retaining, completing);
            return;
        }

        var template = SelectTemplateSafely();
        if (template is null)
        {
            _calibration.Disarm();
            return;
        }

        _calibration.Arm(template, _game.Region, _game.GameBuild);
        UseCalibrationRole(upgrading, retaining, completing);
        CarryCalibrationMemory(template);
    }

    /// <summary>The shipped template for the running region, or null when there is none or it cannot be read.</summary>
    private CalibrationTemplate? SelectTemplateSafely()
    {
        try
        {
            return _calibrationServices.SelectTemplate(_game.Region);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            return null;
        }
    }

    /// <summary>Whether calibration runs beside the selection in force, and in which role. Changes nothing.</summary>
    private (bool Eligible, bool Upgrading, bool Retaining, bool Completing) CalibrationRoles()
    {
        var calibratable = _game.Region is Region.Cn or Region.Global or Region.Tc;
        // A provisional profile is in force and working, and is still the wrong answer: it
        // infers the match instead of reading it. Calibration stays armed underneath it so the
        // announcement can still be found and the profile replaced. Read off the profile itself
        // - one this machine calibrated or verified - not off an in-memory flag, which a restart
        // loses (review finding 6).
        var upgrading = calibratable && _selection.IsUsable && _selection.Profile is { MatchFromQueue: true } &&
            _selection.Origin is ProfileOrigin.Local or ProfileOrigin.Shared;
        // A shared profile is watched until it records one complete entry and exit, so a contradiction
        // can still withdraw it.
        var retaining = calibratable && _shared.Retains(_selection);
        // A local profile this machine wrote that no longer binds - since 0.7.3 one that infers
        // the match and cannot recognise a duty is refused - still matched the build, so the
        // selector's reason is not "no profile matches". Calibration must not stay idle beside
        // it, or the software does nothing at all: no recording and no calibration either.
        var localProfileRefused = calibratable && !_selection.IsUsable &&
            _selection.Profile is { Status: ProfileCompatibilityStatus.Verified } refused &&
            refused.MatchFromQueue && !refused.KnowsDutyTerritory;
        var unknownBuild = calibratable && !_selection.IsUsable &&
            _selection.Status == ProfileCompatibilityStatus.Unsupported &&
            string.Equals(_selection.Reason, ProfileSelector.NoProfileMatchesReason, StringComparison.Ordinal);
        // A local profile that reads the server's own match - so calibration is over as far as
        // recording goes - and was written before the job rule could name the message. Nothing
        // is wrong with it except that every record it makes says 职业未知, for the life of the
        // build, with no card and no button left to do anything about it. Calibration stays
        // armed beside it, silently, so a later draft can hand it the job it is missing. The
        // template is consulted last, and only for a profile in this shape, because reading it
        // costs a pass over the profile directory.
        var completing = calibratable && _selection.IsUsable &&
            _selection.Origin == ProfileOrigin.Local &&
            _selection.Profile is { MatchFromQueue: false } settled &&
            settled.Message(CalibratedShape.JobName) is null &&
            (_calibration.Template ?? SelectTemplateSafely())?.PlayerJob is not null;
        return (upgrading || retaining || completing || localProfileRefused || unknownBuild,
            upgrading, retaining, completing);
    }

    /// <summary>What earlier runs left for a newly armed build: corrected roulette names and carried evidence.</summary>
    private void CarryCalibrationMemory(CalibrationTemplate template)
    {
        // Names the player corrected on an earlier run, so the timeline is written with them
        // from the first draft rather than only after the next correction.
        try
        {
            _calibration.UseRoulettes(_calibrationServices.LoadRoulettes());
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
        }

        // What an earlier run of the Collector learned about this same build under this same
        // template. Without it every new version the player installs costs another evening of
        // play to re-collect what the software already knew.
        try
        {
            _calibration.Carry(
                _calibrationServices.LoadEvidence(
                    _game.Region, _game.GameBuild!, template.Source.ProfileSha256),
                _calibrationServices.ExplainEvidence(
                    _game.Region, _game.GameBuild!, template.Source.ProfileSha256));
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            // Carried evidence is an optimisation, never a requirement.
        }
    }

    /// <summary>
    /// Remembers the roulette names the player corrected and re-renders the timeline under
    /// them. A failure here costs a label and nothing else, so it is swallowed like the rest
    /// of the reference-data writes.
    /// </summary>
    /// <param name="renamings">What the player named, possibly empty.</param>
    private void RecordRenamings(IReadOnlyList<RouletteRenaming> renamings)
    {
        if (renamings.Count == 0)
        {
            return;
        }

        try
        {
            foreach (var renaming in renamings)
            {
                // Under the region the timeline was calibrated for, like its evidence (C-1).
                _calibrationServices.RecordRouletteName(
                    _calibration.Region, renaming.RouletteId, renaming.Name, _clock.UtcNow);
            }

            _calibration.UseRoulettes(_calibrationServices.LoadRoulettes());
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
        }
    }

    /// <summary>
    /// Removes the evidence file. Returns why it could not be removed, or null when it is gone (or
    /// nothing is armed); only 清空校准进度 acts on a failure (audit 2026-11-20, C-2).
    /// </summary>
    private Exception? ForgetCalibrationEvidence()
    {
        if (_calibration.GameBuild is not { } build)
        {
            return null;
        }

        // The region calibration was armed for, not the locator's latest answer: with the game
        // closed that is "unknown", and the armed region's file would survive 清空校准进度
        // (audit 2026-11-03, C-1).
        return _evidencePersistence.Delete(_calibration.Region, build);
    }

    /// <summary>Writes the evidence for the next run. Failure is never allowed to matter.</summary>
    private void SaveCalibrationEvidence()
    {
        if (_calibration.Template is not { } template || _calibration.GameBuild is not { } build ||
            _calibration.Evidence() is not { } evidence)
        {
            return;
        }

        _evidencePersistence.Save(_calibration.Region, build, template.Source.ProfileSha256, evidence);
    }

    /// <summary>
    /// 在会话锁内冻结周期证据；已有保存未裁决时保持原节流时间，下一个推导 tick 会重试。
    /// 磁盘工作由 Accept 的 finally 在消息交付线程外启动。
    /// </summary>
    private void StageCalibrationEvidence(TimeSpan mono)
    {
        if (_evidencePersistence.IsPeriodicSaveInFlight) return;
        if (_calibration.Template is not { } template || _calibration.GameBuild is not { } build ||
            _calibration.Evidence() is not { } evidence)
        {
            return;
        }

        if (_evidencePersistence.TryStage(
            _calibration.Region, build, template.Source.ProfileSha256, evidence, _calibration.Generation))
        {
            _calibrationLastSave = mono;
        }
    }

    /// <summary>兼容现有并发测试的执行入口；实际后台任务生命周期由证据保存协调器持有。</summary>
    internal Func<Action, Task> RunCalibrationFlush
    {
        get => _evidencePersistence.RunWrite;
        init => _evidencePersistence.RunWrite = value;
    }

    /// <summary>
    /// 在会话锁内裁决后台写入所属代次。重置或确认期间写出的旧证据必须先删除，
    /// 再保存当前状态，以免磁盘存储拒绝用较少但正确的新证据替换旧证据。
    /// 文件锁在此回调之前已释放；校准会话及 generation 的解释只属于管线。
    /// 删除只针对同一区服、同一版本内的重置：校准已解除，或已改为另一区服、另一版本时，
    /// 该文件里是停止采集时保存的最终证据，而此刻没有可重新保存的状态；删除它等于丢掉
    /// 玩家切换客户端之前的校准进度（2026-11-20）。
    /// </summary>
    private void ReconcileCalibrationEvidence(CalibrationEvidenceWrite pending, bool written)
    {
        if (!written)
        {
            return;
        }

        var sameKey = _calibration.Template is not null && _calibration.Region == pending.Region &&
            string.Equals(_calibration.GameBuild, pending.Build, StringComparison.Ordinal);
        if (!sameKey || (_calibration.Generation == pending.Generation && _calibration.Armed))
        {
            return;
        }

        // A re-arm for the same region and build holds the evidence only as carried, with nothing
        // observing it: the file is then the only copy of the final snapshot, and with no snapshot to
        // write in its place deleting it loses the evening (audit 2026-11-20, C-1).
        if (_calibration.Evidence() is null)
        {
            return;
        }

        _evidencePersistence.Delete(pending.Region, pending.Build);
        SaveCalibrationEvidence();
    }

    private void MaybeRefreshCalibration(TimeSpan mono)
    {
        if (!_calibration.Active)
        {
            return;
        }

        if (mono - _calibrationLastDerive < CalibrationDeriveInterval)
        {
            return;
        }

        _calibrationLastDerive = mono;
        if (mono - _calibrationLastSave >= CalibrationSaveInterval)
        {
            StageCalibrationEvidence(mono);
        }

        // On the same captured-time throttle as the draft: verification reads a full snapshot.
        _shared.Evaluate();

        // Progress ticks, blockers and timeline entries all change without the state
        // changing; the card must still learn about them, so the comparison is against what
        // was last announced, not against a value computed from the same freshly derived
        // draft a line earlier.
        var signature = CalibrationSignature();
        if (!string.Equals(signature, _calibrationSignature, StringComparison.Ordinal))
        {
            NotifyCalibrationChanged(signature);
        }

        NoteReadyDraft();
    }

    /// <summary>Passes a note of the duty-clear tally on; called on the parser's thread with the gate held.</summary>
    /// <param name="note">What the tally saw.</param>
    private void NoteDutyClear(DutyClearNote note) => DutyClearObserved?.Invoke(note);

    /// <summary>Passes a note of the duty-start tally on; called on the parser's thread with the gate held.</summary>
    /// <param name="note">What the tally saw.</param>
    private void NoteDutyStart(DutyStartNote note) => DutyStartObserved?.Invoke(note);

    /// <summary>
    /// Called before the machine is told of a loss - a gap, the game connection closing - live or
    /// replayed: the duty a clear completed may have ended inside it, so the next zone change is not
    /// reported as that duty's exit (<see cref="DutyClearTally.ForgetExit"/>).
    /// </summary>
    private void ForgetDutyClearExit() => _dutyClear?.ForgetExit();

    /// <summary>Announces calibration and remembers what was announced.</summary>
    /// <param name="signature">Signature just computed, when the caller already has one.</param>
    private void NotifyCalibrationChanged(string? signature = null)
    {
        _calibrationSignature = signature ?? CalibrationSignature();
        CalibrationChanged?.Invoke(_calibration.State);
    }

    private string CalibrationSignature()
    {
        var snapshot = _calibration.Snapshot();
        var progress = snapshot.Progress;
        return string.Join("|",
            snapshot.State,
            progress?.FinderRequestSeen, progress?.PopSeen, progress?.ZoneClusters,
            progress?.DutyEntrySeen, progress?.DutyExitSeen, progress?.PopShapeSeen,
            progress?.DutyZoneSeen, progress?.JobSeen,
            snapshot.Events.Count,
            snapshot.Events.Count > 0 ? snapshot.Events[^1].EventId : string.Empty,
            string.Join(";", snapshot.Blockers),
            _shared.Signature());
    }
}
