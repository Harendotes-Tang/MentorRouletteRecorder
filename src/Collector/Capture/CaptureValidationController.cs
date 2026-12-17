using System.Diagnostics;
using System.Text;
using System.Text.Json.Nodes;
using System.Threading.Channels;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Protocol.Decoded;

namespace MentorRecorder.Collector.Capture;

/// <summary>验证依赖；测试替换探测和源，不接触真实游戏或网卡。</summary>
public sealed record CaptureValidationServices
{
    public CaptureTraceServices Trace { get; init; } = new();
    public TimeSpan PollInterval { get; init; } = TimeSpan.FromMilliseconds(250);
    public Func<GameProcessDetection>? LocateGame { get; init; }
    /// <summary>Rebinds only a fresh client after this validation explicitly requested a restart.</summary>
    public Func<GameProcessDetection, GameProcessDetection>? LocateRestartedGame { get; init; }
    public string? RememberedAdapterId { get; init; }
    public Func<TimeSpan>? Elapsed { get; init; }

    /// <summary>
    /// Wall-clock cap on one GUI validation session. Zero or less means no cap.
    ///
    /// docs/privacy-boundary.md requires a hard duration limit: without one, a user who pressed
    /// 开始验证 and then forgot would keep an opcode-level forensic file growing until the line
    /// cap or the machine stopped them (review finding H-1a).
    /// </summary>
    public TimeSpan MaxSessionDuration { get; init; } = TimeSpan.FromHours(2);

    /// <summary>
    /// How long the queue drain, the marker drain and Dispose may each block during teardown.
    ///
    /// Never infinite: a full disk or a trace file locked by an antivirus scanner would keep
    /// <c>CollectorHost.Dispose</c> from ever returning, so the Collector would not exit and
    /// the named pipe would not be released (review finding M-14).
    /// </summary>
    public TimeSpan ShutdownTimeout { get; init; } = TimeSpan.FromSeconds(10);

    /// <summary>
    /// How often a source that could not be released when its session ended is tried again. The
    /// session keeps the capture lease until then, and with it every automatic recording
    /// (audit 2026-10-20, A2-2).
    /// </summary>
    public TimeSpan ReleaseRetryInterval { get; init; } = TimeSpan.FromSeconds(5);

    /// <summary>Newest trace sessions kept on disk.</summary>
    public int RetainedTraces { get; init; } = DefaultRetainedTraces;

    /// <summary>Days a trace session is kept regardless of count.</summary>
    public int TraceRetentionDays { get; init; } = DefaultTraceRetentionDays;

    /// <summary>Newest trace sessions kept when nothing else is configured.</summary>
    public const int DefaultRetainedTraces = 10;

    /// <summary>Days a trace session is kept when nothing else is configured.</summary>
    public const int DefaultTraceRetentionDays = 7;
}

/// <summary>
/// 主机持有的被动验证会话。单个后台工作流拥有源、队列和文件，IPC 只读取状态或发出停止请求。
/// 等待阶段也持有互斥租约；停止、完全排空、关闭文件和写入摘要哈希后才归还租约。
/// 验证消息只交给脱敏 trace sink，绝不进入正式解析器或数据库。
/// </summary>
public sealed partial class CaptureValidationController : IDisposable
{
    public const int MarkerQueueCapacity = 256;
    private readonly object _gate = new();
    private readonly CaptureValidationServices _services;
    private readonly CaptureOwnership _ownership;
    private readonly string _directory;
    private readonly string _oodleTempManifest;
    private readonly string _identityKeyPath;
    private Session? _session;
    private CaptureValidationFailure? _lastFailure;
    private bool _disposed;
    private int _retentionRefusalLogged;
    private string _state = "IDLE", _reason = "IDLE";
    private UserText _message = CollectorTexts.CaptureValidationIdle();

    public CaptureValidationController(string databasePath, CaptureOwnership ownership, CaptureValidationServices? services = null)
    {
        _directory = Path.Combine(Path.GetDirectoryName(Path.GetFullPath(databasePath))!, "traces");
        // The copies of the game executable a validation makes are registered in the same
        // manifest as the capture's, so a Collector killed mid-validation has them removed at
        // the next start (audit 2026-10-03, OB-6).
        _oodleTempManifest = Storage.DatabasePaths.ResolveOodleTempManifest(databasePath);
        _identityKeyPath = Storage.DatabasePaths.ResolveIdentityProbeKey(databasePath);
        _ownership = ownership;
        _services = services ?? new();
        if (_services.PollInterval <= TimeSpan.Zero) throw new ArgumentOutOfRangeException(nameof(services));
        SweepTraces();
    }

    /// <summary>Directory the forensic traces of this database live in.</summary>
    public string TraceDirectory => _directory;

    /// <summary>
    /// Deletes trace sessions beyond the retention policy: keeps the newest
    /// <see cref="CaptureValidationServices.RetainedTraces"/> and nothing older than
    /// <see cref="CaptureValidationServices.TraceRetentionDays"/> days.
    ///
    /// Called at startup and after every session; three documents describe traces as 用完即弃
    /// (review finding H-1b, spec gap P1-21). Only whole session directories written by this
    /// service are touched: they are named &lt;timestamp&gt;-&lt;guid&gt; and contain nothing
    /// the user put there. Elevated, the folder is listed and each session deleted through
    /// <see cref="Storage.DataRootFile"/>: a <c>traces</c> folder, session or file that is a link is
    /// refused, never followed (docs/privacy-boundary.md §4.4), and the sessions are written the same way.
    /// </summary>
    public void SweepTraces()
    {
        var keep = Math.Max(0, _services.RetainedTraces);
        var cutoff = _services.Trace.Clock.UtcNow.AddDays(-Math.Max(0, _services.TraceRetentionDays));

        try
        {
            if (!System.IO.Directory.Exists(_directory)) return;
            var sessions = Storage.DataRootFile.GetDirectories(_directory)
                .Where(path => SessionDirectoryPattern().IsMatch(Path.GetFileName(path)))
                .OrderByDescending(path => Path.GetFileName(path), StringComparer.Ordinal)
                .ToArray();

            for (var index = 0; index < sessions.Length; index++)
            {
                var name = Path.GetFileName(sessions[index]);
                var aged = DateTimeOffset.TryParseExact(
                    name[..15], "yyyyMMdd'T'HHmmss", System.Globalization.CultureInfo.InvariantCulture,
                    System.Globalization.DateTimeStyles.AssumeUniversal |
                    System.Globalization.DateTimeStyles.AdjustToUniversal, out var written) &&
                    written < cutoff;
                if (index < keep && !aged) continue;
                try { Storage.DataRootFile.DeleteDirectory(sessions[index], recursive: true); }
                catch (Storage.UnsafeDataPathException ex)
                {
                    // Elevated, a session holding a link stays, and would stay at every sweep: said once, not in
                    // silence (review 2026-12-16, CR S3, as for the speech cache).
                    if (Interlocked.Exchange(ref _retentionRefusalLogged, 1) == 0)
                        _services.Trace.Logger.WriteError("capture", "trace_retention_refused", ex);
                }
                catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
                {
                    // A file still open, or a permission we do not have. Retention is
                    // best-effort; the next sweep tries again.
                }
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            _services.Trace.Logger.WriteError("capture", "trace_retention_failed", ex);
        }
    }

    [System.Text.RegularExpressions.GeneratedRegex(
        @"^[0-9]{8}T[0-9]{6}[0-9]{3}-[0-9a-fA-F-]{36}$")]
    private static partial System.Text.RegularExpressions.Regex SessionDirectoryPattern();

    internal CaptureValidationFailure? LastFailure
    {
        get { lock (_gate) return _lastFailure; }
    }

    public JsonObject Snapshot()
    {
        lock (_gate)
        {
            var s = _session;
            var measured = s is not null && (s.RecordingStarted || s.ErrorCode is not null);
            return new JsonObject
            {
                ["state"] = _state, ["active"] = Active, ["reason"] = _reason,
                ["message"] = _message.Chinese, ["message_ref"] = _message.ToJson(),
                ["session_id"] = s?.Id,
                ["started_at_utc"] = measured && s?.Started is { } start ? UtcTimestamp.ToText(start) : null,
                ["ended_at_utc"] = s?.Ended is { } end ? UtcTimestamp.ToText(end) : null,
                ["message_count"] = measured ? s?.Sink?.MessageCount : null, ["marker_count"] = measured ? s?.Sink?.MarkerCount : null,
                ["decode_error_count"] = measured ? s?.Sink?.DecodeErrorCount : null, ["queue_dropped"] = measured ? s?.Dropped ?? s?.Queue?.LostCount : null,
                ["truncated"] = s?.Sink?.Truncated ?? false, ["trace_path"] = measured ? s?.Path : null,
                ["sha256_path"] = s?.Digest is not null ? s.Path + CaptureTraceDigest.SidecarExtension : null,
                ["sha256"] = s?.Digest, ["error_code"] = s?.ErrorCode,
                // The guided identity round: whether this session measures it, and its verdict so far.
                ["identity_probe"] = s?.IdentityProbe ?? false,
                ["identity_result"] = s is { IdentityProbe: true }
                    ? s.Sink?.IdentityResult ?? CaptureIdentityProbe.ResultIncomplete : null,
                ["identity_steps"] = s is { IdentityProbe: true } ? IdentitySteps(s.Sink?.IdentitySteps) : null,
            };
        }
    }

    /// <summary>Which steps were confirmed and whether each named anyone; never an id.</summary>
    private static JsonArray IdentitySteps(IReadOnlyList<(string Marker, bool Named)>? steps)
    {
        var rows = new JsonArray();
        foreach (var (marker, named) in steps ?? Array.Empty<(string, bool)>())
            rows.Add(new JsonObject { ["marker"] = marker, ["named"] = named });
        return rows;
    }

    private bool Active => _state is "WAITING" or "RECORDING" or "STOPPING";

    /// <param name="adapterId">Adapter to observe, or null for the remembered or recommended one.</param>
    /// <param name="identityProbe">
    /// Also write the keyed identity lines of <see cref="CaptureIdentityProbe"/> and judge the
    /// guided identity round. Such a session is not a template observation.
    /// </param>
    public JsonObject Start(string? adapterId = null, bool identityProbe = false)
    {
        if (adapterId is not null && (string.IsNullOrWhiteSpace(adapterId) || adapterId.Length > 400))
            throw CollectorException.BadRequest(CollectorTexts.CaptureValidationAdapterIdInvalid(), "payload.adapter_id");
        lock (_gate)
        {
            ObjectDisposedException.ThrowIf(_disposed, this);
            if (Active) throw CollectorException.BadRequest(CollectorTexts.CaptureValidationStillRunning());
            var lease = _ownership.Acquire();
            try
            {
                var npcap = _services.Trace.Npcap.Detect();
                if (!npcap.Usable) throw new CollectorException(ErrorCodes.NpcapMissing, CollectorTexts.CaptureValidationNpcapUnavailable());
                var session = new Session(adapterId ?? _services.RememberedAdapterId,
                    adapterWasExplicit: adapterId is not null, lease, npcap) { IdentityProbe = identityProbe };
                _session = session;
                SetState("WAITING", "WAITING_GAME", CollectorTexts.CaptureValidationWaitingGame());
                var snapshot = Snapshot();
                session.Work = Task.Run(() => RunAsync(session));
                return snapshot;
            }
            catch { lease.Dispose(); throw; }
        }
    }

    public JsonObject Stop()
    {
        lock (_gate)
        {
            if (Active)
            {
                SetState("STOPPING", "STOPPING", CollectorTexts.CaptureValidationStopping());
                _session!.Stop.Cancel();
            }
            return Snapshot();
        }
    }

    public JsonObject AddMarker(string marker)
    {
        // The allowlist is the sink's, not a fourth copy of it (review finding M-18).
        if (CaptureTraceMarkerText.Sanitize(marker) != marker)
            throw CollectorException.BadRequest(
                CollectorTexts.CaptureValidationMarkerInvalid(string.Join(" / ", CaptureTraceMarkerText.Allowed)),
                "payload.marker");
        lock (_gate)
        {
            if (_state != "RECORDING") throw CollectorException.BadRequest(CollectorTexts.CaptureValidationMarkerNotRecording());
            var s = _session!;
            // A step of the identity round belongs to an identity round only: in any other
            // session it would make the trace useless as a template observation.
            if (CaptureTraceMarkerText.IsIdentity(marker) && !s.IdentityProbe)
                throw CollectorException.BadRequest(
                    CollectorTexts.CaptureValidationMarkerInvalid(string.Join(" / ", CaptureTraceMarkerText.Events)),
                    "payload.marker");
            if (s.AcceptedMarkers >= CaptureTraceSink.MaxMarkers ||
                !s.Markers.Writer.TryWrite(new Marker(marker, _services.Trace.Clock.UtcNow, s.Elapsed!())))
                throw CollectorException.BadRequest(CollectorTexts.CaptureValidationMarkerQueueFull());
            s.AcceptedMarkers++;
            return Snapshot();
        }
    }

    private GameProcessDetection Locate() => _services.LocateGame?.Invoke() ?? _services.Trace.Game.Locate();

    /// <summary>
    /// Whether the client being recorded is still there. The host's locator already answers a
    /// failed process listing with its previous answer; the bare locator of the command-line path
    /// reads it as "not running", which ended a recording on one unanswered read. There the
    /// incarnation check is asked instead, which answers "still running" when it cannot tell
    /// (audit 2026-10-03, CS1-X1).
    /// </summary>
    /// <param name="game">The client the recording started on.</param>
    private bool StillRunning(GameProcessDetection game)
    {
        if (_services.LocateGame is null && game.ProcessId is int processId)
        {
            return _services.Trace.Game.IsRunning(processId, game.StartedAtUtc);
        }

        var current = Locate();
        return current.Running && current.ProcessId == game.ProcessId && current.StartedAtUtc == game.StartedAtUtc;
    }

    private GameProcessDetection LocateWaiting(Session session) =>
        session.RestartFrom is { } previous && _services.LocateRestartedGame is { } restart
            ? restart(previous) : Locate();

    private async Task RunAsync(Session s)
    {
        ICaptureSource? source = null;
        Observer? observer = null;
        TextWriter? writer = null;
        var trace = _services.Trace;
        // The cap is on the session, waiting included: a validation left waiting for a restart
        // that never comes holds the capture lease, and with it every automatic recording
        // (audit 2026-10-03, OA-8).
        var sessionWatch = Stopwatch.StartNew();
        var sessionElapsed = _services.Elapsed ?? (() => sessionWatch.Elapsed);
        var deadline = _services.MaxSessionDuration > TimeSpan.Zero
            ? sessionElapsed() + _services.MaxSessionDuration
            : (TimeSpan?)null;
        try
        {
            while (!s.Stop.IsCancellationRequested)
            {
                if (deadline is { } waitLimit && sessionElapsed() >= waitLimit)
                {
                    lock (_gate)
                    {
                        s.TimedOut = true;
                        if (Active) SetState("STOPPING", "STOPPING", CollectorTexts.CaptureValidationStoppingWaitTimeLimit());
                    }
                    break;
                }

                var game = LocateWaiting(s);
                var candidate = Candidate(s, game);
                if (candidate is null)
                {
                    await Task.Delay(_services.PollInterval, s.Stop.Token).ConfigureAwait(false);
                    continue;
                }
                // Recheck the complete identity and TCP table immediately before source creation/start.
                var checkedGame = LocateWaiting(s);
                var checkedCandidate = Candidate(s, checkedGame);
                var adapter = candidate.Adapter;
                if (checkedCandidate is null || checkedGame.ProcessId != game.ProcessId ||
                    checkedGame.StartedAtUtc != game.StartedAtUtc || checkedGame.ExecutablePath != game.ExecutablePath ||
                    checkedGame.GameBuild != game.GameBuild || checkedGame.Region != game.Region ||
                    checkedCandidate.Adapter.Id != adapter.Id || !Equals(checkedCandidate.Adapter.BindAddress, adapter.BindAddress) ||
                    !SamePaths(candidate.Plan, checkedCandidate.Plan))
                {
                    await Task.Delay(_services.PollInterval, s.Stop.Token).ConfigureAwait(false);
                    continue;
                }
                s.Stop.Token.ThrowIfCancellationRequested();
                lock (_gate) s.Stage = CaptureValidationStage.Starting;
                // One clock for the messages the source stamps and the markers the sink writes,
                // started before either (audit 2026-11-20, A2b-1).
                var elapsed = Stopwatch.StartNew();
                s.Elapsed = _services.Elapsed ?? (() => elapsed.Elapsed);
                try
                {
                    source = trace.CreateSource(_oodleTempManifest, s.Elapsed);
                }
                catch (Exception ex)
                {
                    Fault(s, ex, category: CaptureFailureCategory.MonitorStart);
                    break;
                }
                s.Stop.Token.ThrowIfCancellationRequested();
                // Before the trace file exists: a probe that cannot digest fails the session
                // without leaving an empty trace behind.
                CaptureIdentityProbe? identityProbe = null;
                if (s.IdentityProbe)
                {
                    try
                    {
                        identityProbe = new CaptureIdentityProbe(IdentityProbeKey.LoadOrCreate(_identityKeyPath));
                    }
                    catch (Exception ex) when (ex is IOException or InvalidDataException or UnauthorizedAccessException
                                                   or ArgumentException or NotSupportedException
                                                   or System.Security.Cryptography.CryptographicException
                                                   or PlatformNotSupportedException)
                    {
                        // Said in its own words: nothing was recorded, and only a file that is
                        // there and is not a key is one the player may delete.
                        lock (_gate) s.FailureText = ex is InvalidDataException
                            ? CollectorTexts.CaptureValidationFailedIdentityKeyInvalid()
                            : CollectorTexts.CaptureValidationFailedIdentityKeyUnreadable();
                        Fault(s, ex, category: CaptureFailureCategory.IdentityKey);
                        break;
                    }
                }

                // Named in the invariant calendar, the one SweepTraces ages it in: under an Umm
                // al-Qura or Persian calendar the session read as centuries old and was deleted
                // as soon as it was saved; under the Thai one it never aged (audit 2026-11-03, A2-2).
                var path = Path.Combine(_directory, trace.Clock.UtcNow.ToString(
                    "yyyyMMddTHHmmssfff", System.Globalization.CultureInfo.InvariantCulture) + "-" + s.Id, "trace.jsonl");
                Storage.DataRootFile.CreateDirectory(Path.GetDirectoryName(path)!);
                lock (_gate) s.Path = path;
                writer = trace.TraceWriterFactory?.Invoke(path) ?? new StreamWriter(
                    Storage.DataRootFile.Open(path, FileMode.CreateNew, FileAccess.Write, FileShare.Read), new UTF8Encoding(false));
                var sink = new CaptureTraceSink(writer, trace.Clock, s.Elapsed, identityProbe: identityProbe);
                lock (_gate) { s.Sink = sink; s.Started = UtcTimestamp.Truncate(trace.Clock.UtcNow); }
                sink.WriteHeader(new CaptureTraceHeader(s.Started.Value, s.Npcap.Version, game.GameBuild,
                    game.Region, SanitizedDiagnosticsReport.Fingerprint(adapter.Id), trace.CollectorVersion,
                    OodleMode.FfxivTcp, source.Kind != CaptureTraceRunner.LiveSourceKind,
                    checkedCandidate.PreexistingConnections, checkedCandidate.LaunchedJustNow));
                s.MarkerWork = Task.Run(() => WriteMarkersAsync(s));
                var queue = new DecodedMessageQueue(sink, onSinkError: ex => Fault(s, ex, writeFailed: true));
                lock (_gate) s.Queue = queue;
                s.Stop.Token.ThrowIfCancellationRequested();
                observer = new Observer(queue, sink, (category, ex) => Fault(s, ex, category: category));
                try { source.Start(new CaptureStartOptions(s.Id, game.ProcessId!.Value, adapter.BindAddress, adapter.Id,
                    OodleMode.FfxivTcp, null, game.ExecutablePath, game.Region, game.GameBuild,
                    AllowCandidateOodleSignature: true)
                {
                    PathPlan = checkedCandidate.Plan, GameStartedAtUtc = game.StartedAtUtc,
                }, observer); }
                catch (Exception ex)
                {
                    Fault(s, ex, category: ex is CollectorException { Code: ErrorCodes.NpcapMissing }
                        ? CaptureFailureCategory.PcapOpen
                        : ElevatedOodleGate.RefusedExecutable(ex)
                            ? CaptureFailureCategory.ElevatedExecutableUnrecognised
                            : ElevatedOodleGate.CouldNotReadExecutable(ex)
                                ? CaptureFailureCategory.ElevatedExecutableUnreadable
                                : ElevatedOodleGate.RefusedFolder(ex)
                                    ? CaptureFailureCategory.ElevatedFolderUnsafe
                                    : CaptureFailureCategory.MonitorStart);
                }
                lock (_gate)
                {
                    if (!s.Stop.IsCancellationRequested)
                    {
                        s.RecordingStarted = true;
                        s.Stage = CaptureValidationStage.Recording;
                        SetState("RECORDING", "RECORDING", CollectorTexts.CaptureValidationRecording());
                    }
                }
                while (!s.Stop.IsCancellationRequested)
                {
                    await Task.Delay(_services.PollInterval, s.Stop.Token).ConfigureAwait(false);
                    if (deadline is { } limit && sessionElapsed() >= limit)
                    {
                        // The documented hard duration cap. Reaching it is a normal end, not a
                        // failure: the file written so far stays and stays citable.
                        lock (_gate) if (Active) SetState(
                            "STOPPING", "STOPPING", CollectorTexts.CaptureValidationStoppingTimeLimit());
                        break;
                    }

                    if (!StillRunning(game)) break;
                }
                break;
            }
        }
        catch (OperationCanceledException) when (s.Stop.IsCancellationRequested) { }
        catch (Exception ex) { Fault(s, ex, writeFailed: true, category: CaptureFailureCategory.ValidationFault); }
        finally
        {
            lock (_gate)
            {
                s.Stage = CaptureValidationStage.Finalizing;
                SetState("STOPPING", "STOPPING", CollectorTexts.CaptureValidationStopping());
            }
            // Each cleanup is attempted even if the previous operation failed. Hashing can only
            // run after source disposal, full queue drain and successful writer close.
            Cleanup(() => source?.Stop(), s);
            var released = Cleanup(() => source?.Dispose(), s);
            observer?.Close();
            // Bounded, not infinite: a blocked write must cost a truncated trace, never a
            // Collector that cannot exit (review finding M-14).
            if (s.Queue is { } draining && !draining.Complete(_services.ShutdownTimeout))
            {
                Fault(s, new TimeoutException("取证写入尚未退出，保留会话与文件等待收尾。"), writeFailed: true);
                // This continuation owns the writer and lease while a disk call is blocked.
                // Stop/Dispose remain bounded; neither may expose or reuse these resources.
                await draining.Completion.ConfigureAwait(false);
            }
            s.Markers.Writer.TryComplete();
            if (s.MarkerWork is not null)
            {
                if (await Task.WhenAny(s.MarkerWork, Task.Delay(_services.ShutdownTimeout)) != s.MarkerWork)
                    Fault(s, new TimeoutException("取证标记写入尚未退出，保留文件等待收尾。"), writeFailed: true);
                await s.MarkerWork.ConfigureAwait(false);
            }
            lock (_gate) s.Dropped = s.Queue?.LostCount;
            Cleanup(() => s.Sink?.WriteSummary(s.Dropped ?? 0), s);
            Cleanup(() => s.Queue?.Dispose(), s);
            Cleanup(() => writer?.Dispose(), s);
            if (!s.RecordingStarted && s.ErrorCode is null && s.Path is { } cancelledPath)
            {
                // The service exclusively created this unique directory. Cancellation before
                // startup succeeds removes only its own uncommitted trace, never user input.
                if (Cleanup(() =>
                    {
                        Storage.DataRootFile.Delete(cancelledPath);
                        Storage.DataRootFile.DeleteDirectory(Path.GetDirectoryName(cancelledPath)!);
                    }, s))
                    lock (_gate) { s.Path = null; s.Sink = null; s.Queue = null; s.Dropped = null; s.Started = null; }
            }
            if (writer is not null && s.Path is not null && !s.WriteFailed)
                Cleanup(() => { var digest = CaptureTraceDigest.WriteSidecar(s.Path); lock (_gate) s.Digest = digest; }, s);
            lock (_gate)
            {
                s.Ended = UtcTimestamp.Truncate(trace.Clock.UtcNow);
                s.Finalized = true;
                if (released) s.Lease.Dispose();
                else
                {
                    s.RetainedSource = source;
                    CaptureOwnership.MarkReleasing(s.Lease);
                }
                s.Stop.Dispose();
                if (s.ErrorCode is not null) SetState("FAILED", "FAILED", s.FailureText ?? CollectorTexts.CaptureValidationFailed());
                else if (s.Path is null) SetState("COMPLETED", "CANCELLED", s.TimedOut
                    ? CollectorTexts.CaptureValidationCancelledTimeLimit()
                    : CollectorTexts.CaptureValidationCancelled());
                else SetState("COMPLETED", "COMPLETED", CollectorTexts.CaptureValidationCompleted());
            }

            // Retention runs after the session is finalized, so this session's own directory
            // is already complete and counted.
            SweepTraces();
            if (!released) await RetryReleaseAsync(s).ConfigureAwait(false);
        }
    }

    /// <summary>
    /// Tries again to release a source that could not be released when its session ended, and
    /// gives the capture lease back once it is. Only shutdown used to try again, so automatic
    /// recording stayed blocked until the Collector exited (audit 2026-10-20, A2-2). The wait
    /// doubles from <see cref="CaptureValidationServices.ReleaseRetryInterval"/> up to the formal
    /// capture's longest fault back-off; it ends on Dispose, which makes the last attempt itself.
    /// </summary>
    /// <param name="s">The finalized session holding the source and the lease.</param>
    private async Task RetryReleaseAsync(Session s)
    {
        var wait = _services.ReleaseRetryInterval;
        while (true)
        {
            var waited = Stopwatch.StartNew();
            while (waited.Elapsed < wait)
            {
                await Task.Delay(_services.PollInterval).ConfigureAwait(false);
                lock (_gate) if (_disposed) return;
            }

            ICaptureSource? retained;
            lock (_gate)
            {
                if (_disposed) return;
                retained = s.RetainedSource;
            }

            if (retained is null) return;
            try
            {
                try { retained.Stop(); } finally { retained.Dispose(); }
            }
            catch (Exception ex)
            {
                _services.Trace.Logger.WriteError("capture", "validation_release_failed", ex);
                wait = TimeSpan.FromMilliseconds(Math.Min(wait.TotalMilliseconds * 2, CaptureController.MaxFaultBackoffMs));
                continue;
            }

            lock (_gate)
            {
                s.RetainedSource = null;
                s.Lease.Dispose();
            }

            return;
        }
    }

    private CaptureCandidate? Candidate(Session s, GameProcessDetection game)
    {
        // Whether or not another client is listed to choose from: with none listed no choice is
        // asked for, and the wait is still for the restart this validation requested.
        if (!game.Running && game.SelectionReason == "EXITED" && s.RestartFrom is not null)
            return Wait("WAITING_RESTART", CollectorTexts.CaptureValidationWaitingRestartSelected());
        if (game.SelectionRequired) return Wait("WAITING_GAME", CollectorTexts.CaptureValidationWaitingSelection());
        if (!game.Running || game.ProcessId is not > 0) return Wait("WAITING_GAME", CollectorTexts.CaptureValidationWaitingGame());
        if (string.IsNullOrWhiteSpace(game.ExecutablePath) || string.IsNullOrWhiteSpace(game.GameBuild))
            return Wait("WAITING_IDENTITY", CollectorTexts.CaptureValidationWaitingIdentity());
        if (game.Region == Region.Unknown)
            // Not the same thing as "still initialising": the path was read and simply does
            // not say which service region it is. Waiting will never fix that, so the message
            // must not suggest it will (review finding H-9). A path that does name a region, set
            // aside because a manual choice made for another installation contradicts it, is said
            // as such (re-review 2026-11-03, RV1-5).
            return Wait("WAITING_REGION", game.Warnings.Any(warning =>
                    warning.Key == CollectorTexts.CaptureGameRegionOverrideMismatch().Key)
                ? CollectorTexts.CaptureValidationWaitingRegionMismatch()
                : CollectorTexts.CaptureValidationWaitingRegion());
        var adapters = _services.Trace.Adapters.List(game.ProcessId, s.AdapterId);
        var selected = s.AdapterId is not null ? AdapterEnumerator.Find(adapters, s.AdapterId) :
            adapters.Where(a => a.Recommended).Take(2).ToArray() is { Length: 1 } recommended ? recommended[0] : null;
        if (selected is null || !CapturePathPlan.IsUsable(selected))
            // A card the player chose is never replaced by another, so this wait ends only if
            // that card comes up. Telling them to "choose a card" would send them in a circle
            // (2026-11-20: a tester waited four minutes on an unplugged Ethernet card).
            return Wait("WAITING_ADAPTER", s.AdapterWasExplicit
                ? CollectorTexts.CaptureValidationWaitingAdapterChosen()
                : CollectorTexts.CaptureValidationWaitingAdapter());
        var plan = CapturePathPlan.Create(adapters, selected, automatic: !s.AdapterWasExplicit);
        var identity = (game.ProcessId.Value, game.StartedAtUtc);
        if (s.BlockedClients.Contains(identity))
        {
            s.RestartFrom = game;
            return Wait("WAITING_RESTART", CollectorTexts.CaptureValidationWaitingRestartConnected());
        }
        var probe = _services.Trace.ProbeConnections(game.ProcessId.Value, selected, plan);
        // A client launched moments ago is not in the world yet, whatever it holds: web traffic, through
        // a proxy on this computer where the port rule cannot tell (audit 2026-12-06, A1-2). A tester who
        // starts the round with the game closed, as the page asks, is checked within that window.
        var launchedJustNow = GameTrafficConnections.LaunchedJustNow(game.StartedAtUtc, _services.Trace.Clock.UtcNow);
        var count = launchedJustNow ? 0 : probe.Count;
        // A count the tables can never give -- an IPv6 connection, a system table too large to read
        // whole -- is recorded as unknown, as the command-line trace does; only a failed query is
        // waited for, and it says so (audit 2026-11-03, A2-3).
        if ((count is null or < 0) && !probe.Unanswerable)
            return Wait("WAITING_CONNECTION_CHECK", CollectorTexts.CaptureValidationWaitingConnectionCheck());
        if (count > 0)
        {
            s.BlockedClients.Add(identity);
            s.RestartFrom = game;
            return Wait("WAITING_RESTART", CollectorTexts.CaptureValidationWaitingRestartConnected());
        }
        return new CaptureCandidate(selected, plan, count is null or < 0 ? null : count, launchedJustNow);
    }

    private static bool SamePaths(CapturePathPlan first, CapturePathPlan second) =>
        first.Automatic == second.Automatic && first.SamePaths(second);

    /// <param name="Adapter">Selected adapter.</param>
    /// <param name="Plan">Paths to capture.</param>
    /// <param name="PreexistingConnections">The game's connections at the check: 0, or null when the tables cannot tell.</param>
    /// <param name="LaunchedJustNow">The count is 0 by the fresh-launch rule, not measured.</param>
    private sealed record CaptureCandidate(CaptureAdapterView Adapter, CapturePathPlan Plan, int? PreexistingConnections,
        bool LaunchedJustNow);

    private async Task WriteMarkersAsync(Session s)
    {
        // No controller gate is held while waiting for the sink lock or disk. Closing the
        // channel drains every accepted item even when the session Stop token was cancelled.
        await foreach (var marker in s.Markers.Reader.ReadAllAsync().ConfigureAwait(false))
        {
            try
            {
                if (!s.Sink!.WriteMarker(marker.Text, marker.ReceivedAtUtc, marker.Elapsed))
                    throw new IOException("已接收标记未能写入取证文件。");
            }
            catch (Exception ex) { Fault(s, ex, writeFailed: true); }
        }
    }

    /// <param name="reason">The WAITING_* reason token.</param>
    /// <param name="message">The whole sentence, its "仅验证，不自动记录。" opening included.</param>
    private CaptureCandidate? Wait(string reason, UserText message)
    {
        lock (_gate) if (_state == "WAITING") SetState("WAITING", reason, message);
        return null;
    }

    /// <param name="s">Session the fault belongs to.</param>
    /// <param name="error">Underlying exception, for the local log only.</param>
    /// <param name="writeFailed">True when the trace file can no longer be trusted.</param>
    /// <param name="category">Safe reason supplied by the callback or operation that failed.</param>
    private void Fault(Session s, Exception? error, bool writeFailed = false, CaptureFailureCategory? category = null)
    {
        CaptureValidationFailure diagnosis;
        lock (_gate)
        {
            if (!ReferenceEquals(_session, s) || s.Finalized) return;
            diagnosis = new CaptureValidationFailure(
                category ?? (writeFailed ? CaptureFailureCategory.TraceWrite : CaptureFailureCategory.ValidationFault),
                s.Stage, UtcTimestamp.Truncate(_services.Trace.Clock.UtcNow));
            if (s.ErrorCode is null)
            {
                _lastFailure = diagnosis;
                // The first failure names the round; an earlier, more specific sentence stays.
                s.FailureText ??= diagnosis.Advice;
            }
            s.ErrorCode = ErrorCodes.Internal;
            s.WriteFailed |= writeFailed;
            SetState("STOPPING", "STOPPING", CollectorTexts.CaptureValidationStoppingAfterError());
            // Safe under the lock and on a monitor's own thread only because the round waits on the token through
            // Task.Delay alone, whose cancellation queues the round's continuation instead of running its cleanup inside
            // Cancel: run here, stopping the monitor would wait for this very thread (review 2026-12-16, M8).
            s.Stop.Cancel();
        }
        _services.Trace.Logger.Write(LogLevel.Error, "capture", "validation_failed", new Dictionary<string, object?>
        {
            ["category"] = diagnosis.Category.ToString(),
            ["stage"] = diagnosis.Stage.ToString(),
            ["error_type"] = error?.GetType().Name,
            // The sentences for these failures send the player to this log, so it has to say more
            // than the exception's type. Only the Collector's own file and key errors: a monitor's
            // wording may quote traffic and stays out (audit 2026-11-19, A2-3).
            ["error_message"] = error is not null && diagnosis.Category is CaptureFailureCategory.IdentityKey
                or CaptureFailureCategory.TraceWrite or CaptureFailureCategory.Cleanup
                ? RotatingFileLogger.Sanitize(error.Message)
                : null,
        });
    }

    private bool Cleanup(Action action, Session s)
    {
        try { action(); return true; }
        catch (Exception ex) { Fault(s, ex, writeFailed: true, category: CaptureFailureCategory.Cleanup); return false; }
    }

    private void SetState(string state, string reason, UserText message) { _state = state; _reason = reason; _message = message; }

    public void Dispose()
    {
        Task? work;
        lock (_gate)
        {
            if (_disposed) return;
            _disposed = true;
            Stop();
            work = _session?.Work;
        }
        // Bounded: a session stuck on a write must not keep the process alive for ever.
        work?.Wait(_services.ShutdownTimeout);
        if (_session?.RetainedSource is { } retained)
        {
            try
            {
                try { retained.Stop(); } finally { retained.Dispose(); }
                _session.RetainedSource = null;
                _session.Lease.Dispose();
            }
            catch (Exception ex) { _services.Trace.Logger.WriteError("capture", "validation_release_failed", ex); }
        }
    }

    private sealed class Session(string? adapterId, bool adapterWasExplicit, IDisposable lease, NpcapDetection npcap)
    {
        public readonly string Id = Guid.NewGuid().ToString("D");
        public readonly IDisposable Lease = lease;
        public readonly NpcapDetection Npcap = npcap;
        public readonly bool AdapterWasExplicit = adapterWasExplicit;
        public readonly CancellationTokenSource Stop = new();
        public readonly HashSet<(int ProcessId, DateTimeOffset? StartedAtUtc)> BlockedClients = new();
        public GameProcessDetection? RestartFrom;
        public readonly Channel<Marker> Markers = Channel.CreateBounded<Marker>(new BoundedChannelOptions(MarkerQueueCapacity)
        { FullMode = BoundedChannelFullMode.Wait, SingleReader = true, SingleWriter = false });
        public int AcceptedMarkers;
        public Func<TimeSpan>? Elapsed;
        public readonly string? AdapterId = adapterId;
        public string? Path, Digest, ErrorCode;
        public DateTimeOffset? Started, Ended;
        public CaptureTraceSink? Sink;
        public DecodedMessageQueue? Queue;
        public long? Dropped;
        public bool WriteFailed;
        public bool Finalized, RecordingStarted, TimedOut;
        public CaptureValidationStage Stage;
        public bool IdentityProbe { get; init; }
        /// <summary>Why the session failed, when there is a better sentence than the general one.</summary>
        public UserText? FailureText;
        public ICaptureSource? RetainedSource;
        public Task? Work, MarkerWork;
    }

    private sealed record Marker(string Text, DateTimeOffset ReceivedAtUtc, TimeSpan Elapsed);

    private sealed class Observer(DecodedMessageQueue queue, CaptureTraceSink sink, Action<CaptureFailureCategory, Exception?> fault) : ICaptureSourceObserver
    {
        private readonly object _gate = new();
        private bool _closed;
        public void Close() { lock (_gate) _closed = true; }
        public void OnMessage(DecodedMessage message) { lock (_gate) if (!_closed) queue.Offer(message); }
        public void OnDecodeError() { lock (_gate) if (!_closed) sink.CountDecodeError(); }
        public void OnFault(string reason, Exception? error) => ReportFault(CaptureFailureCategory.MonitorFault, error);
        public void OnFault(UserText reason, Exception? error) => ReportFault(reason.Key switch
        {
            "capture.fault.npcap_read" => CaptureFailureCategory.NpcapRead,
            "capture.fault.ownership_decode" => CaptureFailureCategory.OwnershipDecode,
            "capture.fault.connection_table_full" or "capture.fault.raw_buffer_full" => CaptureFailureCategory.IngressCapacity,
            _ => CaptureFailureCategory.MonitorFault,
        }, error);
        void ICaptureSourceObserver.OnMonitorFault(CaptureFailureCategory category, UserText message) =>
            ReportFault(category, null);

        private void ReportFault(CaptureFailureCategory category, Exception? error)
        {
            lock (_gate) if (_closed) return;
            // Fault takes the controller gate; never hold the observer gate across it.
            fault(category, error);
        }
    }
}
