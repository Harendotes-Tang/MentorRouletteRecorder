using System.Buffers.Binary;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Profiles;
using LiveProtocolPipeline = MentorRecorder.Collector.Protocol.Pipeline.LiveProtocolPipeline;
using MentorRecorder.Collector.Storage.Repositories;
using static MentorRecorder.Collector.UnitTests.DeclaredCapture;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// How losses reach the lifecycle listener: a closed game connection, a damaged direction and a queue overflow are
/// forwarded behind the messages queued before them, and a connection closed by a game that is exiting is not
/// recorded as a disconnect. The rest of the state machine is in <see cref="CaptureControllerTests"/>, whose
/// fixture this copies.
/// </summary>
public sealed class CaptureControllerLossForwardingTests : IDisposable
{
    private readonly TestDatabase _database = new();
    private readonly SettingsRepository _settings;
    private readonly List<FakeCaptureSource> _sources = new();
    private readonly RecordingStatusListener _status = new();
    private readonly RecordingLifecycleListener _lifecycle = new();
    private readonly FakeGameProcessProvider _processes = new();
    private readonly FakeProcessTcpTable _tcp = new();
    private readonly FakeAdapterProvider _adapters = new();
    private FakeNpcapEnvironment _npcap = FakeNpcapEnvironment.Healthy();
    private FakeProfileStatusProvider _profile = new(ProfileStatus.Verified);
    private IDecodedMessageSink? _sink;

    public CaptureControllerLossForwardingTests()
    {
        _settings = _database.Settings();
        _adapters.Add("wifi", "Wi-Fi", addresses: "192.168.31.77");
    }

    /// <summary>
    /// The most recently created source. The controller owns and disposes the source it was
    /// handed, so a restart legitimately gets a fresh one; the factory records them all.
    /// </summary>
    private FakeCaptureSource Source => _sources[^1];

    [Theory]
    [InlineData(false, false)]
    [InlineData(false, true)]
    [InlineData(true, false)]
    [InlineData(true, true)]
    public async Task QueuedLossStillEndsTheRunBeforeALaterClearWhenStopDrainsTheQueue(bool directionDamaged, bool stopDuringDrain)
    {
        WithGame();
        var selection = LossDrainSelection();
        var pipeline = new LiveProtocolPipeline(_database.Database, _database.Clock,
            new LiveEventBus(_database.Clock), _ => selection);
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        using var delivered = new ManualResetEventSlim();
        var services = Services() with
        {
            Sink = new LossDrainSink(pipeline, entered, release, delivered),
            Profile = pipeline,
            Lifecycle = pipeline,
            ParserStats = pipeline,
            Health = pipeline,
        };
        using var controller = new CaptureController(services);
        var session = controller.Start().CaptureSessionId!;
        var key = ConnectionKey.From(session, 0, 1, 0, 0);
        var origin = _database.Clock.UtcNow;
        void Feed(ushort opcode, long milliseconds, byte[] body) => pipeline.Accept(new DecodedMessage(
            session, MessageDirection.Inbound, origin.AddMilliseconds(milliseconds), TimeSpan.FromMilliseconds(milliseconds),
            milliseconds, 3, opcode, body, key));
        var pop = new byte[8];
        BinaryPrimitives.WriteUInt16LittleEndian(pop, 42);
        Feed(0xA001, 0, pop);
        var territory = new byte[136];
        BinaryPrimitives.WriteUInt16LittleEndian(territory.AsSpan(2), 1036);
        Feed(0xA003, 1000, territory);
        Feed(0xA002, 1100, new byte[8]);
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);

        Task? stop = null;
        try
        {
            Source.PushOpcode(1);
            Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
            if (directionDamaged) Source.PushDirectionDamaged(1, MessageDirection.Inbound);
            else Source.PushConnectionClosed();

            var clear = FakeCaptureSource.BuildIpcMessage(0x0204, 40);
            BinaryPrimitives.WriteUInt16LittleEndian(clear.AsSpan(32), 0x006D);
            BinaryPrimitives.WriteUInt16LittleEndian(clear.AsSpan(36), 0xF00D);
            BinaryPrimitives.WriteUInt16LittleEndian(clear.AsSpan(38), 0x8003);
            BinaryPrimitives.WriteUInt32LittleEndian(clear.AsSpan(40), 0x40000003);
            // A new connection may deliver a clear; the already damaged direction never resumes.
            Source.PushRaw(clear, connectionSuffix: 2);
            if (stopDuringDrain)
            {
                stop = Task.Run(() => controller.Stop());
                Assert.True(SpinWait.SpinUntil(() => controller.State == CaptureControllerState.Stopping, TimeSpan.FromSeconds(5)));
            }
        }
        finally
        {
            release.Set();
            if (stop is not null) await stop.WaitAsync(TimeSpan.FromSeconds(10));
        }

        Assert.True(delivered.Wait(TimeSpan.FromSeconds(5)));
        if (!stopDuringDrain) controller.Stop();
        var run = Assert.Single(new RunRepository(_database.Database).Query(null, null, 1, 50).Items);
        Assert.Equal(directionDamaged ? RunResult.Interrupted : RunResult.Disconnected, run.Result);
        Assert.Equal(DetectionConfidence.Low, run.DetectionConfidence);
        Assert.False(run.PendingReview);
        Assert.Equal(0, pipeline.DutyClearCompletionCount);
    }

    private static ProfileSelection LossDrainSelection()
    {
        static ProfileField Field(string name, int offset) => new(name, offset, ProfileFieldType.U16, 0,
            ProfileEndian.Little, new ProfileFieldConstraints(1, null, null));
        var profile = new ProtocolProfile(
            "cn-loss-drain-test", Region.Cn, "2024.06.18.0000.0000", DateTimeOffset.UnixEpoch, 42,
            ProfileCompatibilityStatus.Verified, TimeSpan.FromSeconds(45),
            new[]
            {
                new ProfileMessage("CONTENT_FINDER_POP", 0xA001, PacketDirection.ServerToClient, null, 8, null, null,
                    Array.Empty<long>(), new[] { Field("roulette_id", 0) }),
                new ProfileMessage("ZONE_INITIALIZATION", 0xA002, PacketDirection.ServerToClient, null, 8, null, null,
                    Array.Empty<long>(), Array.Empty<ProfileField>()),
                new ProfileMessage("ZONE_TERRITORY", 0xA003, PacketDirection.ServerToClient, null, 136, null, null,
                    Array.Empty<long>(), new[] { Field("territory_id", 2) }),
            }, Array.Empty<ProfileFixtureReference>(), "in-memory CN loss drain profile", new string('0', 64), "", false);
        return new ProfileSelection(ProfileCompatibilityStatus.Verified, profile.ToBinding(), profile, Region.Cn,
            profile.GameBuild, "in-memory CN loss drain profile");
    }

    private sealed class LossDrainSink(LiveProtocolPipeline pipeline, ManualResetEventSlim entered,
        ManualResetEventSlim release, ManualResetEventSlim delivered) : IDecodedMessageSink
    {
        public void Accept(DecodedMessage message)
        {
            if (message.Opcode == 1)
            {
                entered.Set();
                release.Wait();
                return;
            }

            pipeline.Accept(message with { Mono = TimeSpan.FromSeconds(10) });
            delivered.Set();
        }
    }

    /// <summary>
    /// The state machine is told about a queue overflow while the run it happened to is still
    /// in flight. Reporting only at teardown leaves a duty whose exit marker was dropped
    /// sitting in ENTERED_DUTY with nothing recording that the sequence had a hole
    /// (review finding H-7).
    /// </summary>
    [Fact]
    public void QueueOverflowIsReportedWhileTheCaptureIsStillRunning()
    {
        WithGame();
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        _sink = new GatedSink(entered, release);
        _settings.SetSetting(
            CaptureController.QueueCapacitySetting,
            DecodedMessageQueue.MinCapacity.ToString(System.Globalization.CultureInfo.InvariantCulture));
        using var controller = Build();
        try
        {
            controller.Start();
            Source.PushOpcode(1);
            Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
            for (var i = 0; i < DecodedMessageQueue.MinCapacity + 50; i++) Source.PushOpcode(2);

            Assert.Equal(50, controller.Snapshot().DroppedCount);
            Assert.Equal(0, _lifecycle.DroppedTotal);
            release.Set();
            Poll.Until(() => _lifecycle.DroppedTotal == 50, "the overflow never reached the lifecycle listener while running");
            Assert.Equal(CaptureControllerState.Running, controller.State);
            Assert.DoesNotContain("stopped:UserStop", _lifecycle.Events);
        }
        finally
        {
            release.Set();
        }
        controller.Stop();
        controller.Start();
        controller.Stop();
        Assert.Equal(50, _lifecycle.DroppedTotal);
    }

    /// <summary>
    /// A closed game connection reaches the lifecycle listener, which is the only way
    /// DISCONNECTED can ever be produced by a live capture (review finding H-6).
    /// </summary>
    [Fact]
    public void AClosedGameConnectionIsForwardedToTheLifecycleListener()
    {
        WithGame();
        using var controller = Build();
        controller.Start();

        Source.PushConnectionClosed();

        Poll.Until(() => _lifecycle.Events.Contains("connection_lost"), "the connection loss never reached the lifecycle listener");
        Assert.Contains("connection_lost", _lifecycle.Events);

        // The capture itself carries on: the client may open a new connection.
        Assert.Equal(CaptureControllerState.Running, controller.State);
        controller.Stop();
    }

    /// <summary>
    /// The game closing sends its FIN and leaves the OS connection table well before the
    /// one-second follow poll notices the process is gone. Forwarded blindly, an ordinary
    /// "quit while inside a duty" is recorded as DISCONNECTED instead of INTERRUPTED,
    /// contradicting docs/state-machine.md section 3.6 (review finding R-2).
    /// </summary>
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void AClosedConnectionIsNotForwardedOnceTheGameProcessHasGone(bool pidReused)
    {
        using var temp = new TempDirectory("ConnectionLostGameExited");
        using var logger = new Diagnostics.RotatingFileLogger(temp.Path, _database.Clock);
        WithGame();
        // A short grace: a check that took the gone (or reused) process for the game would forward the loss
        // within it, long before the wait below gives up (R4, H2: the window used to equal the 2 s grace).
        using var controller = new CaptureController(Services() with
        {
            Logger = logger,
            ConnectionLossGrace = TimeSpan.FromMilliseconds(200),
        });
        controller.Start();

        _processes.Clear();
        if (pidReused)
            _processes.Add(GameProcessLocator.Dx11ProcessName, 4321, DateTimeOffset.UnixEpoch.AddMinutes(1),
                CnExecutable);
        Source.PushConnectionClosed();

        // The parser says it refused the loss because the game had gone.
        Poll.Until(() => File.Exists(logger.CurrentPath) && File.ReadAllLines(logger.CurrentPath)
            .Any(line => line.Contains("\"connection_lost_game_exited\"", StringComparison.Ordinal)),
            "the parser never logged that it refused the loss");
        Assert.DoesNotContain("connection_lost", _lifecycle.Events);
        controller.Stop();
        Assert.DoesNotContain("connection_lost", _lifecycle.Events);
    }

    /// <summary>
    /// Audit 2026-10-20, A1-4. A client that closes its connections and then takes a moment to exit
    /// is quitting, not disconnected: the process table was read once, about fifty milliseconds
    /// after the last FIN, and found the exiting client still listed, so the run was recorded
    /// DISCONNECTED and the process-exit stop a second later found it over. The loss now waits a
    /// short grace while the game is listed; the game leaving inside it leaves the run to the
    /// process-exit stop (INTERRUPTED, docs/state-machine.md section 3.7).
    /// </summary>
    [Fact]
    public void AGameThatExitsJustAfterItsConnectionClosedIsNotRecordedAsADisconnect()
    {
        WithGame();
        var processes = new CountingGameProcesses(_processes);
        using var controller = new CaptureController(Services() with
        {
            Game = new GameProcessLocator(processes, new FakeGameFileReader().With(CnVersionFile, CnBuild)),
            ConnectionLossGrace = TimeSpan.FromSeconds(10),
            // The grace never runs out by itself: only the game leaving can end it.
            ProcessUptime = () => TimeSpan.Zero,
        });
        controller.Start();

        var listed = processes.Listings;
        Source.PushConnectionClosed();
        // The parser holds the marker in the grace, having found the game still listed twice. A fixed sleep let a slow
        // runner clear the list before the parser first looked, which tested the plain "already gone" path (R4, L-B1).
        Poll.Until(() => processes.Listings >= listed + 2, "the grace never listed the game twice");

        _processes.Clear();
        controller.Poll();

        Assert.Equal(CaptureControllerState.Idle, controller.State);
        Assert.Contains("stopped:ProcessExit", _lifecycle.Events);
        Assert.DoesNotContain("connection_lost", _lifecycle.Events);
    }

    /// <summary>
    /// Audit 2026-10-20, A1-4. A game still running once the grace is over did lose its connection. The grace runs on
    /// the controller's process clock, which the test holds still while the parser holds the marker and then moves past
    /// the grace: no sleep has to fit inside the grace on a busy machine (review 2026-12-16, M23).
    /// </summary>
    [Fact]
    public void AGameStillRunningAfterTheGraceIsRecordedAsADisconnect()
    {
        WithGame();
        long elapsedMs = 0;
        using var controller = new CaptureController(Services() with
        {
            ConnectionLossGrace = TimeSpan.FromMilliseconds(500),
            ProcessUptime = () => TimeSpan.FromMilliseconds(Interlocked.Read(ref elapsedMs)),
        });
        controller.Start();

        Source.PushConnectionClosed();
        // The parser has taken the marker; with the grace not running out, nothing may be forwarded.
        Poll.Until(() => controller.Snapshot().QueueDepth == 0, "the parser never took the marker");
        Assert.False(Poll.Within(() => _lifecycle.Events.Contains("connection_lost"), TimeSpan.FromSeconds(1)));

        Interlocked.Exchange(ref elapsedMs, 500);
        Poll.Until(() => _lifecycle.Events.Contains("connection_lost"), "the connection loss never reached the lifecycle listener");
        Assert.Contains("connection_lost", _lifecycle.Events);
        Assert.Equal(CaptureControllerState.Running, controller.State);
        controller.Stop();
    }

    /// <summary>
    /// The connection loss must not be dispatched straight to the listener while the messages
    /// that same connection already delivered -- the DUTY_RESULT that ends the run properly --
    /// are still queued behind a busy parser: the run would be closed as DISCONNECTED first and
    /// the result then discarded as belonging to a finished run (review finding R-4).
    /// </summary>
    [Fact]
    public void AClosedConnectionIsDeliveredBehindTheMessagesStillInTheQueue()
    {
        WithGame();
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        _sink = new GatedSink(entered, release);
        using var controller = Build();
        try
        {
            controller.Start();
            Source.PushOpcode(1);
            Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));

            // Queued behind the message the parser is still holding.
            Source.PushOpcode(2);
            Source.PushConnectionClosed();

            Thread.Sleep(200);
            Assert.DoesNotContain("connection_lost", _lifecycle.Events);
        }
        finally
        {
            release.Set();
        }

        Poll.Until(() => _lifecycle.Events.Contains("connection_lost"), "the connection loss never reached the lifecycle listener");
        Assert.Contains("connection_lost", _lifecycle.Events);
        controller.Stop();
    }

    /// <summary>
    /// Audit 2026-10-03, CS3a-X1. A direction the capture gave up reaches the lifecycle listener
    /// with the key its connection's messages carry and the direction, and only behind the
    /// messages still queued before it: whether it is a gap depends on what that connection
    /// delivered, so it must not overtake what it delivered.
    /// </summary>
    [Fact]
    public void ADamagedDirectionIsForwardedWithItsConnectionBehindTheQueuedMessages()
    {
        WithGame();
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        _sink = new GatedSink(entered, release);
        using var controller = Build();
        string expected;
        try
        {
            var started = controller.Start();
            expected = "direction_damaged:" + ConnectionKey.From(started.CaptureSessionId!, 0, 1, 0, 0) + ":Outbound";
            Source.PushOpcode(1);
            Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));

            // Queued behind the message the parser is still holding.
            Source.PushOpcode(2);
            Source.PushDirectionDamaged(1, MessageDirection.Outbound);

            Thread.Sleep(200);
            Assert.DoesNotContain(expected, _lifecycle.Events);
        }
        finally
        {
            release.Set();
        }

        Poll.Until(() => _lifecycle.Events.Contains(expected), "the damaged direction never reached the lifecycle listener");
        Assert.Contains(expected, _lifecycle.Events);
        Assert.Equal(CaptureControllerState.Running, controller.State);
        controller.Stop();
    }

    /// <summary>
    /// docs/state-machine.md section 3.6: a process listing that fails counts as "the game is
    /// still running", so a network drop that coincides with it is still DISCONNECTED.
    /// </summary>
    [Fact]
    public void AConnectionLossDuringAFailedListingIsStillForwarded()
    {
        WithGame();
        using var controller = Build();
        controller.Start();

        _processes.Fails = true;
        Source.PushConnectionClosed();

        Poll.Until(() => _lifecycle.Events.Contains("connection_lost"), "the connection loss never reached the lifecycle listener");
        Assert.Contains("connection_lost", _lifecycle.Events);
        _processes.Fails = false;
        controller.Stop();
    }

    private void WithGame(bool withTraffic = true)
    {
        _processes.Add(
            GameProcessLocator.Dx11ProcessName,
            4321,
            DateTimeOffset.UnixEpoch,
            CnExecutable);
        if (withTraffic)
        {
            _tcp.With(4321, "192.168.31.77");
        }
    }

    private CaptureController Build() => new(Services());

    private ICaptureSource CreateSource()
    {
        var source = new FakeCaptureSource
        {
        };
        _sources.Add(source);
        return source;
    }

    private CaptureServices Services() =>
        DeclaredCapture.Services(_database, _settings, _processes, _adapters, _tcp, CreateSource) with
        {
            Npcap = new NpcapDetector(_npcap),
            Profile = _profile,
            Sink = _sink,
            Lifecycle = _lifecycle,
            StatusListener = _status,
        };

    /// <summary>Counts every listing of the game's processes, so a test can tell when a waiting loop has read it.</summary>
    private sealed class CountingGameProcesses(IGameProcessProvider inner) : IGameProcessProvider
    {
        private int _listings;

        public int Listings => Volatile.Read(ref _listings);

        public IReadOnlyList<GameProcessCandidate> ByName(string processName)
        {
            Interlocked.Increment(ref _listings);
            return inner.ByName(processName);
        }
    }

    public void Dispose()
    {
        foreach (var source in _sources)
        {
            source.Dispose();
        }

        _database.Dispose();
    }
}
