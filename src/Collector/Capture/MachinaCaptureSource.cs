using System.Buffers.Binary;
using System.Diagnostics;
using Machina.Infrastructure;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Protocol.Decoded;

namespace MentorRecorder.Collector.Capture;

/// <summary>
/// Read-only Npcap ingress with bounded first-packet handoff into Machina IP/TCP/bundle decoding.
/// Prepare opens the selected device before Oodle work. Only OS-confirmed full process tuples
/// with observed stream starts reach independent direction decoders; there is no injected hook,
/// raw socket fallback, packet output or raw capture file. This source preserves the existing
/// framing and observer contract and releases Oodle only after all native/decoder workers stop.
/// </summary>
public sealed class MachinaCaptureSource : ICaptureSource
{
    /// <summary>
    /// Trace fragments Machina itself writes when this capture will never produce data. Pinned
    /// against the referenced Machina assembly by <c>MachinaTraceContractTests</c>, which reads
    /// this very list (audit 2026-11-03, A3-3).
    /// </summary>
    internal static readonly (string Text, CaptureFailureCategory Category)[] MachinaFatalTraceMarkers =
    {
        ("Cannot load", CaptureFailureCategory.GameExecutableLoad),
        ("Unable to retrieve network data", CaptureFailureCategory.NetworkDataUnavailable),
        ("Cannot find one or more signatures", CaptureFailureCategory.OodleSignatureMismatch),
    };

    /// <summary>Fatal trace fragments that come from SharpPcap, a separate contract.</summary>
    internal static readonly (string Text, CaptureFailureCategory Category)[] SharpPcapFatalTraceMarkers =
    {
        ("Error opening", CaptureFailureCategory.PcapOpen),
        ("PcapException", CaptureFailureCategory.PcapError),
    };

    /// <summary>Both halves of Machina's "the game executable does not exist" line; fatal only together.</summary>
    internal static readonly string[] MissingExecutableTraceMarkers =
    {
        "OodleNative_Ffxiv: ffxiv_dx11 executable at path",
        "does not exist",
    };

    /// <summary>Trace fragments that mean this capture will never produce data.</summary>
    internal static readonly (string Text, CaptureFailureCategory Category)[] FatalTraceMarkers =
        MachinaFatalTraceMarkers.Concat(SharpPcapFatalTraceMarkers).ToArray();

    /// <summary>
    /// Trace fragments from Machina's bundle decoder that mean a bundle could not be
    /// decompressed.
    ///
    /// These are Machina's own internal debug strings, matched as text because Machina 2.4.8.3
    /// reports a decompression failure by writing a trace line and returning null -- it never
    /// raises the message, so <c>OnMessage</c> can never count it. Depending on another
    /// project's debug wording is guarded rather than hoped for:
    /// <c>OodleSignatureProfileTests.MachinaDecodeFailureTraceContractIsPinnedToTheReferencedPackage</c>
    /// fails the build when the referenced package is no longer the version these literals were
    /// read from. Without that gate a reworded upstream string would leave
    /// <c>decode_error_count</c> stuck at 0 and a session that was in fact all failures would
    /// read as clean evidence (review finding H-3).
    /// </summary>
    public static readonly IReadOnlyList<string> DecodeFailureTraceMarkers = new[]
    {
        "FFXIVBundleDecoder: Oodle Decompression failure",
        "FFXIVBundleDecoder: Oodle Decompression error",
        "FFXIVBundleDecoder: Decompression error",
    };

    // Monotonic time every message is stamped with: a stopwatch started with the source, or the
    // owner's own clock so a trace's messages and markers share one time base (audit 2026-11-20,
    // A2b-1).
    private readonly Func<TimeSpan> _mono;

    /// <summary>The clock this source stamps its messages with.</summary>
    internal Func<TimeSpan> Mono => _mono;

    private readonly object _gate = new();
    private readonly object _lifecycleGate = new();
    private readonly OodleTempCopyCleaner _cleaner;
    private readonly RotatingFileLogger _logger;
    private readonly Domain.Time.IClock _clock;
    // The Collector's data directory (beside the temp-copy manifest), where the marker of a
    // discovered Oodle set in force is kept; null without a manifest.
    private readonly string? _dataDirectory;
    private OodleSignatureRuntime? _oodleSignatureRuntime;
    private IMachinaMonitor? _monitor;
    private readonly Func<CaptureStartOptions, IMachinaMonitor>? _monitorFactory;
    private readonly Func<int, System.Net.IPAddress?, int?> _connectionCounter = GameTcpConnectionProbe.TryCount;
    private readonly bool _hasCustomConnectionCounter;
    private readonly Func<int, CapturePathPlan, int?>? _pathConnectionCounter;
    // Whether this process holds the elevated half of a split token, asked at every start
    // (ElevatedOodleGate; review 2026-12-16, M24), and the shipped profile root the gate and the
    // signature runtime read; null is the installed one.
    private readonly Func<bool> _elevated = static () => WindowsNpcapEnvironment.SplitTokenElevated;
    private readonly string? _profileRoot;
    private readonly ElevatedOodleArea.Policy? _areaPolicy;
    // Why the built-in table is in force when a temporary signature set was held back; for the diagnostics.
    private UserText? _signatureNotice;
    private MachinaTraceListener? _traceListener;
    private ICaptureSourceObserver? _observer;
    private CaptureStartOptions? _options;
    /// <summary>Rejected-frame header samples written per source lifetime.</summary>
    private const int FramingRejectionSamples = 8;

    /// <summary>
    /// IPC segments a round must read before a donor's or discovered set counts as having decoded the game stream, and
    /// its crash marker goes (review 2026-12-16, M25). Not the first one: Machina 2.4.8.3 hands on a bundle that is not
    /// compressed without calling Oodle at all, and at the title screen the lobby connection delivers a few IPC segments
    /// before the zone connection begins - ten in the cn.2026.08.05 evidence trace
    /// (protocol-profiles/oodle-signatures/evidence) - so a set whose decompression ends the Collector would have lost
    /// its marker before it was ever called. The zone connection is the stream Oodle decompresses (without the right
    /// signatures a client cannot be decoded at all) and delivered this many within two seconds of the first.
    /// </summary>
    internal const int DecodedStreamIpcSegments = 256;

    /// <summary>Machina trace lines written verbatim per kind, per source lifetime.</summary>
    internal const int MonitorTraceSamples = 8;

    /// <summary>How often the suppressed trace counts are flushed as one aggregate record.</summary>
    internal const int MonitorTraceSummaryIntervalMs = 30_000;

    private readonly object _traceGate = new();
    private readonly long[] _traceSeen = new long[3];
    private readonly long[] _traceSuppressed = new long[3];
    private long _traceSummaryAtMs = Environment.TickCount64;
    // What this capture read and failed to read, for one question at its end: did a signature
    // set found on this machine decode anything at all? Counts IPC segments only.
    private long _messagesRead;
    private long _decodeFailures;

    private int _framingRejectionSampleLogged;
    private int _preexistingTcpConnections = -1;
    private bool _disposed;
    private bool _monitorStopped, _monitorDisposed;

    /// <summary>Creates a source.</summary>
    /// <param name="logger">Local diagnostic log; never receives payload bytes.</param>
    /// <param name="cleaner">Temp-copy cleaner; a default one over the temp folder when null.</param>
    /// <param name="clock">
    /// Clock every observation is stamped with. One clock, deliberately: the lifecycle events
    /// and crash recovery already read this machine's clock, and mixing them with the server's
    /// bundle epoch makes an ordinary finish look like a run that ended before it started
    /// (review finding H-8).
    /// </param>
    /// <param name="oodleTempManifestPath">
    /// Manifest of temp copies this capture owns; null keeps the copies in memory only.
    /// </param>
    /// <param name="mono">
    /// Monotonic time to stamp messages with; a stopwatch started here when null. A trace passes
    /// the clock its markers are stamped with.
    /// </param>
    public MachinaCaptureSource(
        RotatingFileLogger? logger = null,
        OodleTempCopyCleaner? cleaner = null,
        Domain.Time.IClock? clock = null,
        string? oodleTempManifestPath = null,
        Func<TimeSpan>? mono = null)
    {
        _logger = logger ?? RotatingFileLogger.Disabled;
        _clock = clock ?? Domain.Time.SystemClock.Instance;
        if (mono is null)
        {
            var stopwatch = Stopwatch.StartNew();
            mono = () => stopwatch.Elapsed;
        }

        _mono = mono;
        _dataDirectory = string.IsNullOrWhiteSpace(oodleTempManifestPath)
            ? null
            : Path.GetDirectoryName(Path.GetFullPath(oodleTempManifestPath));
        // Asked of _elevated when the manifest would be touched, so a test's stand-in, set after this constructor,
        // governs the manifest as it governs the gate (review 2026-12-16, CR S1).
        _cleaner = cleaner ?? new OodleTempCopyCleaner(
            null,
            (eventName, count) => _logger.Write(
                LogLevel.Info, "capture", eventName, new Dictionary<string, object?> { ["count"] = count }),
            oodleTempManifestPath,
            () => _elevated());
    }

    /// <summary>A source over a synthetic monitor, for tests.</summary>
    /// <param name="elevated">
    /// Whether the process counts as elevated for <see cref="ElevatedOodleGate"/>; not elevated when
    /// null, so a test suite run from an elevated shell behaves as it does from an ordinary one.
    /// </param>
    /// <param name="profileRoot">Profile root standing in for the shipped one; the installed one when null.</param>
    /// <param name="protectedArea">Protected folder standing in for the installation folder's; that one when null.</param>
    /// <param name="clock">Clock standing in for this machine's; the system clock when null.</param>
    internal MachinaCaptureSource(Func<CaptureStartOptions, IMachinaMonitor> monitorFactory,
        Func<int, System.Net.IPAddress?, int?>? connectionCounter = null,
        Func<int, CapturePathPlan, int?>? pathConnectionCounter = null,
        RotatingFileLogger? logger = null,
        string? oodleTempManifestPath = null,
        Func<bool>? elevated = null,
        string? profileRoot = null,
        ElevatedOodleArea.Policy? protectedArea = null,
        Domain.Time.IClock? clock = null)
        : this(logger, clock: clock, oodleTempManifestPath: oodleTempManifestPath)
    {
        _monitorFactory = monitorFactory;
        _connectionCounter = connectionCounter ?? GameTcpConnectionProbe.TryCount;
        _hasCustomConnectionCounter = connectionCounter is not null;
        _pathConnectionCounter = pathConnectionCounter;
        _elevated = elevated ?? (static () => false);
        _profileRoot = profileRoot;
        _areaPolicy = protectedArea;
    }

    /// <inheritdoc />
    public string Kind => _monitorFactory is null ? "machina-npcap" : "synthetic-machina-adapter";

    /// <inheritdoc />
    public bool IsRunning
    {
        get
        {
            lock (_gate)
            {
                return _monitor is not null;
            }
        }
    }

    /// <inheritdoc />
    public bool ReadsGameExecutable { get; private set; }

    /// <inheritdoc />
    public int? PreexistingTcpConnections => ConnectionCountForLog();

    /// <inheritdoc />
    /// <remarks>
    /// The monitor reference is taken under <c>_gate</c> and released again before its counters
    /// are read, and that ordering is load-bearing. The decode worker calls Machina while
    /// holding the reassembly buffer's own lock, and Machina reports a decompression failure
    /// through <see cref="Trace"/>, which re-enters this class and takes <c>_gate</c>. Reading
    /// the buffer's counters from inside <c>_gate</c> would let one thread hold the buffer lock
    /// and want this one while another holds this one and wants the buffer lock: a hang of the
    /// whole collector, on the exact path a silent capture is being diagnosed from.
    /// </remarks>
    public CaptureIngressCounters IngressCounters => CurrentMonitor?.Ingress ?? CaptureIngressCounters.Empty;

    CaptureLoss ICaptureSource.Loss => CurrentMonitor?.Loss ?? default;

    /// <inheritdoc />
    public CapturePathStatus PathStatus => CurrentMonitor?.PathStatus ?? CapturePathStatus.Unmeasured;

    private IMachinaMonitor? CurrentMonitor
    {
        get
        {
            lock (_gate) return _monitor;
        }
    }

    /// <inheritdoc />
    public OodleSignatureUse SignatureUse
    {
        get
        {
            lock (_gate)
            {
                if (_monitor is null)
                {
                    // A failed built-in start has already removed the monitor by the time
                    // its owner reads the reason why temporary signatures were skipped.
                    return _signatureNotice is null ? OodleSignatureUse.None
                        : OodleSignatureUse.None with { Notice = _signatureNotice };
                }

                return _oodleSignatureRuntime is { } runtime
                    ? new OodleSignatureUse(runtime.SourceToken, runtime.Profile.Id, runtime.StatusToken)
                    : OodleSignatureUse.Builtin with { Notice = _signatureNotice };
            }
        }
    }

    /// <summary>Number of Machina trace lines seen since the last start.</summary>
    public long MonitorMessageCount => _traceListener?.Count ?? 0;

    /// <inheritdoc />
    public void Start(CaptureStartOptions options, ICaptureSourceObserver observer)
    {
        lock (_lifecycleGate) StartCore(options, observer);
    }

    private void StartCore(CaptureStartOptions requested, ICaptureSourceObserver observer)
    {
        ArgumentNullException.ThrowIfNull(requested);
        ArgumentNullException.ThrowIfNull(observer);
        ObjectDisposedException.ThrowIf(_disposed, this);

        lock (_gate)
        {
            if (_monitor is not null)
            {
                throw new CollectorException(
                    ErrorCodes.CaptureAlreadyRunning, CollectorTexts.CaptureStartAlreadyRunning());
            }
        }

        // Elevated, nothing is mapped into this process before the gate has accepted the executable, and what
        // Machina is given is the gate's verified copy in the protected folder, held until this start has returned
        // (ElevatedOodleGate). Entered before anything of this source changes, so a refusal leaves it as it was.
        // Starts are serialized by the lifecycle gate, so the check above still holds below.
        using var executableGate = ElevatedOodleGate.Enter(requested, _elevated(), _profileRoot, _logger, _areaPolicy);
        var options = executableGate.Effective(requested);

        lock (_gate)
        {
            _observer = observer;
            _options = options;
            _signatureNotice = null;
            _framingRejectionSampleLogged = 0;
            lock (_traceGate)
            {
                Array.Clear(_traceSeen);
                Array.Clear(_traceSuppressed);
                _traceSummaryAtMs = Environment.TickCount64;
            }

            Volatile.Write(ref _preexistingTcpConnections, -1);
            ReadsGameExecutable = options.Oodle == OodleMode.FfxivTcp;
        }

        if (ReadsGameExecutable)
        {
            // Enable registration of the exact native-owned copy path during initialization.
            // Directory contents, file lengths and hashes cannot establish ownership. Elevated, Machina's
            // copy lands under the protected temp folder instead of the user's.
            _cleaner.Arm(options.GameExecutablePath, executableGate.TempRoot);
        }

        var monitor = CreateMonitor(options);
        lock (_gate) _monitor = monitor;
        _monitorStopped = _monitorDisposed = false;
        int? connectionsAtStart = null;
        var launchedJustNow = false;
        try
        {
            monitor.Prepare();
            // Counted only now that the device is open: a connection opened before this point
            // had its handshake missed, one opened after it is captured. Counting earlier lets a
            // connection opened in between be neither (audit 2026-10-03, OA-9).
            connectionsAtStart = options.PathPlan is { } plan && !_hasCustomConnectionCounter
                ? (_pathConnectionCounter ?? GameTcpConnectionProbe.TryCountPaths)(options.ProcessId, plan)
                : _connectionCounter(options.ProcessId, options.BindAddress);
            // A client launched moments ago is not in the world yet: what it already holds is web
            // traffic the port rule cannot recognise -- through a proxy on this computer, say -- and
            // no game connection whose handshake was missed (audit 2026-12-06, A1-2).
            launchedJustNow = GameTrafficConnections.LaunchedJustNow(options.GameStartedAtUtc, _clock.UtcNow);
            Volatile.Write(ref _preexistingTcpConnections, launchedJustNow ? 0 : connectionsAtStart ?? -1);

            // Everything that makes Machina copy and load the executable happens in here.
            using (executableGate.RedirectTemp())
            {
                // Own both resources before startup can fail. A rollback failure must leave
                // references on the source so its owner can retry instead of releasing Oodle.
                var signatureRuntime = OodleSignatureRuntime.TryCreate(
                    options, _profileRoot, _logger, _cleaner, _dataDirectory,
                    notice: text => { lock (_gate) _signatureNotice = text; });
                _oodleSignatureRuntime = signatureRuntime;
                try
                {
                    signatureRuntime?.Install();
                }
                catch (CollectorException ex) when (signatureRuntime is { IsPatternFallback: true })
                {
                    // A donor that fit the file but not the mapped image is not a reason to
                    // refuse capture: the built-in table is the same answer we had before.
                    _logger.WriteError("capture", "oodle_pattern_fallback_failed", ex);
                    signatureRuntime.Dispose();
                    _oodleSignatureRuntime = null;
                }

                // Attach after profile initialization so bootstrap fallback traces are not
                // mistaken for a live-monitor fault.
                var listener = new MachinaTraceListener(OnMonitorTrace);
                Trace.Listeners.Add(listener);
                _traceListener = listener;
                monitor.Start();
            }
        }
        catch (Exception ex)
        {
            try { StopCore(); }
            catch (Exception cleanupError)
            {
                throw new CollectorException(ErrorCodes.Internal,
                    CollectorTexts.CaptureStartNativeReleaseFailed(), inner: new AggregateException(ex, cleanupError));
            }
            throw Translate(ex, options.AdapterId);
        }

        _logger.Write(LogLevel.Info, "capture", "monitor_started", new Dictionary<string, object?>
        {
            ["monitor_type"] = nameof(NetworkMonitorType.WinPCap),
            ["injected_hook_enabled"] = false,
            ["oodle_mode"] = options.Oodle.ToString(),
            ["reads_game_executable"] = ReadsGameExecutable,
            ["process_id"] = options.ProcessId,
            ["preexisting_tcp_connections"] = ConnectionCountForLog(),
            // Counts and a flag only: why a capture that found connections reports none.
            ["connections_at_start"] = connectionsAtStart,
            ["game_launched_just_now"] = launchedJustNow,
            ["remote_ip_filter"] = false,
        });
    }

    /// <summary>
    /// Puts a runtime in force on a started source, as a successful install would. A successful install needs a real
    /// client, so tests of what the source does with a set in force - its marker, its diagnostics - start here.
    /// </summary>
    /// <param name="runtime">The runtime to keep.</param>
    internal void KeepSignatureRuntimeForTest(OodleSignatureRuntime runtime)
    {
        lock (_gate) _oodleSignatureRuntime = runtime;
    }

    /// <inheritdoc />
    /// <remarks>
    /// Serialized with <see cref="Start"/> and <see cref="Stop"/>, so a path is never added to a
    /// monitor being released. The native opens run outside <c>_gate</c>, like every other read of
    /// the monitor (see <see cref="IngressCounters"/>).
    /// </remarks>
    public IReadOnlyList<CaptureInterfaceBinding>? ExtendPaths(IReadOnlyList<CaptureInterfaceBinding> added)
    {
        ArgumentNullException.ThrowIfNull(added);
        lock (_lifecycleGate)
        {
            IMachinaMonitor? monitor;
            CaptureStartOptions? options;
            lock (_gate)
            {
                monitor = _disposed ? null : _monitor;
                options = _options;
            }
            if (monitor is null || options is null) return null;
            var planned = monitor.ExtendPaths(added);
            if (planned is not { Count: > 0 }) return planned;

            // A connection the game already held over a new card had its handshake missed, exactly
            // like one it held when capture started: counted with those, now that the card is open,
            // so the "log in again" warning covers it while it is in use (OA-9 timing). Only over
            // the cards that opened: a connection over one that did not is not read at all, which a
            // relog would not change, and that card is counted in capture_open_failures instead
            // (audit 2026-12-06, A1-3). None while the client is moments old, as at start (A1-2).
            var closed = monitor.PathStatus.ClosedInterfaces ?? Array.Empty<string>();
            var opened = planned.Where(binding => !closed.Contains(
                CapturePathPlan.NormalizeIdentity(binding.AdapterId), StringComparer.OrdinalIgnoreCase)).ToArray();
            var late = _hasCustomConnectionCounter ? null
                : opened.Length == 0 || GameTrafficConnections.LaunchedJustNow(options.GameStartedAtUtc, _clock.UtcNow) ? 0
                : (_pathConnectionCounter ?? GameTcpConnectionProbe.TryCountPaths)(
                    options.ProcessId, new CapturePathPlan(opened, Automatic: true, CandidateLimitReached: false));
            var before = Volatile.Read(ref _preexistingTcpConnections);
            if (late is { } count && before >= 0) Volatile.Write(ref _preexistingTcpConnections, before + count);

            // Counts only: device identities and addresses never reach the log.
            _logger.Write(LogLevel.Info, "capture", "capture_paths_extended", new Dictionary<string, object?>
            {
                ["requested"] = added.Count,
                ["planned"] = planned.Count,
                ["open_interfaces"] = monitor.PathStatus.OpenInterfaces,
                ["connections_already_open"] = late,
            });
            return planned;
        }
    }

    /// <inheritdoc />
    public void Stop()
    {
        // The copies this capture made are deleted through its cleaner's registration; Machina's
        // temp folder is not swept by file name (audit 2026-10-03, OB-6, OodleTempCopyCleaner).
        lock (_lifecycleGate) StopCore();
    }

    private void StopCore()
    {
        IMachinaMonitor? monitor;
        OodleSignatureRuntime? signatureRuntime;
        lock (_gate)
        {
            monitor = _monitor;
            signatureRuntime = _oodleSignatureRuntime;
            _observer = null;
            _options = null;
        }

        if (monitor is null)
        {
            signatureRuntime?.Dispose();
            _oodleSignatureRuntime = null;
            return;
        }

        int removed;
        try
        {
            Detach(monitor);
            // The monitor stopped and the process is still here: a donor's or discovered set in
            // force did not end the Collector (audit 2026-11-20, A2-1).
            signatureRuntime?.ClearCrashSentinel();
            // The last resort, and only here: a discovered set that read nothing and failed
            // to read something was wrong. Before the runtime is released, so the excerpts
            // name the set that was in force.
            if (signatureRuntime is { IsDiscovered: true } &&
                Interlocked.Read(ref _messagesRead) == 0 && Interlocked.Read(ref _decodeFailures) > 0)
            {
                signatureRuntime.LogContextAfterFailedDecode();
            }

            Interlocked.Exchange(ref _messagesRead, 0);
            Interlocked.Exchange(ref _decodeFailures, 0);
            signatureRuntime?.Dispose();

            // Only a fully released monitor forgets its resources. A failure deliberately
            // leaves both references on the source so its owner can retry rather than
            // proceeding to release Oodle while a live monitor may still be using it.
            lock (_gate)
            {
                _monitor = null;
                _oodleSignatureRuntime = null;
            }
        }
        finally
        {
            // The sweep and the trace listener are independent of whether the native monitor
            // could be released, and both are promises this project has made: the temp copy of
            // the game executable must be gone (docs/privacy-boundary.md section 4.2), and a
            // listener left on the process-wide Trace.Listeners keeps a dead capture source
            // reachable and still receiving. A monitor.Stop() that keeps throwing must not be
            // able to skip either of them forever (review finding H-8). The cleaner stays armed
            // until the monitor really is gone, so a copy still locked by the loader is swept
            // again on the next attempt instead of being forgotten.
            RemoveTraceListener();
            FlushMonitorTraceSummary();
            removed = SafeSweep(disarm: _monitorStopped && _monitorDisposed);
        }

        _logger.Write(LogLevel.Info, "capture", "monitor_stopped", new Dictionary<string, object?>
        {
            ["oodle_temp_copies_removed"] = removed,
        });
    }

    /// <summary>
    /// The monitor a start installs: the test's synthetic one when this source was given a factory, otherwise the
    /// prepared first-packet transport (<see cref="Configure"/>), whose device is open before Oodle initializes.
    /// </summary>
    /// <param name="options">The start's options.</param>
    internal IMachinaMonitor CreateMonitor(CaptureStartOptions options) =>
        _monitorFactory?.Invoke(options) ?? Configure(options);

    /// <summary>Wires the source's callbacks to the monitor. Tests can supply synthetic ingress and ownership.</summary>
    internal FirstPacketMonitor Configure(
        CaptureStartOptions options,
        INpcapPacketReader? reader = null,
        Func<IReadOnlyCollection<TCPConnection>>? connections = null,
        Action? initialize = null) => new(options,
        (stream, epoch, bytes, inbound) => OnMessage(stream, epoch, bytes,
            inbound ? MessageDirection.Inbound : MessageDirection.Outbound),
        (reason, error) => { ICaptureSourceObserver? sink; lock (_gate) sink = _observer; sink?.OnFault(reason, error); },
        reader: reader, connections: connections, initialize: initialize, cleaner: _cleaner,
        connectionClosed: OnConnectionClosed,
        directionDamaged: OnDirectionDamaged, logger: _logger);

    /// <summary>
    /// One connection that had been delivering decoded game messages is over: it was closed
    /// (FIN/RST) or the operating system no longer lists it for the game process. Reported so
    /// the state machine can reach DISCONNECTED, which the live path otherwise has no producer
    /// for (review finding H-6).
    /// </summary>
    private void OnConnectionClosed()
    {
        ICaptureSourceObserver? observer;
        lock (_gate)
        {
            observer = _observer;
        }

        _logger.Write(LogLevel.Warn, "capture", "game_connection_closed", new Dictionary<string, object?>());
        observer?.OnConnectionClosed();
    }

    /// <summary>
    /// One direction of a game connection was given up after a gap it could not fill. Reported
    /// under the key the connection's decoded messages carry, so the parser can tell whether the
    /// connection was carrying the run (audit 2026-10-03, CS3a-X1); the session-wide count in the
    /// ingress counters says only how many.
    /// </summary>
    /// <param name="connectionKey">Opaque key of the stream that lost the direction.</param>
    /// <param name="inbound">True when the server-to-client direction was given up.</param>
    private void OnDirectionDamaged(string connectionKey, bool inbound)
    {
        ICaptureSourceObserver? observer;
        lock (_gate)
        {
            observer = _observer;
        }

        observer?.OnDirectionDamaged(connectionKey, inbound ? MessageDirection.Inbound : MessageDirection.Outbound);
    }

    internal void OnMessage(DecodedTcpStream stream, long epoch, byte[]? message, MessageDirection direction)
    {
        ICaptureSourceObserver? observer;
        CaptureStartOptions? options;
        lock (_gate)
        {
            observer = _observer;
            options = _options;
        }

        if (observer is null || options is null)
        {
            return;
        }

        try
        {
            if (message is null || !FfxivFraming.TryRead(message, out var frame))
            {
                Interlocked.Increment(ref _decodeFailures);
                observer.OnDecodeError();
                LogFramingRejection(message, direction);
                return;
            }

            // Only an IPC segment proves the set decoded anything: control segments (keep-alives)
            // frame even while every compressed bundle fails (audit 2026-11-20, A1-2).
            if (frame.SegmentType == FfxivFraming.SegmentTypeIpc &&
                Interlocked.Increment(ref _messagesRead) == DecodedStreamIpcSegments)
            {
                // A set that has decompressed the game stream is not the one that ends the
                // Collector: its marker goes now, so a round cut off later - by a shutdown, say -
                // does not keep the next round from using it (review 2026-12-14, item 3). Not at
                // the first IPC segment, which may have passed no Oodle call (review 2026-12-16, M25).
                Volatile.Read(ref _oodleSignatureRuntime)?.ClearCrashSentinel();
            }

            // The payload is copied out of Machina's buffer immediately: the buffer is reused
            // by the capture loop, and nothing downstream may hold a reference to it.
            var payload = new byte[frame.PayloadLength];
            if (frame.PayloadLength > 0)
            {
                Array.Copy(message, frame.PayloadOffset, payload, 0, frame.PayloadLength);
            }

            observer.OnMessage(new DecodedMessage(
                options.CaptureSessionId,
                direction,
                // This machine's clock, never the bundle epoch. The epoch travels on as a
                // diagnostic field (DecodedMessage.Epoch) so a clock comparison is still
                // possible, but it must not be the wall clock a run's own timestamps are
                // built from: those are compared against lifecycle events and recovery
                // timestamps, which come from here (review finding H-8).
                _clock.UtcNow,
                _mono(),
                epoch,
                frame.SegmentType,
                frame.Opcode,
                payload,
                stream.Key)
            {
                TcpStream = stream,
                SourceActor = frame.SourceActor,
                TargetActor = frame.TargetActor,
            });
        }
        catch (Exception ex) when (ExceptionFilter.Recoverable(ex))
        {
            // A malformed message is data, not a bug in the caller. Count it and carry on;
            // throwing back into Machina's capture loop would end the capture.
            observer.OnDecodeError();
            _logger.WriteError("capture", "decode_failed", ex);
        }
    }

    /// <summary>
    /// Logs one content-free structural sample when Machina delivered a message that our
    /// framing gate rejected. The callback bytes and all decoded fields are deliberately
    /// excluded; the event only records whether capture may have attached mid-connection.
    /// </summary>
    private void LogFramingRejection(byte[]? message, MessageDirection direction)
    {
        // A handful of samples per source, not one: the first rejection alone cannot tell a
        // midstream garbage stream (random bytes) from a systematic framing mismatch (a
        // consistent, plausible-looking header the reader nevertheless refuses).
        if (Interlocked.Increment(ref _framingRejectionSampleLogged) > FramingRejectionSamples)
        {
            return;
        }

        var length = message?.Length ?? 0;
        var preexistingConnections = Volatile.Read(ref _preexistingTcpConnections);
        var fields = new Dictionary<string, object?>
        {
            ["direction"] = direction.ToString(),
            ["buffer_length"] = length,
            ["preexisting_tcp_connections"] =
                preexistingConnections >= 0 ? preexistingConnections : null,
            ["midstream_start_possible"] = preexistingConnections > 0,
        };

        // Structural header fields only (declared length, segment type, the first four
        // bytes): enough to see whether a segment header is there at all. Never the body.
        if (message is { Length: >= FfxivFraming.SegmentHeaderBytes })
        {
            fields["declared_length"] = BinaryPrimitives.ReadUInt32LittleEndian(message.AsSpan(0, 4));
            fields["segment_type"] = BinaryPrimitives.ReadUInt16LittleEndian(message.AsSpan(12, 2));
            fields["head4_hex"] = Convert.ToHexString(message.AsSpan(0, 4)).ToLowerInvariant();
        }

        _logger.Write(LogLevel.Warn, "capture", "framing_rejected", fields);
    }

    private int? ConnectionCountForLog()
    {
        var count = Volatile.Read(ref _preexistingTcpConnections);
        return count >= 0 ? count : null;
    }

    /// <summary>
    /// Turns one Machina trace line into at most one log record.
    ///
    /// Sampled like <see cref="LogFramingRejection"/>: Oodle's TCP decompressor is stateful, so
    /// one lost segment makes every later compressed bundle on that direction fail, and logging
    /// each failure is a synchronous disk write on the decode thread while it holds the
    /// process-wide trace gate. Forty minutes of that rotates away the very log the failure
    /// would have to be diagnosed from (review finding M-6). The first
    /// <see cref="MonitorTraceSamples"/> lines of each kind are written verbatim; after that
    /// only a periodic count is.
    /// </summary>
    /// <param name="text">Raw trace line from Machina.</param>
    private void OnMonitorTrace(string text)
    {
        var sanitized = RotatingFileLogger.Sanitize(text);
        var fatalMarker = Array.Find(FatalTraceMarkers,
            item => sanitized.Contains(item.Text, StringComparison.OrdinalIgnoreCase));
        CaptureFailureCategory? category = fatalMarker.Text is not null ? fatalMarker.Category : null;
        if (category is null && Array.TrueForAll(MissingExecutableTraceMarkers,
                part => sanitized.Contains(part, StringComparison.OrdinalIgnoreCase)))
            category = CaptureFailureCategory.GameExecutableMissing;
        var fatal = category is not null;
        // Bundle decompression fails upstream of MessageReceived/MessageSent. Machina 2.4.8.3
        // only emits a trace and returns null, so OnMessage cannot count those failures.
        // Do not count the following "Resetting stream" line a second time.
        var decodeError = false;
        foreach (var marker in DecodeFailureTraceMarkers)
        {
            if (sanitized.Contains(marker, StringComparison.OrdinalIgnoreCase))
            {
                decodeError = true;
                break;
            }
        }

        // Which Oodle signature the scan could not place. Only the enum name is logged, and
        // always: among thirteen start-up lines it would otherwise be one the sampling drops
        // (2026-11-20, a Global build no table fits - nothing said which of the twelve it was).
        if (MissingSignatureName(sanitized) is { } signature)
        {
            _logger.Write(
                LogLevel.Warn,
                "capture",
                "oodle_signature_missing",
                new Dictionary<string, object?> { ["signature"] = signature });
        }

        var kind = fatal ? "fatal" : decodeError ? "decode_error" : "diagnostic";
        if (SampleMonitorTrace(kind))
        {
            _logger.Write(
                fatal ? LogLevel.Error : decodeError ? LogLevel.Warn : LogLevel.Info,
                "capture",
                "monitor_trace",
                // Upstream trace strings may include packet hex, addresses and paths.
                new Dictionary<string, object?> { ["kind"] = kind, ["category"] = category?.ToString() });
        }

        if (!fatal && !decodeError)
        {
            return;
        }

        ICaptureSourceObserver? observer;
        lock (_gate)
        {
            observer = _observer;
        }

        if (decodeError)
        {
            Interlocked.Increment(ref _decodeFailures);
            observer?.OnDecodeError();
        }

        // Machina reports its own thread's failures through Trace rather than by throwing
        // into ours. Without this, a monitor that died on startup would sit at zero packets
        // and look merely idle.
        if (category is { } failure)
            observer?.OnMonitorFault(failure, MonitorFailureText(failure));
    }

    internal static UserText MonitorFailureText(CaptureFailureCategory failure) => failure switch
    {
        CaptureFailureCategory.OodleSignatureMismatch => CollectorTexts.CaptureFaultMonitorOodle(),
        CaptureFailureCategory.GameExecutableMissing => CollectorTexts.CaptureFaultMonitorMissing(),
        CaptureFailureCategory.GameExecutableLoad => CollectorTexts.CaptureFaultMonitorLoad(),
        CaptureFailureCategory.NetworkDataUnavailable => CollectorTexts.CaptureFaultMonitorNetwork(),
        CaptureFailureCategory.PcapOpen => CollectorTexts.CaptureFaultMonitorOpen(),
        CaptureFailureCategory.PcapError => CollectorTexts.CaptureFaultMonitorPcap(),
        _ => CollectorTexts.CaptureFaultMonitor(),
    };

    /// <summary>Machina's and our scanner's line for a signature that was not found.</summary>
    public const string MissingSignatureMarker = "Missing Signature [";

    /// <summary>
    /// The signature a "Missing Signature [X]" trace line names, when X is one of Machina's
    /// <see cref="Machina.FFXIV.Memory.SignatureType"/> names; null for every other line.
    /// </summary>
    /// <param name="trace">Sanitized trace text.</param>
    public static string? MissingSignatureName(string trace)
    {
        var at = trace.IndexOf(MissingSignatureMarker, StringComparison.Ordinal);
        if (at < 0)
        {
            return null;
        }

        var start = at + MissingSignatureMarker.Length;
        var end = trace.IndexOf(']', start);
        if (end <= start)
        {
            return null;
        }

        return Enum.TryParse<Machina.FFXIV.Memory.SignatureType>(trace[start..end], out var type) &&
            Enum.IsDefined(type) && string.Equals(type.ToString(), trace[start..end], StringComparison.Ordinal)
            ? type.ToString()
            : null;
    }

    /// <summary>
    /// Decides whether this trace line is written verbatim, and folds the rest into the
    /// periodic summary. True for at most <see cref="MonitorTraceSamples"/> lines per kind per
    /// source lifetime; suppressed lines are counted and flushed as one aggregate record every
    /// <see cref="MonitorTraceSummaryIntervalMs"/>.
    /// </summary>
    /// <param name="kind">Categorical severity of the line.</param>
    private bool SampleMonitorTrace(string kind)
    {
        long[] pending;
        int index = kind switch { "fatal" => 0, "decode_error" => 1, _ => 2 };
        lock (_traceGate)
        {
            if (++_traceSeen[index] <= MonitorTraceSamples)
            {
                return true;
            }

            _traceSuppressed[index]++;
            var now = Environment.TickCount64;
            if (now - _traceSummaryAtMs < MonitorTraceSummaryIntervalMs)
            {
                return false;
            }

            _traceSummaryAtMs = now;
            pending = (long[])_traceSuppressed.Clone();
            Array.Clear(_traceSuppressed);
        }

        _logger.Write(LogLevel.Info, "capture", "monitor_trace_summary", new Dictionary<string, object?>
        {
            ["fatal"] = pending[0],
            ["decode_error"] = pending[1],
            ["diagnostic"] = pending[2],
            ["interval_ms"] = MonitorTraceSummaryIntervalMs,
        });
        return false;
    }

    /// <summary>Flushes any suppressed trace counts that never reached a summary interval.</summary>
    private void FlushMonitorTraceSummary()
    {
        long[] pending;
        lock (_traceGate)
        {
            if (_traceSuppressed[0] + _traceSuppressed[1] + _traceSuppressed[2] == 0)
            {
                return;
            }

            pending = (long[])_traceSuppressed.Clone();
            Array.Clear(_traceSuppressed);
            Array.Clear(_traceSeen);
            _traceSummaryAtMs = Environment.TickCount64;
        }

        _logger.Write(LogLevel.Info, "capture", "monitor_trace_summary", new Dictionary<string, object?>
        {
            ["fatal"] = pending[0],
            ["decode_error"] = pending[1],
            ["diagnostic"] = pending[2],
            ["interval_ms"] = MonitorTraceSummaryIntervalMs,
        });
    }

    private void Detach(IMachinaMonitor monitor)
    {
        monitor.DetachCallbacks();
        // Successful stages are remembered; a failure never discards the native monitor or
        // proceeds to release Oodle while its monitor may still be using that global state.
        if (!_monitorStopped) { monitor.Stop(); _monitorStopped = true; }
        if (!_monitorDisposed) { monitor.Dispose(); _monitorDisposed = true; }
    }

    private void RemoveTraceListener()
    {
        if (_traceListener is not { } listener)
        {
            return;
        }

        _traceListener = null;
        try
        {
            Trace.Listeners.Remove(listener);
            listener.Dispose();
        }
        catch (Exception ex) when (ExceptionFilter.Recoverable(ex))
        {
            _logger.WriteError("capture", "trace_listener_remove_failed", ex);
        }
    }

    private int SafeSweep(bool disarm)
    {
        try
        {
            var removed = _cleaner.Sweep();
            if (disarm)
            {
                _cleaner.Disarm();
            }

            return removed;
        }
        catch (Exception ex) when (ExceptionFilter.Recoverable(ex))
        {
            _logger.WriteError("capture", "oodle_temp_sweep_failed", ex);
            return 0;
        }
    }

    internal static CollectorException Translate(Exception error, string? adapterId = null)
    {
        // "The card is not in the list" is not "Npcap is missing": translating it that way
        // tells the user to reinstall a working driver and makes the follow poll back off for
        // thirty seconds when all that is needed is another look at the device list
        // (review finding H-1).
        if (error is CollectorException refusal)
        {
            return refusal;
        }

        if (error.Message.Contains(NpcapPacketReader.AdapterListChangedMessage, StringComparison.Ordinal))
        {
            return NpcapPacketReader.AdapterListChanged(adapterId);
        }

        // Machina raises its pcap failures as ApplicationException subclasses. The user-facing
        // answer is the same for all of them: Npcap is not usable from here. Anything else --
        // an unsupported link type, a reader that never came up, the Oodle setup -- is not
        // about the driver, and ERR_NPCAP_MISSING would send the user to reinstall a working
        // one (audit 2026-10-03, OA-7).
        var pcap = error.GetType().Name.Contains("Pcap", StringComparison.OrdinalIgnoreCase)
            || error.Message.Contains("pcap", StringComparison.OrdinalIgnoreCase);

        return new CollectorException(
            pcap ? ErrorCodes.NpcapMissing : ErrorCodes.Internal,
            pcap
                ? CollectorTexts.CaptureStartNpcapOpenFailed()
                : CollectorTexts.CaptureStartMonitorFailed(),
            new Dictionary<string, object?> { ["monitor"] = "START_FAILED" },
            inner: error);
    }

    /// <inheritdoc />
    public void Dispose()
    {
        lock (_lifecycleGate)
        {
            if (_disposed) return;
            StopCore();
            _disposed = true;
        }
    }

    /// <summary>
    /// Forwards Machina's <see cref="Trace"/> output to a callback. Machina reports failures
    /// on its own threads this way rather than by throwing, so this is the only way to notice
    /// a monitor that died after a successful start.
    /// </summary>
    private sealed class MachinaTraceListener : TraceListener
    {
        private readonly Action<string> _onLine;
        private long _count;

        public MachinaTraceListener(Action<string> onLine) => _onLine = onLine;

        public long Count => Interlocked.Read(ref _count);

        public override void Write(string? message) => Forward(message);

        public override void WriteLine(string? message) => Forward(message);

        private void Forward(string? message)
        {
            if (string.IsNullOrWhiteSpace(message))
            {
                return;
            }

            // Only Machina's own components are of interest; anything else on the process's
            // trace listeners belongs to somebody else.
            if (!message.Contains("Machina", StringComparison.OrdinalIgnoreCase)
                && !message.Contains("FFXIV", StringComparison.OrdinalIgnoreCase)
                && !message.Contains("Oodle", StringComparison.OrdinalIgnoreCase)
                && !message.Contains("PCap", StringComparison.OrdinalIgnoreCase))
            {
                return;
            }

            Interlocked.Increment(ref _count);
            try
            {
                _onLine(message);
            }
            catch (Exception ex) when (ExceptionFilter.Recoverable(ex))
            {
                // A diagnostic path must never be able to break the thread it observes.
            }
        }
    }
}
