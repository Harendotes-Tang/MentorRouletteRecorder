using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Decoded;
using LiveProtocolPipeline = MentorRecorder.Collector.Protocol.Pipeline.LiveProtocolPipeline;
using MentorRecorder.Collector.Storage.Repositories;
using static MentorRecorder.Collector.UnitTests.DeclaredCapture;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Releasing a capture whose parser is still busy: a stop that times out keeps the session and the capture lease
/// until a later stop, poll or choice finishes it, a dispose refuses a start queued behind it, and switching to
/// metadata observation hands the lease over. The rest of the state machine is in
/// <see cref="CaptureControllerTests"/>, whose fixture this copies.
/// </summary>
public sealed class CaptureControllerReleaseTests : IDisposable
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

    public CaptureControllerReleaseTests()
    {
        _settings = _database.Settings();
        _adapters.Add("wifi", "Wi-Fi", addresses: "192.168.31.77");
    }

    /// <summary>
    /// The most recently created source. The controller owns and disposes the source it was
    /// handed, so a restart legitimately gets a fresh one; the factory records them all.
    /// </summary>
    private FakeCaptureSource Source => _sources[^1];

    private int StartCount => _sources.Sum(source => source.StartCount);

    private int StopCount => _sources.Sum(source => source.StopCount);

    private void AddSecondGame()
    {
        _processes.Add(GameProcessLocator.Dx11ProcessName, 9876, DateTimeOffset.UnixEpoch.AddMinutes(1),
            @"D:\SdoA\Other\game\ffxiv_dx11.exe");
        _tcp.With(9876, "192.168.31.77");
    }

    [Fact]
    public async Task SwitchingCannotReuseAPipelineWhoseOldQueueHasNotStopped()
    {
        WithGame();
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        _sink = new LockedWaitingSink(new object(), entered, release);
        var services = Services();
        using var controller = new CaptureController(services);
        controller.Start();
        Source.PushOpcode(1);
        try
        {
            Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
            AddSecondGame();
            var choice = controller.Snapshot().Game.Processes.Single(p => p.ProcessId == 9876);
            var error = await Task.Run(() => Record.Exception(() =>
                controller.SelectGameProcess(choice.ProcessId, choice.Token))).WaitAsync(TimeSpan.FromSeconds(5));
            Assert.IsType<CollectorException>(error);
            Assert.True(services.Ownership.IsHeld);
            Assert.Equal(4321, controller.RescanGame().ProcessId);
            Assert.Equal(1, StartCount);
        }
        finally { release.Set(); }
        controller.Stop();
        Assert.False(services.Ownership.IsHeld);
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

    [Fact]
    public void SwitchingUnsupportedCaptureHandsLeaseToObservationBeforeFollowPollCanRestart()
    {
        _profile = new FakeProfileStatusProvider(ProfileStatus.None);
        _settings.SetSetting(CaptureController.AllowWithoutProfileSetting, "true");
        _settings.SetSetting(CaptureController.FollowGameSetting, "true");
        WithGame();
        var services = Services();
        using var controller = new CaptureController(services);
        using var validation = new CaptureValidationController(_database.Path, services.Ownership,
            new CaptureValidationServices
            {
                LocateGame = () => GameProcessDetection.NotRunning,
                PollInterval = TimeSpan.FromMilliseconds(10),
                Trace = new CaptureTraceServices { Npcap = services.Npcap },
            });
        controller.Start();
        var observed = controller.SwitchToMetadataObservation(validation);
        Assert.True(observed["active"]!.GetValue<bool>());
        Assert.Equal(CaptureControllerState.Idle, controller.State);
        Assert.True(services.Ownership.IsHeld);
        for (var i = 0; i < 5; i++) controller.Poll();
        Assert.Equal(1, StartCount);
        Assert.True(validation.Snapshot()["active"]!.GetValue<bool>());
        Assert.True(controller.FollowGameEnabled);
    }

    [Fact]
    public void SwitchingVerifiedRecordingIsRefusedWithoutStoppingIt()
    {
        WithGame();
        var services = Services();
        using var controller = new CaptureController(services);
        using var validation = new CaptureValidationController(_database.Path, services.Ownership,
            new CaptureValidationServices { Trace = new CaptureTraceServices { Npcap = services.Npcap } });
        controller.Start();
        Assert.Throws<CollectorException>(() => controller.SwitchToMetadataObservation(validation));
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(0, StopCount);
        Assert.False(validation.Snapshot()["active"]!.GetValue<bool>());
    }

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

    [Fact]
    public void StopTimeoutKeepsTheSessionAndLeaseUntilTheInFlightSinkReturns()
    {
        WithGame();
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        _sink = new GatedSink(entered, release);
        var services = Services();
        using var controller = new CaptureController(services);
        var started = controller.Start();
        Source.PushOpcode(1);
        Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
        for (var i = 0; i < 10; i++) Source.PushOpcode(2);
        try
        {
            Assert.Throws<CollectorException>(() => controller.Stop());
            Assert.Equal(CaptureControllerState.Faulted, controller.State);
            Assert.DoesNotContain("stopped:UserStop", _lifecycle.Events);
            Assert.Null(new CaptureSessionRepository(_database.Database).Get(started.CaptureSessionId!)!.EndedAtUtc);
            Assert.Throws<CollectorException>(() => services.Ownership.Acquire());
            Assert.Throws<CollectorException>(() => controller.Start());
        }
        finally { release.Set(); }
        controller.Stop();
        Assert.Contains("stopped:UserStop", _lifecycle.Events);
        Assert.NotNull(new CaptureSessionRepository(_database.Database).Get(started.CaptureSessionId!)!.EndedAtUtc);
        using var lease = services.Ownership.Acquire();
    }

    [Fact]
    public async Task StopTimeoutCannotFreezePublicEvidenceWhenTheRetryFinishes()
    {
        WithGame();
        using var bed = new SharedCalibrationTestBed();
        var code = bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState);
        bed.Publish(code);
        var pipeline = new LiveProtocolPipeline(_database.Database, _database.Clock,
            new LiveEventBus(_database.Clock), bed.DiskSelect(), null, bed.Services());
        pipeline.Refresh(SharedCalibrationTestBed.Game());
        await SharedCalibrationTestBed.Idle(pipeline);
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        _sink = new GatedSink(entered, release);
        var services = Services() with
        {
            Lifecycle = pipeline,
            Health = pipeline,
            SourceFactory = () =>
            {
                var source = new FakeCaptureSource { PreexistingTcpConnections = 0 };
                _sources.Add(source);
                return source;
            },
            Game = new GameProcessLocator(_processes, new FakeGameFileReader().With(
                CnVersionFile, SharedCalibrationTestBed.Build)),
        };
        using var controller = new CaptureController(services);
        var started = controller.Start();
        var session = started.CaptureSessionId!;
        await SharedCalibrationTestBed.FeedAndSettleAsync(pipeline, session, SharedCalibrationTestBed.Evening());
        var runs = new RunRepository(_database.Database);
        var recorded = Assert.Single(runs.Query(null, null, 1, 50).Items);
        Assert.NotNull(recorded.EndedAtUtc);
        Source.PushOpcode(1);
        Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
        for (var index = 0; index < 10; index++) Source.PushOpcode(2);
        try
        {
            Assert.Throws<CollectorException>(() => controller.Stop());
            Assert.False(pipeline.GetCalibrationEvidence(code.Sha).Available);
        }
        finally { release.Set(); }

        controller.Stop();

        Assert.False(pipeline.GetCalibrationEvidence(code.Sha).Available);
        var afterStop = runs.Get(recorded.RunId)!;
        Assert.Equal(recorded.Revision, afterStop.Revision);
        Assert.Equal(recorded.Result, afterStop.Result);
        Assert.Equal(recorded.DetectionConfidence, afterStop.DetectionConfidence);
        Assert.Equal(recorded.PendingReview, afterStop.PendingReview);
        Assert.Equal(CaptureEndReason.UserStop,
            new CaptureSessionRepository(_database.Database).Get(session)!.EndReason);
    }

    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public async Task AutomaticStopTimeoutDoesNotReadStatusBehindTheStillRunningSink(bool sourceFault)
    {
        WithGame();
        var pipelineGate = new object();
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        _sink = new LockedWaitingSink(pipelineGate, entered, release);
        var services = Services() with
        {
            CandidateStatus = () =>
            {
                lock (pipelineGate) return (false, null, 0);
            },
        };
        using var controller = new CaptureController(services);
        controller.Start();
        Source.PushOpcode(1);
        Task poll = Task.CompletedTask;
        Task<Exception?>? stop = null;
        try
        {
            Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
            if (sourceFault) Source.Fault("simulated monitor failure during a blocked sink");
            else
            {
                _processes.Clear();
                poll = Task.Run(controller.Poll);
            }

            Assert.True(SpinWait.SpinUntil(
                () => controller.State == CaptureControllerState.Faulted, TimeSpan.FromSeconds(5)));
            await poll.WaitAsync(TimeSpan.FromSeconds(1));

            // A fault task that reads the pipeline status while keeping the lifecycle gate
            // would prevent this retry from reaching its own bounded queue shutdown.
            stop = Task.Run<Exception?>(() => Record.Exception(() => controller.Stop()));
            var error = await stop.WaitAsync(TimeSpan.FromSeconds(4));
            Assert.IsType<CollectorException>(error);
            Assert.True(services.Ownership.IsHeld);
            Assert.DoesNotContain("stopped:UserStop", _lifecycle.Events);
        }
        finally
        {
            release.Set();
            await poll.WaitAsync(TimeSpan.FromSeconds(5));
            if (stop is not null) await stop.WaitAsync(TimeSpan.FromSeconds(5));
        }
        controller.Stop();
        Assert.False(services.Ownership.IsHeld);
    }

    /// <summary>
    /// Audit 2026-10-03, OA-2. An automatic stop whose parser was still inside the sink keeps
    /// the session, queue and lease rather than release them under a running parser. Only an
    /// explicit stop -- a maintainer-only control -- used to finish it, so recording stayed
    /// failed until the software was restarted. The follow poll finishes it instead, without
    /// waiting out the drain budget again while the sink is still busy.
    /// </summary>
    [Fact]
    public async Task AnAutomaticStopThatTimedOutIsFinishedByALaterPollAndRecordingResumes()
    {
        WithGame();
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        _sink = new GatedSink(entered, release);
        var services = Services();
        using var controller = new CaptureController(services);
        var started = controller.Start();
        Source.PushOpcode(1);
        try
        {
            Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
            _processes.Clear();
            await Task.Run(controller.Poll).WaitAsync(TimeSpan.FromSeconds(10));
            Assert.Equal(CaptureControllerState.Faulted, controller.State);
            Assert.True(services.Ownership.IsHeld);

            await Task.Run(controller.Poll).WaitAsync(TimeSpan.FromSeconds(1));
            Assert.True(services.Ownership.IsHeld);
            Assert.DoesNotContain("stopped:ProcessExit", _lifecycle.Events);
        }
        finally { release.Set(); }

        Assert.True(SpinWait.SpinUntil(() =>
        {
            controller.Poll();
            return !services.Ownership.IsHeld;
        }, TimeSpan.FromSeconds(5)));
        Assert.Equal(CaptureControllerState.Idle, controller.State);
        Assert.Contains("stopped:ProcessExit", _lifecycle.Events);
        Assert.NotNull(new CaptureSessionRepository(_database.Database).Get(started.CaptureSessionId!)!.EndedAtUtc);

        _processes.Add(GameProcessLocator.Dx11ProcessName, 4321, DateTimeOffset.UnixEpoch.AddMinutes(1),
            CnExecutable);
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(2, StartCount);
    }

    /// <summary>
    /// Audit 2026-10-03, OA-2. The same for a source whose release failed: it is retried on
    /// the fault back-off until it succeeds, and then the lease is free again.
    /// </summary>
    [Fact]
    public void ASourceThatCouldNotBeReleasedIsReleasedByALaterPoll()
    {
        WithGame();
        var stubborn = new StubbornSource { Stuck = true };
        var services = Services() with { SourceFactory = () => stubborn, FaultRetryInterval = TimeSpan.Zero };
        using var controller = new CaptureController(services);
        controller.Start();

        _processes.Clear();
        controller.Poll();
        Assert.Equal(CaptureControllerState.Faulted, controller.State);
        Assert.True(services.Ownership.IsHeld);

        stubborn.Stuck = false;
        controller.Poll();

        Assert.False(services.Ownership.IsHeld);
        Assert.Equal(CaptureControllerState.Idle, controller.State);
        Assert.Contains("stopped:ProcessExit", _lifecycle.Events);
    }

    /// <summary>
    /// Audit 2026-10-03, OA-2 (with CS-1's note). Choosing the client that is already chosen
    /// used to return at once even while a timed-out release was pending, so the click did
    /// nothing. It now finishes the release, and recording resumes. The session it finishes was
    /// ended by the fault, and is closed as such: the click only completed the release (V2-4).
    /// </summary>
    [Fact]
    public async Task ChoosingTheSameClientAgainFinishesAPendingRelease()
    {
        WithGame();
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        _sink = new GatedSink(entered, release);
        var services = Services() with { FaultRetryInterval = TimeSpan.FromHours(1) };
        using var controller = new CaptureController(services);
        controller.Start();
        Source.PushOpcode(1);
        try
        {
            Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
            Source.Fault("simulated monitor failure during a blocked sink");
            Assert.True(SpinWait.SpinUntil(
                () => controller.State == CaptureControllerState.Faulted, TimeSpan.FromSeconds(5)));
        }
        finally { release.Set(); }

        var choice = Assert.Single(controller.Snapshot().Game.Processes);
        await Task.Run(() => controller.SelectGameProcess(choice.ProcessId, choice.Token))
            .WaitAsync(TimeSpan.FromSeconds(10));

        Assert.False(services.Ownership.IsHeld);
        Assert.Contains("stopped:Error", _lifecycle.Events);
        Assert.DoesNotContain("stopped:UserStop", _lifecycle.Events);
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(2, StartCount);
    }

    /// <summary>
    /// Audit 2026-10-03, V2-4. A fault stopped the capture while the parser was still inside the sink,
    /// so the release was left pending. Stopping by hand - here twice, the first attempt timing out
    /// again - only finishes that release: the session was ended by the fault and is closed as one, so
    /// a match the player had not entered yet waits for review rather than being written off as a
    /// confident cancellation. The stop itself still leaves the controller stopped, not faulted.
    /// </summary>
    [Fact]
    public async Task AStopThatFinishesAFaultsPendingReleaseClosesTheSessionAsTheFault()
    {
        WithGame();
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        _sink = new GatedSink(entered, release);
        var services = Services() with { FaultRetryInterval = TimeSpan.FromHours(1) };
        using var controller = new CaptureController(services);
        var started = controller.Start();
        Source.PushOpcode(1);
        try
        {
            Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
            Source.Fault("simulated monitor failure during a blocked sink");
            Assert.True(SpinWait.SpinUntil(
                () => controller.State == CaptureControllerState.Faulted, TimeSpan.FromSeconds(5)));
            var again = await Task.Run(() => Record.Exception(() => controller.Stop())).WaitAsync(TimeSpan.FromSeconds(10));
            Assert.IsType<CollectorException>(again);
        }
        finally { release.Set(); }

        controller.Stop();

        Assert.False(services.Ownership.IsHeld);
        Assert.Contains("stopped:Error", _lifecycle.Events);
        Assert.DoesNotContain("stopped:UserStop", _lifecycle.Events);
        Assert.Equal(CaptureEndReason.Error,
            new CaptureSessionRepository(_database.Database).Get(started.CaptureSessionId!)!.EndReason);
        Assert.Equal(CaptureControllerState.Idle, controller.State);
    }

    private sealed class StubbornSource : ICaptureSource
    {
        public volatile bool Stuck;
        public string Kind => "synthetic-stubborn";
        public bool IsRunning { get; private set; }
        public bool ReadsGameExecutable => false;
        public void Start(CaptureStartOptions options, ICaptureSourceObserver observer) => IsRunning = true;
        public void Stop() { }
        public void Dispose()
        {
            if (Stuck) throw new TimeoutException("simulated capture thread that has not left yet");
            IsRunning = false;
        }
    }

    [Fact]
    public async Task StartQueuedDuringDisposeCannotCreateAnotherCaptureSession()
    {
        WithGame();
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        using var startAttempted = new ManualResetEventSlim();
        var services = Services() with { Lifecycle = new WaitingStopLifecycle(entered, release) };
        using var controller = new CaptureController(services);
        controller.Start();
        var dispose = Task.Run(controller.Dispose);
        Task<Exception?>? start = null;
        try
        {
            Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
            start = Task.Run<Exception?>(() =>
            {
                startAttempted.Set();
                return Record.Exception(() => controller.Start());
            });
            Assert.True(startAttempted.Wait(TimeSpan.FromSeconds(5)));
            Assert.False(start.IsCompleted);
        }
        finally
        {
            release.Set();
            await dispose.WaitAsync(TimeSpan.FromSeconds(5));
        }

        Assert.IsType<ObjectDisposedException>(await start!.WaitAsync(TimeSpan.FromSeconds(5)));
        Assert.Equal(1, StartCount);
        Assert.False(services.Ownership.IsHeld);
    }

    private sealed class LockedWaitingSink(
        object gate, ManualResetEventSlim entered, ManualResetEventSlim release) : IDecodedMessageSink
    {
        public void Accept(DecodedMessage message)
        {
            lock (gate) { entered.Set(); release.Wait(); }
        }
    }

    private sealed class WaitingStopLifecycle(
        ManualResetEventSlim entered, ManualResetEventSlim release) : ICaptureLifecycleListener
    {
        public void OnCaptureStarted(string captureSessionId) { }
        public void OnCaptureStopped(string captureSessionId, CaptureEndReason reason)
        {
            entered.Set();
            release.Wait();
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
