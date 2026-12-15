using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.StateMachine;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Storage;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The follow-the-game poll and the lifecycle around it (review 2026-12-14, items 10, 47, 48 and 49): what the poll
/// does while the profile is unusable, when it takes the capture, how a stop or a choice finishes a fault's teardown,
/// and how a dispose whose release timed out is finished. The fixture is the one <see cref="CaptureControllerTests"/>
/// uses, kept to what these cases need.
/// </summary>
public sealed class CaptureControllerFollowTests : IDisposable
{
    private readonly TestDatabase _database = new();
    private readonly SettingsRepository _settings;
    private readonly List<FakeCaptureSource> _sources = new();
    private readonly RecordingLifecycleListener _lifecycle = new();
    private readonly FakeGameProcessProvider _processes = new();
    private readonly FakeProcessTcpTable _tcp = new();
    private readonly FakeAdapterProvider _adapters = new();
    private readonly FakeProfileStatusProvider _profile = new(ProfileStatus.Verified);
    private Protocol.Decoded.IDecodedMessageSink? _sink;
    private CollectorException? _startFailure;

    public CaptureControllerFollowTests()
    {
        _settings = _database.Settings();
        _adapters.Add("wifi", "Wi-Fi", addresses: "192.168.31.77");
    }

    public void Dispose() => _database.Dispose();

    private FakeCaptureSource Source => _sources[^1];

    private int StartCount => _sources.Sum(source => source.StartCount);

    /// <summary>
    /// Review 2026-12-14, item 10. On a patch day the follow poll runs every second while the profile is not usable.
    /// Once a follow start has been refused for the profile, the poll waits for the profile alone: no Npcap probe, no
    /// adapter listing, no warning, for hours. The moment the profile becomes usable the next tick starts as before.
    /// </summary>
    [Fact]
    public void FollowWaitsForAnUnusableProfileWithoutRepeatingThePreFlight()
    {
        WithGame();
        _adapters.Add("vpn", "VPN", addresses: "10.8.0.2");
        _settings.SetSetting(CaptureController.AdapterSetting, "\"vpn\"");
        _profile.Current = _profile.Current with { Status = ProfileStatus.UnsupportedBuild };
        var counting = new CountingAdapterProvider(_adapters);
        using var logs = new TempDirectory("FollowProfile");
        using var logger = new RotatingFileLogger(logs.Path, new TestClock(DateTimeOffset.UnixEpoch.AddYears(56)));
        using var controller = new CaptureController(Services() with
        {
            Adapters = new AdapterEnumerator(counting, _tcp),
            Logger = logger,
            FollowInterval = TimeSpan.FromSeconds(1),
            FollowRetryInterval = TimeSpan.FromHours(1),
        });

        controller.Poll();
        Assert.Equal(ErrorCodes.ProfileUnsupported, controller.Snapshot().LastErrorCode);
        var listed = counting.Calls;
        for (var tick = 0; tick < 5; tick++) controller.Poll();

        Assert.Equal(listed, counting.Calls);
        Assert.Empty(_sources);
        Assert.Single(File.ReadAllLines(logger.CurrentPath), line =>
            line.Contains("adapter_preference_stale", StringComparison.Ordinal));

        _profile.Current = _profile.Current with { Status = ProfileStatus.Verified };
        controller.Poll();

        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(1, StartCount);
    }

    /// <summary>
    /// Review 2026-12-14, item 10. The stale-preference warning is written when the situation is new, not on every
    /// start that runs into it again.
    /// </summary>
    [Fact]
    public void AStaleAdapterPreferenceIsLoggedOncePerSituation()
    {
        WithGame();
        _adapters.Add("vpn", "VPN", addresses: "10.8.0.2");
        _settings.SetSetting(CaptureController.AdapterSetting, "\"vpn\"");
        _startFailure = new CollectorException(ErrorCodes.NpcapMissing, "无法打开网卡。");
        using var logs = new TempDirectory("StalePreference");
        using var logger = new RotatingFileLogger(logs.Path, new TestClock(DateTimeOffset.UnixEpoch.AddYears(56)));
        using var controller = new CaptureController(Services() with { Logger = logger });

        for (var attempt = 0; attempt < 3; attempt++) Assert.Throws<CollectorException>(() => controller.Start());

        Assert.Single(File.ReadAllLines(logger.CurrentPath), line =>
            line.Contains("adapter_preference_stale", StringComparison.Ordinal));
    }

    /// <summary>
    /// Review 2026-12-14, item 47. The follow poll takes the capture only once its pre-flight has passed: while it is
    /// still detecting Npcap and listing cards, a validation the player starts must find the capture free.
    /// </summary>
    [Fact]
    public void TheFollowPollTakesTheCaptureOnlyAfterItsPreFlight()
    {
        WithGame();
        var ownership = new CaptureOwnership();
        var heldWhileListing = new List<bool>();
        var counting = new CountingAdapterProvider(_adapters, () => heldWhileListing.Add(ownership.IsHeld));
        using var controller = new CaptureController(Services() with
        {
            Ownership = ownership,
            Adapters = new AdapterEnumerator(counting, _tcp),
        });

        controller.Poll();

        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.True(ownership.IsHeld);
        Assert.NotEmpty(heldWhileListing);
        Assert.DoesNotContain(true, heldWhileListing);
    }

    [Fact]
    public void ValidationTakingTheLeaseDuringListingSkipsOnlyThisFollowTick()
    {
        WithGame();
        var ownership = new CaptureOwnership();
        IDisposable? validation = null;
        var counting = new CountingAdapterProvider(_adapters, () => validation ??= ownership.Acquire());
        using var controller = new CaptureController(Services() with
        {
            Ownership = ownership,
            Adapters = new AdapterEnumerator(counting, _tcp),
            FollowRetryInterval = TimeSpan.FromHours(1),
        });

        controller.Poll();
        Assert.NotNull(validation);
        using (validation)
        {
            Assert.Equal(CaptureControllerState.Idle, controller.State);
            Assert.Null(controller.Snapshot().LastErrorCode);
            var refusal = Assert.Throws<CollectorException>(() => controller.Start());
            Assert.Equal(ErrorCodes.BadRequest, refusal.Code);
            Assert.Equal(CollectorTexts.CaptureOwnershipBusy(), refusal.Text);
        }

        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(1, StartCount);
    }

    private sealed class CountingAdapterProvider(IAdapterProvider inner, Action? onList = null) : IAdapterProvider
    {
        public int Calls { get; private set; }

        public IReadOnlyList<AdapterInfo> List()
        {
            Calls++;
            onList?.Invoke();
            return inner.List();
        }
    }

    /// <summary>
    /// Review 2026-12-14, item 48. A fault's teardown runs off the reporting thread and waits for the lifecycle gate.
    /// A stop or a client choice that gets the gate first finishes that teardown - the session still ends as the error
    /// it was - instead of answering "not running" or "the previous capture has not finished".
    /// </summary>
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void AStopOrAChoiceDuringAFaultsTeardownFinishesIt(bool choose)
    {
        WithGame();
        if (choose) AddSecondGame();
        using var controller = Build();
        var processes = controller.Snapshot().Game.Processes;
        if (choose)
        {
            var first = processes.Single(process => process.ProcessId == 4321);
            controller.SelectGameProcess(first.ProcessId, first.Token);
        }

        var started = controller.Start();
        var gate = typeof(CaptureController).GetField("_lifecycleGate",
            System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic)!.GetValue(controller)!;

        lock (gate)
        {
            // The fault's teardown is queued behind this gate, as it would be behind a request in flight.
            Source.Fault("模拟的监视器故障");
            Assert.Equal(CaptureControllerState.Stopping, controller.State);
            if (choose)
            {
                var other = processes.Single(process => process.ProcessId == 9876);
                controller.SelectGameProcess(other.ProcessId, other.Token);
            }
            else
            {
                controller.Stop();
            }
        }

        Assert.Equal(CaptureControllerState.Faulted, controller.State);
        var sessions = new CaptureSessionRepository(_database.Database);
        Assert.Equal(CaptureEndReason.Error, sessions.Get(started.CaptureSessionId!)!.EndReason);
        Assert.Single(_lifecycle.Events, item => item.StartsWith("stopped:", StringComparison.Ordinal));
    }

    /// <summary>
    /// Review 2026-12-14, item 49. A dispose whose release timed out - the parser worker still inside the sink - keeps
    /// the follow poll, whose RetryRelease finishes the release once the worker returns; it starts nothing new. Stopping
    /// the timer first left the session open and the capture held for the rest of the process.
    /// </summary>
    [Fact]
    public void ADisposeWhoseReleaseTimedOutIsFinishedByTheFollowPoll()
    {
        WithGame();
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        _sink = new GatedSink(entered, release);
        _settings.SetSetting(CaptureController.FollowGameSetting, "false");
        var services = Services() with { EnableFollowTimer = true, FollowInterval = TimeSpan.FromMilliseconds(50) };
        var controller = new CaptureController(services);
        var started = controller.Start();
        Source.PushOpcode(1);
        Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
        for (var i = 0; i < 10; i++) Source.PushOpcode(2);
        try
        {
            Assert.Throws<TimeoutException>(controller.Dispose);
        }
        finally { release.Set(); }

        var sessions = new CaptureSessionRepository(_database.Database);
        Assert.True(SpinWait.SpinUntil(
            () => sessions.Get(started.CaptureSessionId!)!.EndedAtUtc is not null, TimeSpan.FromSeconds(10)));
        Assert.True(SpinWait.SpinUntil(() => !services.Ownership.IsHeld, TimeSpan.FromSeconds(10)));
        Assert.Equal(1, StartCount);
        controller.Dispose();
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task HostKeepsItsDatabaseUntilTheLastParserCallbackAndSessionClose(bool outlastBudget)
    {
        WithGame();
        using var directory = new TempDirectory("HostDrain");
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        var path = directory.Combine("host.db");
        var sink = new FinalWriteSink(new GatedSink(entered, release));
        var services = Services() with { Settings = null, Sessions = null, Database = null, Sink = sink };
        using var host = CollectorHost.Open(path, _database.Clock, capture: services);
        sink.Write = () => host.Settings.SetSetting("test.parser_tail", "true");

        var sessionId = host.Capture.Start().CaptureSessionId!;
        Source.PushOpcode(1);
        Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
        Source.PushOpcode(2);
        var stopping = Task.Run(host.Dispose);
        try
        {
            Assert.True(SpinWait.SpinUntil(() => host.Capture.State == CaptureControllerState.Faulted,
                TimeSpan.FromSeconds(10)));
            if (outlastBudget)
            {
                await Assert.ThrowsAsync<TimeoutException>(() => stopping);
                Assert.False(host.DatabaseClosed.IsCompleted);
            }
            else
            {
                Assert.False(stopping.IsCompleted);
            }
            Assert.True(services.Ownership.IsHeld);
        }
        finally
        {
            release.Set();
        }

        if (!outlastBudget) await stopping.WaitAsync(TimeSpan.FromSeconds(10));
        await host.DatabaseClosed.WaitAsync(TimeSpan.FromSeconds(10));
        Assert.False(services.Ownership.IsHeld);
        Assert.Equal(new[] { "started", "stopped:UserStop" }, _lifecycle.Events);
        using var database = SqliteDatabase.Open(path, _database.Clock);
        Assert.Equal("true", new SettingsRepository(database, _database.Clock).GetSetting("test.parser_tail"));
        var session = new CaptureSessionRepository(database).Get(sessionId)!;
        Assert.NotNull(session.EndedAtUtc);
        Assert.Equal(CaptureEndReason.UserStop, session.EndReason);
    }

    [Fact]
    public async Task ABlockedLivePipelineCannotHoldHostShutdownPastItsDeadline()
    {
        WithGame();
        using var directory = new TempDirectory("PipelineDrain");
        using var blocked = new NextReadGate();
        var path = directory.Combine("host.db");
        var services = Services() with { Settings = null, Sessions = null, Database = null };
        using var host = CollectorHost.Open(path, _database.Clock, capture: services,
            profileSelector: _ => new ProfileSelection(ProfileCompatibilityStatus.Unsupported,
                ProfileBinding.FailClosed, null, Region.Cn, DeclaredCapture.CnBuild, "synthetic drain"));
        host.Settings.SetSetting(CaptureController.AllowWithoutProfileSetting, "true");
        var sessionId = host.Capture.Start().CaptureSessionId!;

        // Hold the real parser gate, including across the final write. Taking that gate
        // synchronously in StopSharedCalibration would prevent even the first stop attempt.
        blocked.PauseNextRead();
        var writing = Task.Run(() => host.LiveProtocol!.ApplyCandidateSettings(null, () =>
        {
            blocked.Pass("pipeline persistence");
            host.Settings.SetSetting("test.pipeline_tail", "true");
        }));
        try
        {
            Assert.True(blocked.Entered.Wait(TimeSpan.FromSeconds(5)));
            var stopping = Task.Run(host.Dispose);
            await Assert.ThrowsAsync<TimeoutException>(() => stopping.WaitAsync(TimeSpan.FromSeconds(13)));
            Assert.True(stopping.IsCompleted);
            Assert.False(host.DatabaseClosed.IsCompleted);
            Assert.True(services.Ownership.IsHeld);
        }
        finally
        {
            blocked.Release();
            await writing.WaitAsync(TimeSpan.FromSeconds(10));
            await host.DatabaseClosed.WaitAsync(TimeSpan.FromSeconds(10));
        }

        Assert.False(services.Ownership.IsHeld);
        using var database = SqliteDatabase.Open(path, _database.Clock);
        Assert.Equal("true", new SettingsRepository(database, _database.Clock).GetSetting("test.pipeline_tail"));
        Assert.Equal(CaptureEndReason.UserStop, new CaptureSessionRepository(database).Get(sessionId)!.EndReason);
    }

    private sealed class FinalWriteSink(GatedSink gate) : Protocol.Decoded.IDecodedMessageSink
    {
        public Action Write { get; set; } = null!;

        public void Accept(Protocol.Decoded.DecodedMessage message)
        {
            gate.Accept(message);
            Write();
        }
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void TemporarySignaturePauseSurvivesFailedStartupOnlyForThatGame(bool replaceGame)
    {
        WithGame();
        var notice = CollectorTexts.CaptureOodleTemporarySignaturePaused();
        var failed = new FakeCaptureSource
        {
            StartFailure = new CollectorException(ErrorCodes.Internal, CollectorTexts.CaptureStartMonitorFailed()),
            SignatureUse = OodleSignatureUse.None with { Notice = notice },
        };
        var first = true;
        using var controller = new CaptureController(Services() with
        {
            SourceFactory = () =>
            {
                if (!first) return CreateSource();
                first = false;
                return failed;
            },
        });

        Assert.Throws<CollectorException>(() => controller.Start());
        var snapshot = controller.Snapshot();
        Assert.Contains(notice, snapshot.Warnings);
        Assert.Null(snapshot.OodleSignature.Source);

        if (replaceGame)
        {
            _processes.Clear();
            _processes.Add(GameProcessLocator.Dx11ProcessName, 4321, DateTimeOffset.UnixEpoch.AddMinutes(1),
                DeclaredCapture.CnExecutable);
            Assert.DoesNotContain(notice, controller.Snapshot().Warnings);
        }

        Assert.DoesNotContain(notice, controller.Start().Warnings);
        Assert.DoesNotContain(notice, controller.Stop().Warnings);
    }

    private void WithGame()
    {
        _processes.Add(GameProcessLocator.Dx11ProcessName, 4321, DateTimeOffset.UnixEpoch, DeclaredCapture.CnExecutable);
        _tcp.With(4321, "192.168.31.77");
    }

    private void AddSecondGame()
    {
        _processes.Add(GameProcessLocator.Dx11ProcessName, 9876, DateTimeOffset.UnixEpoch.AddMinutes(1),
            @"D:\SdoA\Other\game\ffxiv_dx11.exe");
        _tcp.With(9876, "192.168.31.77");
    }

    private CaptureController Build() => new(Services());

    private ICaptureSource CreateSource()
    {
        var source = new FakeCaptureSource { StartFailure = _startFailure };
        _sources.Add(source);
        return source;
    }

    private CaptureServices Services() =>
        DeclaredCapture.Services(_database, _settings, _processes, _adapters, _tcp, CreateSource) with
        {
            Profile = _profile,
            Sink = _sink,
            Lifecycle = _lifecycle,
        };
}
