using System.Buffers.Binary;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Texts;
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
/// The controller's state machine, driven end to end with a fake source on a machine that has
/// neither Npcap nor the game.
///
/// Every refusal asserted here is a documented contract error rather than a capture that starts
/// and silently observes nothing, which would leave the user believing runs were being recorded.
///
/// The card the capture binds to, how losses reach the lifecycle listener, which game client is followed and how a
/// capture whose parser is still busy is released are in their own <c>CaptureController*Tests</c> classes, and the
/// follow poll is in <see cref="CaptureControllerFollowTests"/>.
/// </summary>
public sealed class CaptureControllerTests : IDisposable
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
    private CollectorException? _startFailure;
    private string? _faultDuringStart;
    private UserText? _faultTextDuringStart;

    public CaptureControllerTests()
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
    public void ReportsUnavailable_WhenNpcapIsMissing()
    {
        _npcap = new FakeNpcapEnvironment();
        using var controller = Build();

        var snapshot = controller.Snapshot();

        Assert.Equal(CaptureControllerState.Unavailable, snapshot.State);
        Assert.Equal(CaptureState.Stopped, snapshot.ContractState);
        Assert.False(snapshot.Npcap.Installed);
        Assert.Equal("UNAVAILABLE", CaptureWire.LastErrorCode(snapshot));
    }

    [Fact]
    public void RefusesToStart_WithoutNpcap()
    {
        _npcap = new FakeNpcapEnvironment();
        WithGame();
        using var controller = Build();

        var error = Assert.Throws<CollectorException>(() => controller.Start());

        Assert.Equal(ErrorCodes.NpcapMissing, error.Code);
        Assert.Equal(0, StartCount);
    }

    [Fact]
    public void RefusesToStart_WhenTheGameIsNotRunning()
    {
        using var controller = Build();

        var error = Assert.Throws<CollectorException>(() => controller.Start());

        Assert.Equal(ErrorCodes.FfxivNotRunning, error.Code);
        Assert.True(error.Retryable);
        Assert.Equal(0, StartCount);
    }

    [Fact]
    public void RefusesToStart_WhenTheProfileIsNotVerified()
    {
        _profile = new FakeProfileStatusProvider(ProfileStatus.None);
        WithGame();
        using var controller = Build();

        // Fail-closed, exactly as contracts/error-codes.md requires: no profile means no
        // capture at all, not a capture that records nothing.
        var error = Assert.Throws<CollectorException>(() => controller.Start());

        Assert.Equal(ErrorCodes.ProfileUnsupported, error.Code);
        Assert.Equal(0, StartCount);
    }

    [Fact]
    public void StartsInDiagnosticsOnlyMode_WhenTheOperatorOptedIn()
    {
        _profile = new FakeProfileStatusProvider(ProfileStatus.None);
        _settings.SetSetting(CaptureController.AllowWithoutProfileSetting, "true");
        WithGame();
        using var controller = Build();

        var snapshot = controller.Start();

        // The opt-in exists for the live-validation pass that has to happen before any
        // profile can be written. It buys packet counters and nothing else: the profile is
        // still NONE, so nothing is parsed and nothing is recorded.
        Assert.Equal(CaptureControllerState.Running, snapshot.State);
        Assert.Equal(ProfileStatus.None, snapshot.Profile.Status);
        Assert.Contains(snapshot.Warnings, warning => warning.Chinese.Contains("暂时不能自动记录", StringComparison.Ordinal));
    }

    [Fact]
    public void StartsCountsAndStops()
    {
        WithGame();
        using var controller = Build();

        var started = controller.Start();
        Assert.Equal(CaptureControllerState.Running, started.State);
        Assert.Equal(CaptureState.Running, started.ContractState);
        Assert.Equal("wifi", started.AdapterId);
        Assert.Equal(4321, started.Game.ProcessId);
        Assert.Equal(1, StartCount);
        Assert.Equal(new[] { "started" }, _lifecycle.Events);

        Source.PushOpcode(0x0142, payloadLength: 8);
        Source.PushOpcode(0x0142);
        Source.PushRaw(new byte[] { 1, 2, 3 });

        var running = WaitFor(controller, snapshot => snapshot.PacketsObserved == 3);
        Assert.Equal(2, running.MessagesDecoded);
        Assert.Equal(1, running.DecodeErrors);
        Assert.Equal(0, running.DroppedCount);
        Assert.Equal(1, running.ConnectionCount);

        var stopped = controller.Stop();
        Assert.Equal(CaptureControllerState.Idle, stopped.State);
        Assert.Equal(1, StopCount);
        Assert.Equal(new[] { "started", "stopped:UserStop" }, _lifecycle.Events);
    }

    [Fact]
    public void RefusesASecondStartWhileRunning()
    {
        WithGame();
        using var controller = Build();
        controller.Start();

        var error = Assert.Throws<CollectorException>(() => controller.Start());

        Assert.Equal(ErrorCodes.CaptureAlreadyRunning, error.Code);
        Assert.Equal(1, StartCount);
    }

    [Fact]
    public void RefusesToStopWhenNothingIsRunning()
    {
        using var controller = Build();

        Assert.Equal(ErrorCodes.CaptureNotRunning, Assert.Throws<CollectorException>(controller.Stop).Code);
    }

    [Fact]
    public void WritesAndClosesACaptureSessionRow()
    {
        WithGame();
        var sessions = new CaptureSessionRepository(_database.Database);
        using var controller = Build();

        var started = controller.Start();
        var open = sessions.Get(started.CaptureSessionId!);
        Assert.NotNull(open);
        Assert.Null(open!.EndedAtUtc);
        Assert.Equal("wifi", open.AdapterId);
        Assert.Equal(Region.Cn, open.Region);
        Assert.Equal("2024.06.18.0000.0000", open.GameBuild);

        controller.Stop();

        var closed = sessions.Get(started.CaptureSessionId!);
        Assert.NotNull(closed!.EndedAtUtc);
        Assert.Equal(CaptureEndReason.UserStop, closed.EndReason);
    }

    [Fact]
    public void AMonitorFaultEndsTheSessionAsAnError()
    {
        WithGame();
        using var controller = Build();
        var started = controller.Start();

        Source.Fault("模拟的监视器故障");

        var snapshot = WaitFor(controller, current => current.State == CaptureControllerState.Faulted);
        Assert.Equal(CaptureState.Failed, snapshot.ContractState);
        Assert.Equal(ErrorCodes.Internal, snapshot.LastErrorCode);
        Assert.Contains("stopped:Error", _lifecycle.Events);

        var sessions = new CaptureSessionRepository(_database.Database);
        Assert.Equal(CaptureEndReason.Error, sessions.Get(started.CaptureSessionId!)!.EndReason);
    }

    [Fact]
    public void ASinkFailureEndsTheSessionInsteadOfSilentlyLosingLaterMessages()
    {
        WithGame();
        _sink = new AlwaysThrowingSink();
        using var controller = Build();
        var started = controller.Start();

        Source.PushOpcode(0x0142);

        var snapshot = WaitFor(controller, current => current.State == CaptureControllerState.Faulted);
        Assert.Equal(CaptureState.Failed, snapshot.ContractState);
        Assert.Equal(ErrorCodes.Internal, snapshot.LastErrorCode);
        Assert.Contains("漏记", snapshot.LastErrorMessage ?? string.Empty, StringComparison.Ordinal);
        Assert.Contains("stopped:Error", _lifecycle.Events);

        var sessions = new CaptureSessionRepository(_database.Database);
        Assert.Equal(CaptureEndReason.Error, sessions.Get(started.CaptureSessionId!)!.EndReason);
    }

    /// <summary>A failed lifecycle marker must stop capture even when no later packet can expose the failure.</summary>
    [Theory]
    [InlineData("connection")]
    [InlineData("direction")]
    public void AFailedLossCallbackEndsTheSessionWithoutWaitingForAnotherPacket(string loss)
    {
        WithGame();
        using var controller = new CaptureController(Services() with
        {
            Lifecycle = new ThrowingLossLifecycle(loss),
        });
        var started = controller.Start();
        var source = Source;

        if (loss == "connection") source.PushConnectionClosed();
        else source.PushDirectionDamaged(1, MessageDirection.Inbound);

        // The marker is the final source callback. Teardown must run off the queue worker
        // rather than try to join that worker from inside the failing lifecycle listener.
        var snapshot = WaitFor(controller, current => current.State == CaptureControllerState.Faulted);
        Assert.Equal(CaptureState.Failed, snapshot.ContractState);
        Assert.Equal(ErrorCodes.Internal, snapshot.LastErrorCode);
        Assert.False(source.IsRunning);
        Assert.Equal(1, source.StopCount);
        Assert.Equal(CaptureEndReason.Error,
            new CaptureSessionRepository(_database.Database).Get(started.CaptureSessionId!)!.EndReason);
    }

    /// <summary>
    /// The overflow report, delivered on the parser thread before the next surviving message, has
    /// the same fatal storage boundary as a queued marker.
    /// </summary>
    [Fact]
    public void AFailedOverflowCallbackStopsTheSourceAndReleasesTheSession()
    {
        WithGame();
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        _sink = new GatedSink(entered, release);
        _settings.SetSetting(CaptureController.QueueCapacitySetting,
            DecodedMessageQueue.MinCapacity.ToString(System.Globalization.CultureInfo.InvariantCulture));
        using var controller = new CaptureController(Services() with
        {
            Lifecycle = new ThrowingLossLifecycle("overflow"),
        });
        var started = controller.Start();
        var source = Source;
        try
        {
            source.PushOpcode(1);
            Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
            for (var i = 0; i <= DecodedMessageQueue.MinCapacity; i++) source.PushOpcode(2);
            release.Set();
            Assert.True(SpinWait.SpinUntil(
                () => controller.State != CaptureControllerState.Running, TimeSpan.FromSeconds(5)));
        }
        finally
        {
            release.Set();
        }

        var snapshot = WaitFor(controller, current => current.State == CaptureControllerState.Faulted);
        Assert.Equal(ErrorCodes.Internal, snapshot.LastErrorCode);
        Assert.False(source.IsRunning);
        Assert.Equal(1, source.StopCount);
        Assert.Equal(CaptureEndReason.Error,
            new CaptureSessionRepository(_database.Database).Get(started.CaptureSessionId!)!.EndReason);
    }

    [Fact]
    public void CanRestartAfterAFault()
    {
        WithGame();
        using var controller = Build();
        controller.Start();
        Source.Fault("模拟的监视器故障");
        WaitFor(controller, current => current.State == CaptureControllerState.Faulted);

        Assert.Equal(CaptureControllerState.Running, controller.Start().State);
    }

    [Fact]
    public void PropagatesAStartFailureAndStaysIdle()
    {
        WithGame();
        _startFailure = new CollectorException(ErrorCodes.NpcapMissing, "无法打开网卡。");
        using var controller = Build();

        Assert.Equal(ErrorCodes.NpcapMissing, Assert.Throws<CollectorException>(() => controller.Start()).Code);
        Assert.Equal(CaptureControllerState.Idle, controller.State);
        Assert.Equal(ErrorCodes.NpcapMissing, controller.Snapshot().LastErrorCode);
        Assert.Equal(new[] { "started", "stopped:Error" }, _lifecycle.Events);

        Assert.Empty(new CaptureSessionRepository(_database.Database).ListOpen(transaction: null));
    }

    [Fact]
    public void AnImmediateFaultCannotBeOverwrittenByTheRunningTransition()
    {
        WithGame();
        _faultDuringStart = "模拟的启动回调故障";
        using var controller = Build();

        var error = Assert.Throws<CollectorException>(() => controller.Start());

        Assert.Equal(ErrorCodes.Internal, error.Code);
        Assert.Contains("启动回调故障", error.Message, StringComparison.Ordinal);
        // Faulted, not Idle: the retry waits out the fault back-off (audit 2026-10-20, A1-2).
        Assert.Equal(CaptureControllerState.Faulted, controller.State);
        Assert.Equal(new[] { "started", "stopped:Error" }, _lifecycle.Events);
        Assert.Empty(new CaptureSessionRepository(_database.Database).ListOpen(transaction: null));
    }

    /// <summary>
    /// A fault the catalogue words, raised while Start is still running, refuses that start with its
    /// own reference beside the Chinese (contracts/collector-texts.md); a reason worded elsewhere
    /// travels as Chinese alone.
    /// </summary>
    [Fact]
    public void AnImmediateFaultRefusesTheStartWithItsCatalogueText()
    {
        WithGame();
        _faultTextDuringStart = CollectorTexts.CaptureFaultMonitor();
        using var controller = Build();

        var error = Assert.Throws<CollectorException>(() => controller.Start());

        Assert.Equal(ErrorCodes.Internal, error.Code);
        Assert.Equal(CollectorTexts.CaptureFaultMonitor(), error.Text);
        Assert.Equal("抓包监视器报告了致命错误，抓包已停止。详情见本机诊断日志。", error.Message);
        Assert.Equal(CaptureControllerState.Faulted, controller.State);
    }

    [Fact]
    public void MonitorSignatureFailureSurvivesStartupAndDiagnosticExport()
    {
        WithGame();
        _faultTextDuringStart = MachinaCaptureSource.MonitorFailureText(CaptureFailureCategory.OodleSignatureMismatch);
        using var controller = Build();
        Assert.Throws<CollectorException>(() => controller.Start());

        var snapshot = controller.Snapshot();
        Assert.Equal("capture.fault.monitor_oodle", CaptureWire.LastErrorRef(snapshot)?["key"]?.GetValue<string>());
        var report = SanitizedDiagnosticsReport.Build(snapshot, "test", _database.Clock.UtcNow);
        Assert.Equal("capture.fault.monitor_oodle", report["capture"]?["monitor_failure"]?.GetValue<string>());
    }

    [Fact]
    public void AnImmediateFaultWordedOutsideTheCatalogueHasNoReference()
    {
        WithGame();
        _faultDuringStart = "模拟的启动回调故障";
        using var controller = Build();

        var error = Assert.Throws<CollectorException>(() => controller.Start());

        Assert.Null(error.Text);
        Assert.Equal("模拟的启动回调故障", error.Message);
    }

    [Fact]
    public void RefusesVerifiedCapture_WhenTheSessionRowCannotBeWritten()
    {
        WithGame();
        _database.Database.RunInTransaction(transaction =>
        {
            using var drop = _database.Database.CreateCommand();
            drop.Transaction = transaction;
            drop.CommandText = "DROP TABLE capture_sessions;";
            drop.ExecuteNonQuery();
        });
        using var controller = Build();

        var error = Assert.Throws<CollectorException>(() => controller.Start());

        Assert.Equal(ErrorCodes.Internal, error.Code);
        Assert.Equal(CaptureControllerState.Idle, controller.State);
        Assert.Equal(0, StartCount);
        Assert.Empty(_lifecycle.Events);
    }

    [Fact]
    public void PublishesEveryStatusChange()
    {
        WithGame();
        using var controller = Build();

        controller.Start();
        controller.Stop();

        var states = _status.Entries.Select(entry => entry.State).ToArray();
        Assert.Contains(CaptureControllerState.Starting, states);
        Assert.Contains(CaptureControllerState.Running, states);
        Assert.Contains(CaptureControllerState.Idle, states);
    }

    [Fact]
    public void ChoosesTheLibraryOodleModeWhenTheUserSuppliedTheirOwnDll()
    {
        WithGame();
        _settings.SetSetting(CaptureController.OodleLibrarySetting, "\"D:\\\\tools\\\\oo2net_9_win64.dll\"");
        using var controller = Build();

        var snapshot = controller.Start();

        // DEC-OODLE-01: a user-supplied library is preferred because it never touches the
        // game binary, and the disclosure flips with it.
        Assert.Equal(OodleMode.LibraryTcp, snapshot.Oodle);
        Assert.False(snapshot.ReadsGameExecutable);
        Assert.Equal(OodleMode.LibraryTcp, Source.LastOptions!.Oodle);
    }

    [Fact]
    public void DefaultsToTheModeThatReadsTheGameExecutable()
    {
        WithGame();
        using var controller = Build();

        var snapshot = controller.Start();

        Assert.Equal(OodleMode.FfxivTcp, snapshot.Oodle);
        Assert.True(snapshot.ReadsGameExecutable);
    }

    [Fact]
    public void RecoversFromAFaultOnceTheBackOffElapsesInsteadOfStayingFaultedForever()
    {
        // Poll must follow from Faulted as well as Idle, or one transient driver failure ends
        // capture for the lifetime of the process.
        WithGame();
        using var controller = new CaptureController(Services() with
        {
            FaultRetryInterval = TimeSpan.Zero,
        });
        controller.Start();
        Source.Fault("模拟的监视器故障");
        var faulted = WaitFor(controller, snapshot => snapshot.State == CaptureControllerState.Faulted);
        Assert.Equal(ErrorCodes.Internal, faulted.LastErrorCode);

        controller.Poll();

        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(2, _sources.Count);
        // Cleared only by a start that actually succeeded.
        Assert.Null(controller.Snapshot().LastErrorCode);
    }

    [Fact]
    public void ASessionThatFaultsImmediatelyMakesTheBackOffGrowInsteadOfLoopingForever()
    {
        // A monitor that accepts Start and faults half a second later repeats on every
        // back-off, and each attempt copies the game executable into the temp folder until the
        // system drive fills up. The back-off is therefore reset by a session that lasted
        // (HealthySessionMs), not by a start that merely succeeded.
        WithGame();
        long elapsedMs = 0;
        using var controller = new CaptureController(Services() with
        {
            FaultRetryInterval = TimeSpan.FromMilliseconds(40),
            ProcessUptime = () => TimeSpan.FromMilliseconds(Interlocked.Read(ref elapsedMs)),
        });

        controller.Start();
        Source.Fault("模拟的监视器故障");
        WaitFor(controller, snapshot => snapshot.State == CaptureControllerState.Faulted);

        // Advance a monotonic clock: a real 60 ms sleep can overshoot the second 80 ms
        // deadline on a busy machine, making correct backoff look broken.
        Interlocked.Add(ref elapsedMs, 60);
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(2, _sources.Count);

        Source.Fault("模拟的监视器故障");
        WaitFor(controller, snapshot => snapshot.State == CaptureControllerState.Faulted);

        // Second wait is doubled, because the session that just started did not last.
        Interlocked.Add(ref elapsedMs, 60);
        controller.Poll();
        Assert.Equal(CaptureControllerState.Faulted, controller.State);
        Assert.Equal(2, _sources.Count);

        Interlocked.Add(ref elapsedMs, 20);
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(3, _sources.Count);
    }

    /// <summary>
    /// Audit 2026-10-20, A1-2. A start that faults inside the source - on a patch day Oodle's
    /// initialization cannot find its functions in the new executable - went back to Idle and was
    /// retried every thirty seconds for as long as the game ran, each attempt hashing, copying and
    /// loading the 52 MB game executable. It is a fault like one a moment after Start, and backs off
    /// the same way: 30 s, 60 s, 120 s, 240 s, then every five minutes.
    /// </summary>
    [Fact]
    public void AStartThatFaultsInsideTheSourceBacksOffLikeAFaultedSession()
    {
        WithGame();
        _faultDuringStart = "模拟的 Oodle 初始化故障";
        long elapsedMs = 0;
        using var controller = new CaptureController(Services() with
        {
            ProcessUptime = () => TimeSpan.FromMilliseconds(Interlocked.Read(ref elapsedMs)),
        });

        var attempts = new List<long>();
        for (; Interlocked.Read(ref elapsedMs) <= 600_000; Interlocked.Add(ref elapsedMs, 1_000))
        {
            var before = _sources.Count;
            controller.Poll();
            if (_sources.Count != before) attempts.Add(Interlocked.Read(ref elapsedMs));
        }

        Assert.Equal(new long[] { 0, 30_000, 90_000, 210_000, 450_000 }, attempts);
        Assert.Equal(CaptureControllerState.Faulted, controller.State);
        Assert.Equal(ErrorCodes.Internal, controller.Snapshot().LastErrorCode);
        Assert.Empty(new CaptureSessionRepository(_database.Database).ListOpen(transaction: null));
    }

    [Fact]
    public void AFaultIsHeldThroughItsBackOffAndReleasedWhenTheGameExits()
    {
        WithGame();
        using var controller = new CaptureController(Services() with
        {
            FaultRetryInterval = TimeSpan.FromHours(1),
        });
        controller.Start();
        Source.Fault("模拟的监视器故障");
        WaitFor(controller, snapshot => snapshot.State == CaptureControllerState.Faulted);

        controller.Poll();

        // Still faulted, and still explaining itself: a retry storm against a broken driver
        // helps nobody, and the error code has to survive for the diagnostics page.
        Assert.Equal(CaptureControllerState.Faulted, controller.State);
        Assert.Equal(ErrorCodes.Internal, controller.Snapshot().LastErrorCode);
        Assert.Single(_sources);

        // Exiting clears the fault backoff, and the sole restart of the same installation
        // continues without a fresh choice.
        _processes.Clear();
        controller.Poll();
        Assert.Equal(CaptureControllerState.Idle, controller.State);

        _processes.Add(GameProcessLocator.Dx11ProcessName, 4321, DateTimeOffset.UnixEpoch.AddMinutes(1),
            CnExecutable);
        Assert.False(controller.Snapshot().Game.SelectionRequired);
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(2, _sources.Count);
    }

    /// <summary>
    /// The periodic ingress line is what a session that recorded nothing is diagnosed from
    /// afterwards, so it carries every loss that makes a session stop counting as evidence and the
    /// connection counts the MIDSTREAM hint is chosen from.
    /// </summary>
    [Fact]
    public void TheIngressLogLineCarriesDamagedDirectionsAndQueueDrops()
    {
        using var temp = new TempDirectory("IngressLog");
        long elapsedMs = 0;
        using var logger = new Diagnostics.RotatingFileLogger(temp.Path, _database.Clock);
        WithGame();
        using var controller = new CaptureController(Services() with
        {
            Logger = logger,
            ProcessUptime = () => TimeSpan.FromMilliseconds(Interlocked.Read(ref elapsedMs)),
        });
        controller.Start();
        Source.IngressCounters = CaptureIngressCounters.Empty with
        {
            DamagedGameDirections = 3, Handshakes = 5, GameConnections = 4, GameConnectionsNow = 2,
        };
        Interlocked.Add(ref elapsedMs, CaptureController.IngressLogIntervalMs);
        controller.Poll();
        controller.Stop();

        var line = Assert.Single(
            File.ReadAllLines(logger.CurrentPath),
            text => text.Contains("\"ingress_stats\"", StringComparison.Ordinal));
        Assert.Contains("\"damaged_game_directions\":3", line, StringComparison.Ordinal);
        Assert.Contains("\"queue_dropped\":0", line, StringComparison.Ordinal);
        Assert.Contains("\"handshakes\":5", line, StringComparison.Ordinal);
        Assert.Contains("\"game_connections\":4", line, StringComparison.Ordinal);
        Assert.Contains("\"game_connections_now\":2", line, StringComparison.Ordinal);
    }

    /// <summary>
    /// The diagnostics read the two clear counters from the parser in force: the snapshot behind the
    /// report while capture runs, and the closing line of the session once it has stopped.
    /// </summary>
    [Fact]
    public void TheSnapshotAndTheClosingLogLineCarryTheClearCounters()
    {
        using var temp = new TempDirectory("ClearLog");
        using var logger = new Diagnostics.RotatingFileLogger(temp.Path, _database.Clock);
        WithGame();
        using var controller = new CaptureController(Services() with
        {
            Logger = logger,
            ParserStats = new ClearCountingStats(signals: 4, completions: 2),
        });
        controller.Start();

        var snapshot = controller.Snapshot();
        Assert.Equal(4, snapshot.DutyClearSignalCount);
        Assert.Equal(2, snapshot.DutyClearCompletionCount);

        controller.Stop();
        var line = Assert.Single(
            File.ReadAllLines(logger.CurrentPath),
            text => text.Contains("\"session_closed\"", StringComparison.Ordinal));
        Assert.Contains("\"duty_clear_signals\":4", line, StringComparison.Ordinal);
        Assert.Contains("\"duty_clear_completions\":2", line, StringComparison.Ordinal);
    }

    /// <summary>
    /// Review 2026-12-16, M6. The parser statistics and the run state take the live pipeline's gate, which a database
    /// write holds through an fsync or a busy retry. Read under the controller's gate, that wait reached the decode
    /// thread - it takes the controller's gate for each decoded IPC segment while it holds the reassembly lock - and
    /// through it the Npcap reader. A status read waiting on the pipeline must leave decoded messages free to pass.
    /// </summary>
    [Fact]
    public async Task AStatusReadWaitingOnThePipelineDoesNotHoldUpDecodedMessages()
    {
        WithGame();
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        var stats = new BlockingStats(entered, release);
        using var controller = new CaptureController(Services() with { ParserStats = stats });
        controller.Start();

        stats.Block = true;
        var reading = Task.Run(controller.Snapshot);
        try
        {
            Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
            var decoded = Task.Run(() => Source.PushOpcode(1));
            Assert.Same(decoded, await Task.WhenAny(decoded, Task.Delay(TimeSpan.FromSeconds(2))));
        }
        finally
        {
            stats.Block = false;
            release.Set();
        }

        await reading.WaitAsync(TimeSpan.FromSeconds(5));
        controller.Stop();
    }

    /// <summary>Parser statistics whose reading waits, while <see cref="Block"/> is set, as one behind a busy pipeline would.</summary>
    private sealed class BlockingStats(ManualResetEventSlim entered, ManualResetEventSlim release) : IParserStats
    {
        public volatile bool Block;

        public long ParseOkCount
        {
            get
            {
                if (!Block) return 0;
                entered.Set();
                release.Wait(TimeSpan.FromSeconds(10));
                return 0;
            }
        }

        public long ParseFailCount => 0;
        public long DuplicateCount => 0;
        public long IgnoredCount => 0;
        public DateTimeOffset? LastValidEventAtUtc => null;
        public long DutyClearSignalCount => 0;
        public long DutyClearCompletionCount => 0;
    }

    /// <summary>Parser statistics of a parser that has seen the clear signal.</summary>
    private sealed class ClearCountingStats(long signals, long completions) : IParserStats
    {
        public long ParseOkCount => 0;
        public long ParseFailCount => 0;
        public long DuplicateCount => 0;
        public long IgnoredCount => 0;
        public DateTimeOffset? LastValidEventAtUtc => null;
        public long DutyClearSignalCount => signals;
        public long DutyClearCompletionCount => completions;
    }

    [Fact]
    public void HonoursTheConfiguredQueueCapacity()
    {
        WithGame();
        _settings.SetSetting(CaptureController.QueueCapacitySetting, "8192");
        using var controller = Build();

        Assert.Equal(8192, controller.Start().QueueCapacity);
    }

    [Fact]
    public void ClampsAnAbsurdQueueCapacity()
    {
        WithGame();
        _settings.SetSetting(CaptureController.QueueCapacitySetting, "1");
        using var controller = Build();

        Assert.Equal(DecodedMessageQueue.MinCapacity, controller.Start().QueueCapacity);
    }

    [Fact]
    public void SurvivesAMalformedSetting()
    {
        WithGame();
        _settings.SetSetting(CaptureController.QueueCapacitySetting, "{not json");
        _settings.SetSetting(CaptureController.AdapterSetting, "42");
        using var controller = Build();

        // A settings row is user-editable state. Nonsense in it degrades to the default, and
        // never stops capture from starting.
        Assert.Equal(DecodedMessageQueue.DefaultCapacity, controller.Start().QueueCapacity);
    }

    /// <summary>
    /// Review 2026-12-16. A settings store that cannot be read at all is the same as one that holds nonsense: every
    /// setting reads as absent and its default applies. The database failure used to escape every reader - the status
    /// read, and a start after it had committed its source - and it is logged once, not once per read.
    /// </summary>
    [Fact]
    public void AnUnreadableSettingsStoreReadsAsDefaults()
    {
        using var temp = new TempDirectory("SettingsUnreadable");
        using var logger = new Diagnostics.RotatingFileLogger(temp.Path, _database.Clock);
        WithGame();
        using var controller = new CaptureController(Services() with { Logger = logger });
        using (var command = _database.Database.CreateCommand())
        {
            command.CommandText = "ALTER TABLE application_settings RENAME TO application_settings_unreadable;";
            command.ExecuteNonQuery();
        }

        Assert.Equal(DecodedMessageQueue.DefaultCapacity, controller.Snapshot().QueueCapacity);
        Assert.True(controller.FollowGameEnabled);
        Assert.Equal(DecodedMessageQueue.DefaultCapacity, controller.Start().QueueCapacity);
        Assert.Single(File.ReadAllLines(logger.CurrentPath),
            line => line.Contains("\"setting_read_failed\"", StringComparison.Ordinal));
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
            StartFailure = _startFailure,
            FaultDuringStart = _faultDuringStart,
            FaultTextDuringStart = _faultTextDuringStart,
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

    private sealed class AlwaysThrowingSink : IDecodedMessageSink
    {
        public void Accept(DecodedMessage message) =>
            throw new InvalidOperationException("simulated live sink failure");
    }

    private sealed class ThrowingLossLifecycle(string loss) : ICaptureLifecycleListener
    {
        public void OnCaptureStarted(string captureSessionId) { }
        public void OnCaptureStopped(string captureSessionId, CaptureEndReason reason) { }
        public void OnConnectionLost(string captureSessionId) => ThrowIfSelected("connection");
        public void OnDirectionDamaged(string captureSessionId, string connectionKey, MessageDirection direction) =>
            ThrowIfSelected("direction");
        public void OnEventsDropped(string captureSessionId, long droppedCount) => ThrowIfSelected("overflow");

        private void ThrowIfSelected(string reportedLoss)
        {
            if (loss == reportedLoss) throw new IOException("simulated lifecycle storage failure");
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
