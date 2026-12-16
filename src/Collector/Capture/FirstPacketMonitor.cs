using System.Buffers.Binary;
using Machina.FFXIV.Oodle;
using Machina.Infrastructure;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Protocol.Decoded;

namespace MentorRecorder.Collector.Capture;

/// <summary>
/// Prepare starts native reads before Oodle work; Start enables ownership polling/decoding.
/// Stop joins both owned workers and retains resources on timeout, permitting safe retry.
/// </summary>
internal sealed class FirstPacketMonitor : IMachinaMonitor
{
    private readonly INpcapPacketReader _reader;
    private readonly FirstPacketBuffer _buffer;
    private readonly Func<CaptureInterfaceBinding, bool> _carriedGame;
    private readonly string _captureSessionId;
    private readonly Func<IReadOnlyCollection<TCPConnection>> _connections;
    private readonly Func<IReadOnlyCollection<ushort>> _listeningPorts;
    private IReadOnlyCollection<ushort> _listening = Array.Empty<ushort>();
    private long _listeningReadAt = -1;
    private readonly HashSet<(uint, ushort, uint, ushort)> _listedConnections = new();

    /// <summary>The connections the previous tick handed to the buffer; never held back (see <see cref="GameTraffic"/>).</summary>
    private readonly HashSet<(uint, ushort, uint, ushort)> _passedOn = new();
    private readonly Action _initialize;
    private readonly CancellationTokenSource _cancel = new();
    private readonly ManualResetEventSlim _readerReady = new();
    private Action<UserText, Exception?>? _fault;
    private Action<DecodedTcpStream, long, byte[], bool>? _message;
    private Action? _connectionClosed;
    private Action<string, bool>? _directionDamaged;

    /// <summary>
    /// Connections that produced at least one decoded message.
    ///
    /// A connection ending is evidence about a run only if it was carrying the run: before
    /// login the client opens and closes lobby connections constantly, and reporting those
    /// would turn every ordinary login into a lost connection (review finding H-6). Bounded by
    /// <see cref="MaxTrackedConnections"/> so churn cannot grow the set without limit.
    /// </summary>
    private readonly HashSet<long> _delivered = new();

    /// <summary>Upper bound on connections remembered as having delivered messages.</summary>
    internal const int MaxTrackedConnections = 256;

    /// <summary>
    /// Consecutive unreadable connection tables tolerated before the capture faults: about a
    /// second at the decode cadence, the same span a decoding stream must stay unlisted before
    /// it counts as ended.
    /// </summary>
    internal const int MaxFailedConnectionReadings = 20;

    /// <summary>
    /// How often the game's listening ports are read again. Servers inside the client start with
    /// it or with a plugin, so once a second is plenty, and it keeps a second system-table read
    /// out of the 50 ms decode cadence.
    /// </summary>
    internal const int ListeningPortsRefreshMs = 1000;

    /// <summary>Upper bound on the connections remembered between readings of the listening ports.</summary>
    internal const int MaxListedConnections = 4096;

    /// <summary>
    /// Failed readings in a row for which a newly listed connection is held back, about a second at
    /// the decode cadence; after that the last answer serves, so a table that never reads -- one too
    /// large to read whole -- cannot keep the game's own connections from being claimed.
    /// </summary>
    internal const int MaxHeldBackReadings = 20;
    private int _failedListeningReadings;
    private Thread? _readThread, _decodeThread;
    private int _faulted;
    private bool _disposed;
    private readonly TimeSpan _joinTimeout;
    private readonly OodleTempCopyCleaner _cleaner;
    private readonly RotatingFileLogger _logger;
    private IOodleNative? _ownedNative;

    /// <param name="fault">
    /// Told once when the capture fails, with the sentence for the player and the exception behind it, if any, for
    /// the local log (review 2026-12-14, item 9).
    /// </param>
    /// <param name="logger">Local log for what does not fault the capture; disabled when null.</param>
    internal FirstPacketMonitor(CaptureStartOptions options,
        Action<DecodedTcpStream, long, byte[], bool> message, Action<UserText, Exception?> fault,
        INpcapPacketReader? reader = null, Func<IReadOnlyCollection<TCPConnection>>? connections = null,
        Action? initialize = null, TimeSpan? joinTimeout = null, OodleTempCopyCleaner? cleaner = null,
        Action? connectionClosed = null, Action<string, bool>? directionDamaged = null,
        Func<IReadOnlyCollection<ushort>>? listeningPorts = null, RotatingFileLogger? logger = null)
    {
        _logger = logger ?? RotatingFileLogger.Disabled;
        _cleaner = cleaner ?? new OodleTempCopyCleaner();
        if (cleaner is null) _cleaner.Arm(options.GameExecutablePath);
        var plan = CapturePathPlan.FromOptions(options);
        _reader = reader ?? new MultiplexedNpcapPacketReader(options);
        _captureSessionId = options.CaptureSessionId;
        _message = message; _fault = fault; _connectionClosed = connectionClosed;
        _directionDamaged = directionDamaged;
        _joinTimeout = joinTimeout ?? TimeSpan.FromSeconds(5);
        var localIPs = plan.Bindings.SelectMany(binding => binding.LocalAddresses)
            .Where(CapturePathPlan.IsUsableAddress)
            .Select(ip => BinaryPrimitives.ReadUInt32LittleEndian(ip.GetAddressBytes())).Distinct().ToArray();
        _buffer = new(localIPs, checked((uint)options.ProcessId), stream =>
        {
            var connection = stream.Connection;
            var tupleKey = ConnectionKey.From(_captureSessionId, connection.LocalIP, connection.LocalPort,
                connection.RemoteIP, connection.RemotePort);
            var decodedStream = new DecodedTcpStream(StreamKey(stream), tupleKey);
            return new FirstPacketDecoder(connection, (_, epoch, bytes, inbound) =>
            {
                if (_cancel.IsCancellationRequested) return;
                // Remembered before the message is handed on, so a connection that ends in the
                // very next pump is still known to have produced something.
                if (_delivered.Count < MaxTrackedConnections) _delivered.Add(stream.Id);
                Volatile.Read(ref _message)?.Invoke(decodedStream, epoch, bytes, inbound);
            });
        }, ownedStreamEnded: OnOwnedStreamEnded, directionDamaged: OnDirectionDamaged,
            includeLoopback: plan.Bindings.Any(binding => binding.IsLoopback),
            // A decoder that throws costs its direction, not the capture (review 2026-12-16, M3); what it threw is
            // logged, as the fault it used to cause was.
            decoderFailed: error => _logger.WriteError("capture", "decoder_failed", error));
        // A path that carried the game is as essential as the selected one (re-review 2026-11-03, RV1-1).
        _carriedGame = _buffer.CarriedGame;
        if (_reader is MultiplexedNpcapPacketReader multiplexed) multiplexed.TreatAsRequired(_carriedGame);
        _connections = connections ?? (() =>
        {
            // Fresh list avoids Machina's per-tuple socket lifecycle and stale removed rows.
            var rows = new List<TCPConnection>();
            new ProcessTCPInfo { ProcessID = checked((uint)options.ProcessId) }
                .UpdateTCPIPConnections(rows);
            return rows;
        });
        // Ports the game's own servers listen on (GameTrafficConnections). Injected connections
        // are a test's whole world, so they come without the system's listening ports.
        _listeningPorts = listeningPorts ?? (connections is null
            ? () => SystemProcessConnectionTable.Instance.ListeningPorts(options.ProcessId)
            : () => Array.Empty<ushort>());
        _initialize = initialize ?? (() => _cleaner.TrackFactoryInitialization(() => OodleFactory.SetImplementation(
            options.Oodle == OodleMode.LibraryTcp ? OodleImplementation.LibraryTcp : OodleImplementation.FfxivTcp,
            options.Oodle == OodleMode.LibraryTcp ? options.OodleLibraryPath : options.GameExecutablePath),
            native => _ownedNative = native));
    }

    /// <inheritdoc />
    /// <remarks>
    /// Loss counts only on the paths that carried one of the game's connections this session: the
    /// loopback full of other programs' traffic, or an idle tunnel, losing packets says nothing
    /// about the game's stream, and must neither degrade the capture nor spoil its calibration
    /// evidence (audit 2026-11-03, A1-2).
    /// </remarks>
    public CaptureIngressCounters Ingress =>
        _buffer.Counters with { AdapterDropped = _reader.DroppedPacketsOn(_carriedGame) };

    public CaptureLoss Loss
    {
        get
        {
            var damaged = _buffer.DamagedGameDirections;
            return new(_reader.DroppedPacketsOn(_carriedGame), damaged);
        }
    }

    public CapturePathStatus PathStatus => _reader.PathStatus;

    /// <inheritdoc />
    /// <remarks>
    /// The addresses join the reassembler once the reader accepts the paths and before any of them
    /// opens, so the first handshake a new path delivers is already local. They stay when a path then
    /// does not open, or is not listed yet: no reader delivers that path's frames, while the game's
    /// connections over it still count among its connections and none of them as readable, as for a
    /// path that failed to open at startup.
    /// </remarks>
    public IReadOnlyList<CaptureInterfaceBinding>? ExtendPaths(IReadOnlyList<CaptureInterfaceBinding> added)
    {
        ArgumentNullException.ThrowIfNull(added);
        if (_disposed || _readThread is null || _cancel.IsCancellationRequested ||
            _reader is not MultiplexedNpcapPacketReader multiplexed)
            return null;
        return multiplexed.Extend(added, accepted => _buffer.AddLocalAddresses(
            accepted.SelectMany(binding => binding.LocalAddresses).Where(CapturePathPlan.IsUsableAddress)
                .Select(ip => BinaryPrimitives.ReadUInt32LittleEndian(ip.GetAddressBytes())).Distinct()));
    }

    public void Prepare()
    {
        ObjectDisposedException.ThrowIf(_disposed, this);
        if (_readThread is not null) throw new InvalidOperationException("监视器已准备。");
        _reader.Open();
        _readThread = new Thread(ReadLoop) { IsBackground = true, Name = "Npcap packet reader" };
        _readThread.Start();
        if (!_readerReady.Wait(_joinTimeout) || _cancel.IsCancellationRequested)
            throw new IOException("准备阶段网卡读取未能安全启动。");
    }

    public void Start()
    {
        if (_readThread is null || _decodeThread is not null || _cancel.IsCancellationRequested)
            throw new InvalidOperationException("监视器未准备或已停止。");
        _initialize();
        if (_cancel.IsCancellationRequested) throw new InvalidOperationException("准备阶段采集已失败。");
        _decodeThread = new Thread(DecodeLoop) { IsBackground = true, Name = "Owned TCP decoder" };
        _decodeThread.Start();
    }

    private void ReadLoop()
    {
        try
        {
            while (!_cancel.IsCancellationRequested)
            {
                var received = _reader.Read(_buffer.Offer);
                // Ageing is deliberately not enforced yet: FirstPacketBuffer.Expire does
                // nothing until the decode loop has started, because everything captured while
                // Oodle initializes is connection prefix, which waiting cannot recover. Tick
                // keeps the ageing clock running for the moment Pump does start
                // (review finding L-13).
                _buffer.Tick();
                _readerReady.Set();
                if (_buffer.Failure is { } failure) { Fault(failure); return; }
                if (!received) _cancel.Token.WaitHandle.WaitOne(5);
            }
        }
        catch (Exception error) { Fault(CollectorTexts.CaptureFaultNpcapRead(), error); }
        finally { _readerReady.Set(); }
    }

    private void DecodeLoop()
    {
        var failedReadings = 0;
        try
        {
            while (!_cancel.IsCancellationRequested)
            {
                IReadOnlyCollection<TCPConnection> owned;
                try
                {
                    // Web connections, connections the game's own servers accepted and unconnected
                    // sockets never carry its traffic; claimed, they would count as game connections
                    // before the player has logged in (2026-12-06). They are not decoded either: a
                    // connection left out here never reaches a decoder (audit 2026-12-06, A3-2).
                    owned = GameTraffic(_connections());
                    failedReadings = 0;
                }
                catch (Exception error) when (++failedReadings < MaxFailedConnectionReadings)
                {
                    // Machina 2.3.1.3 throws when GetExtendedTcpTable fails. One such reading
                    // says nothing about the game's connections, so this tick neither grants nor
                    // ends anything; faulting here ended the duty in flight and restarted the
                    // capture mid-connection (audit 2026-10-03, OA-3). The first of a run of
                    // failures is logged, so one that clears by itself still leaves its reason.
                    if (failedReadings == 1) _logger.WriteError("capture", "connection_table_read_failed", error);
                    _cancel.Token.WaitHandle.WaitOne(50);
                    continue;
                }
                _buffer.Pump(owned);
                if (_buffer.Failure is { } failure) { Fault(failure); return; }
                _cancel.Token.WaitHandle.WaitOne(50);
            }
        }
        // A consumer of the decoded messages that threw faults the capture with what it threw, as before the decoder's
        // own failures stopped doing so (review 2026-12-16, CR C1).
        catch (FirstPacketConsumerException error) { Fault(CollectorTexts.CaptureFaultOwnershipDecode(), error.InnerException); }
        catch (Exception error) { Fault(CollectorTexts.CaptureFaultOwnershipDecode(), error); }
    }

    /// <summary>
    /// Machina's rows of this tick that can carry the game's own traffic
    /// (<see cref="GameTrafficConnections.Only"/>), against the game's listening ports, which are read
    /// again every <see cref="ListeningPortsRefreshMs"/> and at once when Machina lists a connection
    /// this loop has not seen: a server a plugin starts can accept its first connection between two
    /// readings, and one pump that counts it as the game's keeps it counted for the session (review
    /// 2026-12-06). Machina's rows are read first, so the listener behind a listed connection is
    /// already in the table. A read that fails keeps the last answer: one unreadable table says
    /// nothing about which servers the game runs. The connections first listed on a tick whose
    /// reading failed are held back, though, and the table read again on the next tick, for up to
    /// <see cref="MaxHeldBackReadings"/> failures in a row: the last answer cannot know the server
    /// that may have accepted them (audit 2026-12-06, A3-1). Holding one back costs nothing, as the
    /// buffer keeps an unclaimed stream's prefix for far longer. A connection handed to the buffer
    /// at the previous tick is never held back, though it is listed as new again once the bounded
    /// list of seen connections is cleared: the buffer would count a decoding stream unclaimed for a
    /// second as ended (re-review 2026-12-06, RV-COL-2). Called only on the decode thread.
    /// </summary>
    /// <param name="rows">Machina's rows of this tick.</param>
    private IReadOnlyCollection<TCPConnection> GameTraffic(IReadOnlyCollection<TCPConnection> rows)
    {
        HashSet<(uint, ushort, uint, ushort)>? listedNow = null;
        foreach (var row in rows)
        {
            if (row.RemoteIP == 0 || row.RemotePort == 0) continue;
            // Forgetting everything only costs one more reading of the table.
            if (_listedConnections.Count >= MaxListedConnections) _listedConnections.Clear();
            if (_listedConnections.Add(Identify(row))) (listedNow ??= new()).Add(Identify(row));
        }

        var now = Environment.TickCount64;
        if (listedNow is null && _listeningReadAt >= 0 && now - _listeningReadAt < ListeningPortsRefreshMs)
            return PassOn(GameTrafficConnections.Only(rows, _listening));
        try
        {
            _listening = _listeningPorts();
            _failedListeningReadings = 0;
        }
        catch (Exception error) when (ExceptionFilter.Recoverable(error))
        {
            // A connection handed on at the previous tick is not new to the buffer, even when the list
            // above was just cleared: holding back a stream that is already decoding would leave it
            // unclaimed long enough to count as ended (re-review 2026-12-06, RV-COL-2).
            listedNow?.ExceptWith(_passedOn);
            if (listedNow is { Count: > 0 } && ++_failedListeningReadings < MaxHeldBackReadings)
            {
                // Listed again as new on the next tick, which reads the table again.
                HashSet<(uint, ushort, uint, ushort)> heldBack = listedNow;
                _listedConnections.ExceptWith(heldBack);
                return PassOn(GameTrafficConnections.Only(
                    rows.Where(row => !heldBack.Contains(Identify(row))).ToArray(), _listening));
            }
        }

        _listeningReadAt = now;
        return PassOn(GameTrafficConnections.Only(rows, _listening));
    }

    /// <summary>Remembers what this tick hands to the buffer, for the next tick's hold-back.</summary>
    /// <param name="owned">The connections handed to the buffer.</param>
    /// <returns><paramref name="owned"/>.</returns>
    private IReadOnlyCollection<TCPConnection> PassOn(IReadOnlyCollection<TCPConnection> owned)
    {
        _passedOn.Clear();
        foreach (var connection in owned) _passedOn.Add(Identify(connection));
        return owned;
    }

    private static (uint, ushort, uint, ushort) Identify(TCPConnection connection) =>
        (connection.LocalIP, connection.LocalPort, connection.RemoteIP, connection.RemotePort);

    /// <summary>
    /// One owned stream ended. Reported upwards only when it was the <em>last</em> connection
    /// still delivering decoded messages.
    ///
    /// The CN client keeps three decoded connections open at once -- lobby, zone and chat --
    /// and the chat server drops and reconnects on its own schedule, so "delivered something"
    /// alone would turn a cleared duty into a permanent DISCONNECTED record while the zone
    /// connection was never disturbed (review finding R-2). The game has stopped talking
    /// only when nothing is left, the reading docs/state-machine.md section 3.6 requires.
    /// </summary>
    /// <param name="stream">Stream the buffer was decoding.</param>
    private void OnOwnedStreamEnded(OwnedTcpStream stream)
    {
        if (_cancel.IsCancellationRequested || !_delivered.Remove(stream.Id)) return;
        if (_delivered.Count != 0) return;
        Volatile.Read(ref _connectionClosed)?.Invoke();
    }

    /// <summary>
    /// One direction of an owned stream was given up for good. Every one is reported, with its
    /// connection: whether the loss touches a run depends on what that connection carried, which
    /// only the parser knows (audit 2026-10-03, CS3a-X1).
    /// </summary>
    /// <param name="stream">Stream the buffer was decoding.</param>
    /// <param name="inbound">True when the server-to-client direction was given up.</param>
    private void OnDirectionDamaged(OwnedTcpStream stream, bool inbound)
    {
        if (_cancel.IsCancellationRequested) return;
        Volatile.Read(ref _directionDamaged)?.Invoke(StreamKey(stream), inbound);
    }

    private string StreamKey(OwnedTcpStream stream) => ConnectionKey.FromStream(_captureSessionId, stream.Id);

    /// <param name="reason">The sentence for the player.</param>
    /// <param name="error">What failed, for the local log; null for a failure the buffer named itself.</param>
    private void Fault(UserText reason, Exception? error = null)
    {
        _cancel.Cancel();
        _buffer.Fault(reason);
        if (Interlocked.Exchange(ref _faulted, 1) == 0) Volatile.Read(ref _fault)?.Invoke(reason, error);
    }

    public void Stop()
    {
        _cancel.Cancel();
        foreach (var thread in new[] { _readThread, _decodeThread })
            if (thread is not null && (thread == Thread.CurrentThread || !thread.Join(_joinTimeout)))
                throw new TimeoutException("采集线程尚未退出，保留原生与 Oodle 资源供重试停止。");
        _buffer.Stop();
    }

    public void DetachCallbacks()
    {
        Volatile.Write(ref _message, null);
        Volatile.Write(ref _fault, null);
        Volatile.Write(ref _connectionClosed, null);
        Volatile.Write(ref _directionDamaged, null);
    }
    public void Dispose()
    {
        if (_disposed) return;
        Stop();
        _reader.Dispose();
        if (_ownedNative is { } native)
        {
            _cleaner.ReleaseNative(native);
            _ownedNative = null;
        }
        _cleaner.Sweep();
        _cancel.Dispose();
        _readerReady.Dispose();
        _disposed = true;
    }
}
