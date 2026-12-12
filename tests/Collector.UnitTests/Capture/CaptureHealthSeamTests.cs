using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The capture-health seam: the controller hands each session's silent reason, the connections it
/// attached to midway and the adapter's drops to its health listener when the session starts, on
/// every poll and one last time before the session ends, so the pipeline can tell an absence that
/// means something from one the capture could not have seen.
/// </summary>
public sealed class CaptureHealthSeamTests : IDisposable
{
    private readonly TestDatabase _database = new();
    private readonly SettingsRepository _settings;
    private readonly List<FakeCaptureSource> _sources = new();
    private readonly FakeGameProcessProvider _processes = new();
    private readonly FakeProcessTcpTable _tcp = new();
    private readonly FakeAdapterProvider _adapters = new();
    private readonly RecordingHealthListener _health = new();
    private int? _preexisting = 0;
    private TimeSpan _uptime = TimeSpan.Zero;

    public CaptureHealthSeamTests()
    {
        _settings = _database.Settings();
        _settings.SetSetting(CaptureController.FollowGameSetting, "false");
        _adapters.Add("wifi", "Wi-Fi", addresses: "192.168.31.77");
        _processes.Add(GameProcessLocator.Dx11ProcessName, 4321, DateTimeOffset.UnixEpoch, DeclaredCapture.CnExecutable);
        _tcp.With(4321, "192.168.31.77");
    }

    public void Dispose() => _database.Dispose();

    private FakeCaptureSource Source => _sources[^1];

    [Fact]
    public void TheStartEveryPollAndTheStopEachHandTheSessionsHealthToTheListener()
    {
        using var controller = Build();
        controller.Start();
        var started = Assert.Single(_health.Readings);
        Assert.True(started.IsHealthy);

        Source.IngressCounters = new CaptureIngressCounters(RawPackets: 10, AdapterDropped: 4);
        controller.Poll();
        controller.Stop();

        var readings = _health.Readings;
        Assert.Equal(3, readings.Count);
        Assert.Single(readings.Select(reading => reading.CaptureSessionId).Distinct());
        Assert.All(readings, reading => Assert.Equal(0, reading.PreexistingConnections));
        Assert.Equal(new long[] { 0, 4, 4 }, readings.Select(reading => reading.AdapterDropped));
        Assert.False(readings[^1].IsHealthy);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task LateIngressIsNotAttributedToTheReplacementSession(bool snapshot)
    {
        using var gate = new NextReadGate();
        var first = new PausingSource(gate);
        using var controller = Build(factory: () => first.IsDisposed ? CreateSource() : first);
        controller.Start();
        // Poll reads liveness once before reporting health.
        first.ReadsUntilPause = snapshot ? 1 : 2;
        gate.PauseNextRead();
        var read = Task.Run(() =>
        {
            if (!snapshot) controller.Poll();
            return controller.Snapshot();
        });
        string? replacement;
        try
        {
            Assert.True(gate.Entered.Wait(TimeSpan.FromSeconds(10)));
            controller.Stop();
            replacement = controller.Start().CaptureSessionId;
        }
        finally { gate.Release(); }
        var result = await read;
        Assert.Equal(replacement, result.CaptureSessionId);
        Assert.Equal(0, result.Ingress.AdapterDropped);
        Assert.Equal(0, result.Ingress.DamagedGameDirections);
        Assert.Single(_health.Readings, health => health.CaptureSessionId == replacement);
        Assert.True(_health.Readings[^1].IsHealthy);
    }

    private sealed class PausingSource(NextReadGate gate) : ICaptureSource
    {
        public int ReadsUntilPause;
        public bool IsDisposed { get; private set; }
        public string Kind => "fake";
        public bool IsRunning { get; private set; }
        public bool ReadsGameExecutable => false;
        public int? PreexistingTcpConnections => 0;
        public CaptureIngressCounters IngressCounters
        {
            get
            {
                if (Interlocked.Decrement(ref ReadsUntilPause) == 0) gate.Pass("ingress counters");
                return new CaptureIngressCounters(AdapterDropped: 4, DamagedGameDirections: 1);
            }
        }
        public void Start(CaptureStartOptions options, ICaptureSourceObserver observer) => IsRunning = true;
        public void Stop() => IsRunning = false;
        public void Dispose() => IsDisposed = true;
    }

    [Fact]
    public void AMidstreamVerdictReachesTheListenerWithTheConnectionsItAttachedTo()
    {
        _preexisting = 3;
        using var controller = Build();
        controller.Start();

        _uptime = TimeSpan.FromSeconds(61);
        controller.Poll();

        var reading = _health.Readings[^1];
        Assert.Equal(CaptureSilentReason.Midstream, reading.SilentReason);
        Assert.Equal(3, reading.PreexistingConnections);
        Assert.False(reading.IsHealthy);
    }

    [Fact]
    public void AListenerThatThrowsNeverFailsCapture()
    {
        using var controller = Build(new ThrowingHealthListener());

        controller.Start();
        controller.Poll();

        Assert.Equal(CaptureControllerState.Running, controller.Snapshot().State);
        controller.Stop();
    }

    [Theory]
    [InlineData(0, true)]
    [InlineData(1, false)]
    public void StreamDamageReachesTheListenerBeforeTheNextMessageIsParsed(long damaged, bool healthy)
    {
        using var delivered = new ManualResetEventSlim();
        CaptureSessionHealth? atDelivery = null;
        using var controller = Build(sink: new CallbackSink(_ =>
        {
            atDelivery = _health.Readings[^1];
            delivered.Set();
        }));
        controller.Start();
        // A new SYN can increment StreamResets without losing any owned observations.
        Source.IngressCounters = new CaptureIngressCounters(StreamResets: 1, DamagedGameDirections: damaged);
        Source.PushOpcode(1);
        Assert.True(delivered.Wait(TimeSpan.FromSeconds(10)));
        Assert.Equal(healthy, atDelivery!.IsHealthy);
        Assert.Equal(damaged, atDelivery.DamagedGameDirections);
        controller.Stop();
        controller.Start();
        Assert.True(_health.Readings[^1].IsHealthy);
    }

    [Fact]
    public void ConsecutiveDeliveriesReportOnlyChangesToHealthBeforeEachMessage()
    {
        using var delivered = new AutoResetEvent(false);
        var atDelivery = new List<int>();
        using var controller = Build(sink: new CallbackSink(_ =>
        {
            atDelivery.Add(_health.Readings.Count);
            delivered.Set();
        }));
        controller.Start();
        void Deliver()
        {
            Source.PushOpcode(1);
            Assert.True(delivered.WaitOne(TimeSpan.FromSeconds(10)));
        }

        Deliver();
        Source.IngressCounters = new CaptureIngressCounters(RawPackets: 33, StreamResets: 4);
        Deliver();
        Source.IngressCounters = Source.IngressCounters with { AdapterDropped = 2 };
        Deliver();
        Deliver();
        Source.PreexistingTcpConnections = 3;
        Deliver();
        Source.IngressCounters = Source.IngressCounters with { DamagedGameDirections = 1 };
        Deliver();

        Assert.Equal(new[] { 2, 2, 3, 3, 4, 5 }, atDelivery);
        var last = _health.Readings[^1];
        Assert.Equal(2, last.AdapterDropped);
        Assert.Equal(3, last.PreexistingConnections);
        Assert.Equal(1, last.DamagedGameDirections);
    }

    [Fact]
    public void QueueOverflowIsUnhealthyBeforeTheNextSurvivingMessageIsParsed()
    {
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        using var resumed = new ManualResetEventSlim();
        CaptureSessionHealth? atDelivery = null;
        DecodedMessage? survivor = null;
        var calls = 0;
        _settings.SetSetting(CaptureController.QueueCapacitySetting, "512");
        using var controller = Build(sink: new CallbackSink(message =>
        {
            var call = Interlocked.Increment(ref calls);
            if (call == 1)
            {
                entered.Set();
                release.Wait(TimeSpan.FromSeconds(10));
            }
            else if (call == 2)
            {
                survivor = message;
                atDelivery = _health.Readings[^1];
                resumed.Set();
            }
        }));
        controller.Start();
        try
        {
            Source.PushOpcode(1);
            Assert.True(entered.Wait(TimeSpan.FromSeconds(10)));
            var queuedAt = TimeSpan.FromSeconds(13);
            _database.Clock.Elapsed = queuedAt;
            for (var i = 0; i < 600; i++) Source.PushOpcode(2);
            _database.Clock.Elapsed += TimeSpan.FromSeconds(6);
            release.Set();
            Assert.True(resumed.Wait(TimeSpan.FromSeconds(10)));
            var received = survivor;
            Assert.NotNull(received);
            Assert.Same(_database.Clock, received.QueuedAt.Clock);
            Assert.Equal(queuedAt, received.QueuedAt.At);
            Assert.False(atDelivery!.IsHealthy);
            Assert.True(atDelivery.DecodedMessagesDropped > 0);
            Assert.Equal(0, atDelivery.AdapterDropped);
        }
        finally { release.Set(); }
        controller.Stop();
    }

    private CaptureController Build(ICaptureHealthListener? health = null, IDecodedMessageSink? sink = null,
        Func<ICaptureSource>? factory = null) => new(
        DeclaredCapture.Services(_database, _settings, _processes, _adapters, _tcp, factory ?? CreateSource) with
        {
            Health = health ?? _health,
            Sink = sink,
            Uptime = () => _uptime,
        });

    private ICaptureSource CreateSource()
    {
        var source = new FakeCaptureSource { PreexistingTcpConnections = _preexisting };
        _sources.Add(source);
        return source;
    }

    private sealed class RecordingHealthListener : ICaptureHealthListener
    {
        private readonly List<CaptureSessionHealth> _readings = new();

        public IReadOnlyList<CaptureSessionHealth> Readings
        {
            get
            {
                lock (_readings)
                {
                    return _readings.ToArray();
                }
            }
        }

        public void OnCaptureHealth(CaptureSessionHealth health)
        {
            lock (_readings)
            {
                _readings.Add(health);
            }
        }
    }

    private sealed class ThrowingHealthListener : ICaptureHealthListener
    {
        public void OnCaptureHealth(CaptureSessionHealth health) => throw new InvalidOperationException("listener failed");
    }

    private sealed class CallbackSink(Action<DecodedMessage> accept) : IDecodedMessageSink
    {
        public void Accept(DecodedMessage message) => accept(message);
    }
}
