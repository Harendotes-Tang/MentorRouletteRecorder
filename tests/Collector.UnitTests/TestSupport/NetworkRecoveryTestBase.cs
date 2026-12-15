using System.Net;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// What NetworkRecoveryTests and NetworkRecoveryCardTests share: a capture controller over declared host facts - adapters,
/// connection table, game processes - and monotonic clocks the test moves, with capture sources it can make fail.
/// </summary>
public abstract class NetworkRecoveryTestBase
{
    private protected static void AssertRecovering(CaptureDiagnosticsSnapshot snapshot, int attempts)
    {
        Assert.Equal(PathRecoveryState.Recovering, snapshot.PathRecovery.State);
        Assert.Equal(attempts, snapshot.PathRecovery.Attempts);
        Assert.Equal(CollectorTexts.CaptureHintPathRecovering(), snapshot.Hint);
        Assert.DoesNotContain(snapshot.Warnings, warning => warning.Chinese.Contains("重新登录", StringComparison.Ordinal));
    }

    private protected sealed class Fixture : IDisposable
    {
        internal const int FirstPid = 4321, SecondPid = 9876;
        internal const string SecondExecutable = @"D:\SdoA\Other\game\ffxiv_dx11.exe";
        private readonly TestDatabase _database = new();
        private long _now;
        internal readonly MutableAdapters Adapters = new();
        internal readonly CaptureOwnership Ownership = new();

        /// <summary>The game's own connections: what a logged-in client holds.</summary>
        internal readonly FakeProcessTcpTable Tcp = new();

        /// <summary>
        /// Web connections the client holds as well, at the title screen as much as in the world (2026-12-06):
        /// listed by the system table, never the game's own traffic.
        /// </summary>
        internal readonly WebConnections Web = new();
        internal readonly FakeGameProcessProvider Processes = new();
        internal readonly List<SourceDouble> Sources = new();
        internal readonly CaptureController Controller;
        internal Action? NetworkChanged;
        internal int SubscriptionCount, UnsubscriptionCount, FactoryAttempts, NewSourceOpenFailures;
        internal int? NewSourcePreexisting = 0;
        internal bool FactoryFails, NewSourceStartFails;
        internal Func<CaptureInterfaceBinding, INpcapPacketReader>? NativeReaders;
        internal readonly RecordingLifecycleListener Lifecycle = new();
        internal volatile RunState CurrentRunState = RunState.Idle;
        internal volatile bool ParkedQueue;
        internal SourceDouble Source => Sources[^1];
        internal CapturePathPlan Plan => Assert.IsType<CapturePathPlan>(Source.Inner.LastOptions!.PathPlan);
        internal CaptureDiagnosticsSnapshot Status => Controller.Snapshot();

        internal Fixture(bool subscriptionFails = false)
        {
            Adapters.Add("wifi", "192.0.2.10");
            Tcp.With(FirstPid, "192.0.2.10").With(SecondPid, "192.0.2.10");
            Processes.Add(GameProcessLocator.Dx11ProcessName, FirstPid, DateTimeOffset.UnixEpoch,
                DeclaredCapture.CnExecutable);
            var files = new FakeGameFileReader()
                .With(DeclaredCapture.CnVersionFile, DeclaredCapture.CnBuild)
                .With(@"D:\SdoA\Other\game\ffxivgame.ver", DeclaredCapture.CnBuild);
            Controller = new CaptureController(
                DeclaredCapture.Services(_database, _database.Settings(), Processes, Adapters,
                    new TableWithWebConnections(Tcp, Web), CreateSource, files) with
                {
                    // Keep diagnostics independent of the pausable discovery boundary.
                    NetworkPaths = new NetworkPathInspector(new FakeAdapterProvider(), new ScriptedConnections(
                        new ProcessNetworkConnectionQuery(NetworkQueryStatus.Success, Array.Empty<ProcessNetworkConnection>()))),
                    SubscribeNetworkChanges = callback =>
                    {
                        SubscriptionCount++;
                        if (subscriptionFails) throw new InvalidOperationException("synthetic subscription unavailable");
                        NetworkChanged = callback;
                        return new CallbackSubscription(() => UnsubscriptionCount++);
                    },
                    Ownership = Ownership,
                    Lifecycle = Lifecycle,
                    RunState = () => CurrentRunState,
                    RunUnderWay = () => ParkedQueue || CurrentRunState is RunState.MentorMatched or RunState.EnteredDuty,
                    Uptime = () => TimeSpan.FromMilliseconds(Interlocked.Read(ref _now)),
                    ProcessUptime = () => TimeSpan.FromMilliseconds(Interlocked.Read(ref _now)),
                });
        }

        private ICaptureSource CreateSource()
        {
            FactoryAttempts++;
            if (FactoryFails) throw new InvalidOperationException("synthetic source factory unavailable");
            var source = new SourceDouble { OpenFailures = NewSourceOpenFailures, NativeReaders = NativeReaders };
            source.Inner.PreexistingTcpConnections = NewSourcePreexisting;
            if (NewSourceStartFails) source.Inner.StartFailure = new CollectorException(
                ErrorCodes.Internal, "synthetic source start unavailable");
            Sources.Add(source);
            return source;
        }

        internal void Start(string? adapterId = null) => Controller.Start(adapterId);

        internal void Tick(long now)
        {
            Interlocked.Exchange(ref _now, now);
            Controller.Poll();
        }

        internal void Notify(long now)
        {
            Assert.IsType<Action>(NetworkChanged)();
            Tick(now);
        }

        internal void ExhaustSilentRecovery()
        {
            Source.Inner.IngressCounters = new CaptureIngressCounters(RawPackets: 900, UnconfirmedTuples: 4);
            Tick(61_000);
            Tick(76_000);
            Tick(106_000);
            Tick(166_000);
        }

        public void Dispose()
        {
            Adapters.Release();
            foreach (var source in Sources) source.ReleaseFails = false;
            Controller.Dispose();
            foreach (var source in Sources) source.Dispose();
            Adapters.Dispose();
            _database.Dispose();
        }
    }

    private protected sealed class SourceDouble : ICaptureSource
    {
        internal readonly FakeCaptureSource Inner = new() { PreexistingTcpConnections = 0 };
        internal bool ReleaseFails, PathStatusFails;
        internal int DisposeAttempts, OpenFailures;
        internal string[]? ClosedInterfaces;
        internal Action? BeforeStop;

        /// <summary>
        /// When set, Start opens the production multi-card reader over these synthetic native readers,
        /// and what it opens, falls back to or refuses is what the source reports.
        /// </summary>
        internal Func<CaptureInterfaceBinding, INpcapPacketReader>? NativeReaders;
        private MultiplexedNpcapPacketReader? _native;
        public string Kind => Inner.Kind;
        public bool IsRunning => Inner.IsRunning;
        public bool ReadsGameExecutable => false;
        public int? PreexistingTcpConnections => Inner.PreexistingTcpConnections;
        public CaptureIngressCounters IngressCounters => Inner.IngressCounters;
        public CapturePathStatus PathStatus => PathStatusFails
            ? throw new InvalidOperationException("synthetic native facts unavailable")
            : _native?.PathStatus ?? new(1, 1, OpenFailures, false, false, ClosedInterfaces);
        public void Start(CaptureStartOptions options, ICaptureSourceObserver observer)
        {
            if (NativeReaders is { } readers)
            {
                _native = new MultiplexedNpcapPacketReader(options, readers);
                _native.Open();
            }
            Inner.Start(options, observer);
        }
        /// <summary>The game's connections already on the added paths when they open (OA-9: counted with those held at start).</summary>
        internal int ConnectionsOnAddedPaths;

        /// <summary>
        /// Takes paths mid-session like the production source: through the production reader when
        /// <see cref="NativeReaders"/> is set, otherwise every path as opened.
        /// </summary>
        public IReadOnlyList<CaptureInterfaceBinding>? ExtendPaths(IReadOnlyList<CaptureInterfaceBinding> added)
        {
            var planned = _native is { } native ? native.Extend(added) : added;
            if (planned is { Count: > 0 } && Inner.PreexistingTcpConnections is { } before)
                Inner.PreexistingTcpConnections = before + ConnectionsOnAddedPaths;
            return planned;
        }
        public void Stop()
        {
            if (ReleaseFails) throw new InvalidOperationException("synthetic reader has not exited");
            Interlocked.Exchange(ref BeforeStop, null)?.Invoke();
            Inner.Stop();
        }
        public void Dispose()
        {
            DisposeAttempts++;
            if (ReleaseFails) throw new InvalidOperationException("synthetic reader still owns resources");
            _native?.Dispose();
            Inner.Dispose();
        }
    }

    /// <summary>A native reader whose open is scripted; it reads nothing.</summary>
    private protected sealed class ScriptedNativeReader(Action open) : INpcapPacketReader
    {
        public void Open() => open();
        public bool Read(NpcapPacketReceiver receive) => false;
        public void Dispose() { }
    }

    private protected sealed class MutableAdapters : IAdapterProvider, IDisposable
    {
        private readonly object _gate = new();
        private readonly List<AdapterInfo> _values = new();
        private readonly NextReadGate _nextRead = new();
        internal ManualResetEventSlim Entered => _nextRead.Entered;
        internal bool Failure;

        internal void Add(string id, params string[] addresses)
        {
            lock (_gate) _values.Add(new(id, id, "synthetic driver", true, false,
                addresses.Select(IPAddress.Parse).ToArray()));
        }

        internal void Remove(string id)
        {
            lock (_gate) _values.RemoveAll(value => value.Id == id);
        }

        internal void Replace(string id, params string[] addresses)
        {
            lock (_gate)
            {
                var index = _values.FindIndex(value => value.Id == id);
                _values[index] = _values[index] with { IPv4Addresses = addresses.Select(IPAddress.Parse).ToArray() };
            }
        }

        /// <summary>Makes <paramref name="id"/> the interface Windows routes a new internet connection through.</summary>
        internal void Route(string id)
        {
            lock (_gate)
            {
                var index = _values.FindIndex(value => value.Id == id);
                _values[index] = _values[index] with { PreferredRoute = true };
            }
        }

        internal void SetUp(string id, bool isUp)
        {
            lock (_gate)
            {
                var index = _values.FindIndex(value => value.Id == id);
                _values[index] = _values[index] with { IsUp = isUp };
            }
        }

        internal void PauseNextRead() => _nextRead.PauseNextRead();

        internal void Release() => _nextRead.Release();

        public IReadOnlyList<AdapterInfo> List()
        {
            AdapterInfo[] result;
            lock (_gate) result = _values.ToArray();
            _nextRead.Pass("synthetic discovery boundary");
            return Failure ? throw new InvalidOperationException("synthetic adapter query unavailable") : result;
        }

        public void Dispose() => _nextRead.Dispose();
    }

    private protected sealed class CallbackSubscription(Action dispose) : IDisposable
    {
        private Action? _dispose = dispose;
        public void Dispose() => Interlocked.Exchange(ref _dispose, null)?.Invoke();
    }

    /// <summary>Local addresses of the web connections each process holds.</summary>
    private protected sealed class WebConnections
    {
        private readonly object _gate = new();
        private readonly Dictionary<int, IPAddress[]> _byPid = new();

        internal WebConnections With(int processId, params string[] addresses)
        {
            lock (_gate) _byPid[processId] = addresses.Select(IPAddress.Parse).ToArray();
            return this;
        }

        internal IReadOnlyList<IPAddress> Of(int processId)
        {
            lock (_gate) return _byPid.TryGetValue(processId, out var addresses) ? addresses : Array.Empty<IPAddress>();
        }
    }

    /// <summary>
    /// The system table as the controller reads it: every connection lists the game's own and its web
    /// connections, game traffic only the game's own (GameTrafficConnections). Failures are the game table's.
    /// </summary>
    private sealed class TableWithWebConnections(FakeProcessTcpTable game, WebConnections web) : IProcessTcpTable
    {
        public IReadOnlyList<IPAddress> LocalAddresses(int processId) =>
            game.LocalAddresses(processId).Concat(web.Of(processId)).Distinct().ToArray();

        public IReadOnlyList<IPAddress> GameTrafficLocalAddresses(int processId) => game.LocalAddresses(processId);
    }
}
