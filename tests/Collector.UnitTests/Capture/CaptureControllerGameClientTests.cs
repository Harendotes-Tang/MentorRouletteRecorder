using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Storage.Repositories;
using static MentorRecorder.Collector.UnitTests.DeclaredCapture;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Which game client the controller follows: the explicit choice between several clients, switching to another,
/// the chosen client exiting or coming back, and a process listing that fails for a moment. The rest of the state
/// machine is in <see cref="CaptureControllerTests"/>, whose fixture this copies.
/// </summary>
public sealed class CaptureControllerGameClientTests : IDisposable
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

    public CaptureControllerGameClientTests()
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

    [Fact]
    public void FollowStopsCaptureWhenTheGameExits()
    {
        _settings.SetSetting(CaptureController.FollowGameSetting, "true");
        WithGame();
        using var controller = Build();
        controller.Start();
        Assert.Equal(CaptureControllerState.Running, controller.State);

        // The game is gone from the next listing; nothing else changes.
        _processes.Clear();
        controller.Poll();

        Assert.Equal(CaptureControllerState.Idle, controller.State);
        Assert.Equal(1, StopCount);
        Assert.Contains("stopped:ProcessExit", _lifecycle.Events);
    }

    [Fact]
    public void AFailedProcessListingNeitherStopsTheCaptureNorDropsTheSelection()
    {
        WithGame();
        AddSecondGame();
        using var controller = Build();
        var choice = controller.Snapshot().Game.Processes.Single(p => p.ProcessId == 4321);
        controller.SelectGameProcess(choice.ProcessId, choice.Token);
        controller.Poll();
        var session = controller.Snapshot().CaptureSessionId;
        Assert.Equal(CaptureControllerState.Running, controller.State);

        _processes.Fails = true;
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(0, StopCount);

        _processes.Fails = false;
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(session, controller.Snapshot().CaptureSessionId);
        Assert.False(controller.Snapshot().Game.SelectionRequired);
        Assert.Equal(1, StartCount);
    }

    [Fact]
    public void AMomentarilyUnreadableStartTimeDoesNotStopTheCapture()
    {
        WithGame();
        using var controller = Build();
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);

        _processes.Clear();
        _processes.Add(GameProcessLocator.Dx11ProcessName, 4321, path: CnExecutable,
            startUnreadable: true);
        controller.Poll();

        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(0, StopCount);
    }

    [Fact]
    public void TheSameClientReturningAfterAMissedListingIsRecordedAgainWithoutAChoice()
    {
        WithGame();
        AddSecondGame();
        using var controller = Build();
        var choice = controller.Snapshot().Game.Processes.Single(p => p.ProcessId == 4321);
        controller.SelectGameProcess(choice.ProcessId, choice.Token);
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);

        _processes.Clear();
        AddSecondGame();
        controller.Poll();
        Assert.Equal(1, StopCount);

        _processes.Clear();
        WithGame();
        AddSecondGame();
        Assert.False(controller.Snapshot().Game.SelectionRequired);
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(2, StartCount);
        Assert.Equal(4321, Source.LastOptions!.ProcessId);
    }

    [Fact]
    public void WithEveryClientClosedStartingIsTheOrdinaryRetryableRefusal()
    {
        WithGame();
        using var controller = Build();
        controller.Poll();
        _processes.Clear();
        controller.Poll();

        var game = controller.Snapshot().Game;
        Assert.Equal("EXITED", game.SelectionReason);
        Assert.False(game.SelectionRequired);
        var error = Assert.Throws<CollectorException>(() => controller.Start());
        Assert.Equal(ErrorCodes.FfxivNotRunning, error.Code);
        Assert.True(error.Retryable);
        Assert.Contains("未找到正在运行", error.Message, StringComparison.Ordinal);
    }

    [Fact]
    public void StartingWhileAChoiceIsPendingIsRetryableOnceTheChoiceIsMade()
    {
        WithGame();
        AddSecondGame();
        using var controller = Build();

        var error = Assert.Throws<CollectorException>(() => controller.Start());

        Assert.Equal(ErrorCodes.FfxivNotRunning, error.Code);
        Assert.True(error.Retryable);
        Assert.Equal(0, StartCount);
    }

    /// <summary>
    /// The chosen client exits while the old capture is being stopped. The old client must not
    /// quietly come back on the next poll (mid-connection, so undecodable): the switch the user
    /// asked for stands, and with its target gone a new choice is asked for.
    /// </summary>
    [Fact]
    public void ASwitchWhoseTargetExitsWhileTheOldCaptureStopsDoesNotResumeTheOldClient()
    {
        WithGame();
        var lifecycle = new CallbackLifecycleListener();
        using var controller = new CaptureController(Services() with { Lifecycle = lifecycle });
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        AddSecondGame();
        var choice = controller.Snapshot().Game.Processes.Single(p => p.ProcessId == 9876);
        lifecycle.OnStopped = () =>
        {
            _processes.Clear();
            WithGame();
        };

        var error = Assert.Throws<CollectorException>(() => controller.SelectGameProcess(choice.ProcessId, choice.Token));
        Assert.Equal(ErrorCodes.FfxivNotRunning, error.Code);
        Assert.Equal(1, StopCount);

        controller.Poll();
        Assert.Equal(1, StartCount);
        var game = controller.Snapshot().Game;
        Assert.Equal("EXITED", game.SelectionReason);
        Assert.True(game.SelectionRequired);
        Assert.Equal(4321, Assert.Single(game.Processes).ProcessId);
    }

    /// <summary>
    /// A validation session that takes the capture in the instant the old capture released it
    /// must not leave the switch half done: the old capture is already stopped, so the choice is
    /// committed and the validation (and every later capture) follows the new client.
    /// </summary>
    [Fact]
    public void AValidationStartingWhileTheOldCaptureStopsFollowsTheNewChoice()
    {
        WithGame();
        var services = Services();
        IDisposable? validation = null;
        var armed = false;
        var status = new CallbackStatusListener((_, message) =>
        {
            if (armed && validation is null && message == "抓包已停止。")
                validation = services.Ownership.Acquire();
        });
        using var controller = new CaptureController(services with { StatusListener = status });
        controller.Poll();
        AddSecondGame();
        var choice = controller.Snapshot().Game.Processes.Single(p => p.ProcessId == 9876);

        armed = true;
        controller.SelectGameProcess(choice.ProcessId, choice.Token);

        Assert.NotNull(validation);
        Assert.Equal(9876, controller.RescanGame().ProcessId);
        validation!.Dispose();
        controller.Poll();
        Assert.Equal(9876, Source.LastOptions!.ProcessId);
    }

    private sealed class CallbackLifecycleListener : ICaptureLifecycleListener
    {
        public Action? OnStopped { get; set; }
        public void OnCaptureStarted(string captureSessionId) { }
        public void OnCaptureStopped(string captureSessionId, CaptureEndReason reason) => OnStopped?.Invoke();
    }

    private sealed class CallbackStatusListener(Action<CaptureDiagnosticsSnapshot, string> callback) : ICaptureStatusListener
    {
        public void OnCaptureStatusChanged(CaptureDiagnosticsSnapshot snapshot, string message) => callback(snapshot, message);
    }

    [Fact]
    public void MultipleClientsWaitForAnExplicitChoice()
    {
        WithGame();
        AddSecondGame();
        using var controller = Build();
        controller.Poll();
        var game = controller.Snapshot().Game;
        Assert.True(game.SelectionRequired);
        Assert.Equal("MULTIPLE", game.SelectionReason);
        Assert.Null(game.ProcessId);
        Assert.Equal(0, StartCount);
        var choice = game.Processes.Single(p => p.ProcessId == 9876);
        controller.SelectGameProcess(choice.ProcessId, choice.Token);
        controller.Poll();
        Assert.Equal(9876, Source.LastOptions!.ProcessId);
        Assert.Equal(@"D:\SdoA\Other\game\ffxiv_dx11.exe", Source.LastOptions.GameExecutablePath);
        Assert.False(controller.Snapshot().Game.SelectionRequired);
    }

    [Fact]
    public void OpeningAnotherClientDoesNotRetargetTheRunningSession()
    {
        WithGame();
        using var controller = Build();
        controller.Poll();
        var session = controller.Snapshot().CaptureSessionId;
        AddSecondGame();
        controller.Poll();
        Assert.Equal(session, controller.Snapshot().CaptureSessionId);
        Assert.Equal(4321, controller.Snapshot().Game.ProcessId);
        Assert.Equal(1, StartCount);
    }

    [Fact]
    public void SelectedClientExitStopsEvenWhenAnotherClientRemains()
    {
        WithGame();
        using var controller = Build();
        controller.Poll();
        _processes.Clear();
        AddSecondGame();
        controller.Poll();
        controller.Poll();
        Assert.Equal(1, StartCount);
        Assert.Equal(1, StopCount);
        Assert.Equal(CaptureControllerState.Idle, controller.State);
        Assert.Equal("EXITED", controller.Snapshot().Game.SelectionReason);
        Assert.Contains("stopped:ProcessExit", _lifecycle.Events);
        var choice = Assert.Single(controller.Snapshot().Game.Processes);
        controller.SelectGameProcess(choice.ProcessId, choice.Token);
        controller.Poll();
        Assert.Equal(2, StartCount);
        Assert.Equal(9876, Source.LastOptions!.ProcessId);
    }

    [Theory]
    [InlineData(false, false)]
    [InlineData(false, true)]
    [InlineData(true, false)]
    [InlineData(true, true)]
    public void ASingleRestartEndsTheOldSessionEvenWhenStatusAlreadySelectedTheNewClient(bool reusedPid, bool refreshFirst)
    {
        WithGame();
        using var controller = Build();
        controller.Poll();
        var old = Assert.Single(controller.Snapshot().Game.Processes);
        var oldSession = controller.Snapshot().CaptureSessionId;
        var nextPid = reusedPid ? 4321 : 4322;
        _processes.Clear();
        _processes.Add(GameProcessLocator.Dx11ProcessName, nextPid, DateTimeOffset.UnixEpoch.AddMinutes(1),
            CnExecutable);
        _tcp.With(nextPid, "192.168.31.77");
        if (refreshFirst) Assert.Equal(nextPid, controller.Snapshot().Game.ProcessId);
        controller.Poll();
        Assert.Equal(1, StopCount);
        Assert.False(controller.Snapshot().Game.SelectionRequired);
        Assert.Equal(CaptureControllerState.Idle, controller.State);
        Assert.Contains("stopped:ProcessExit", _lifecycle.Events);
        var error = Assert.Throws<CollectorException>(() => controller.SelectGameProcess(4321, old.Token));
        Assert.Equal(ErrorCodes.FfxivNotRunning, error.Code);
        Assert.Equal(1, StartCount);
        controller.Poll();
        Assert.Equal(2, StartCount);
        Assert.Equal(nextPid, Source.LastOptions!.ProcessId);
        Assert.NotEqual(oldSession, controller.Snapshot().CaptureSessionId);
        Assert.Equal(new[] { "started", "stopped:ProcessExit", "started" }, _lifecycle.Events);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void AnExplicitSingleClientChoiceContinuesAfterACompleteExitWhenFollowIsEnabled(bool followEnabled)
    {
        _settings.SetSetting(CaptureController.FollowGameSetting, followEnabled ? "true" : "false");
        WithGame();
        using var controller = Build();
        var original = Assert.Single(controller.Snapshot().Game.Processes);
        controller.SelectGameProcess(original.ProcessId, original.Token);
        controller.Start();
        _processes.Clear();
        controller.Poll();
        Assert.Equal(1, StopCount);
        Assert.Equal("EXITED", controller.Snapshot().Game.SelectionReason);
        controller.Poll();
        _processes.Add(GameProcessLocator.Dx11ProcessName, 4322, DateTimeOffset.UnixEpoch.AddMinutes(1),
            CnExecutable);
        _tcp.With(4322, "192.168.31.77");
        controller.Poll();
        Assert.False(controller.Snapshot().Game.SelectionRequired);
        Assert.Equal(followEnabled ? 2 : 1, StartCount);
        if (!followEnabled) controller.Start();
        Assert.Equal(4322, Source.LastOptions!.ProcessId);
    }

    [Fact]
    public void SwitchingEndsTheOldSessionBeforeStartingTheNewOne()
    {
        WithGame();
        using var controller = Build();
        controller.Poll();
        var oldSession = controller.Snapshot().CaptureSessionId;
        AddSecondGame();
        var choice = controller.Snapshot().Game.Processes.Single(p => p.ProcessId == 9876);
        controller.SelectGameProcess(choice.ProcessId, choice.Token);
        Assert.Equal(1, StopCount);
        Assert.Contains("stopped:UserStop", _lifecycle.Events);
        controller.Poll();
        Assert.NotEqual(oldSession, controller.Snapshot().CaptureSessionId);
        Assert.Equal(9876, Source.LastOptions!.ProcessId);
        Assert.Equal(2, StartCount);
    }

    [Fact]
    public void AStaleChoiceDoesNotStopAHealthyCapture()
    {
        WithGame();
        using var controller = Build();
        controller.Poll();
        AddSecondGame();
        var choice = controller.Snapshot().Game.Processes.Single(p => p.ProcessId == 9876);
        _processes.Clear();
        WithGame();
        Assert.Throws<CollectorException>(() => controller.SelectGameProcess(choice.ProcessId, choice.Token));
        Assert.Equal(0, StopCount);
        Assert.Equal(4321, Source.LastOptions!.ProcessId);
    }

    [Fact]
    public void LegacyPidOverrideCannotMixOneClientsProfileWithAnotherClientsTraffic()
    {
        WithGame();
        using var controller = Build();
        Assert.Throws<CollectorException>(() => controller.Start(processId: 9876));
        Assert.Equal(0, StartCount);
    }

    private void AddSecondGame()
    {
        _processes.Add(GameProcessLocator.Dx11ProcessName, 9876, DateTimeOffset.UnixEpoch.AddMinutes(1),
            @"D:\SdoA\Other\game\ffxiv_dx11.exe");
        _tcp.With(9876, "192.168.31.77");
    }

    [Fact]
    public void ValidationOwnershipPreventsChangingTheClient()
    {
        WithGame();
        var services = Services();
        using var controller = new CaptureController(services);
        Assert.Equal(4321, controller.RescanGame().ProcessId);
        AddSecondGame();
        var choice = controller.Snapshot().Game.Processes.Single(p => p.ProcessId == 9876);
        using var validation = services.Ownership.Acquire();
        var error = Assert.Throws<CollectorException>(() => controller.SelectGameProcess(choice.ProcessId, choice.Token));
        Assert.Equal(ErrorCodes.CaptureAlreadyRunning, error.Code);
        Assert.Equal(4321, controller.RescanGame().ProcessId);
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
            Lifecycle = _lifecycle,
            StatusListener = _status,
        };

    public void Dispose()
    {
        foreach (var source in _sources)
        {
            source.Dispose();
        }

        _database.Dispose();
    }
}
