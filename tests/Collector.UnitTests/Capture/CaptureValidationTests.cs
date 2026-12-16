using System.Text.Json.Nodes;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Domain;
using static MentorRecorder.Collector.UnitTests.CaptureValidationTestKit;

namespace MentorRecorder.Collector.UnitTests;

public sealed class CaptureValidationTests
{
    [Theory]
    [InlineData("WAITING_GAME")]
    [InlineData("WAITING_IDENTITY")]
    [InlineData("WAITING_ADAPTER")]
    [InlineData("WAITING_CONNECTION_CHECK")]
    public void NotReadyRemainsWaitingWithNoFile(string reason)
    {
        using var db = new TestDatabase();
        var game = reason == "WAITING_GAME" ? GameProcessDetection.NotRunning :
            reason == "WAITING_IDENTITY" ? Game() with { GameBuild = null } : Game();
        using var controller = new CaptureValidationController(db.Path, new(), Services(() => game, tcp: (_, _) => null));
        controller.Start(reason == "WAITING_ADAPTER" ? null : "wifi");
        Until(controller, "reason", reason);
        Assert.Null(controller.Snapshot()["trace_path"]);
    }

    [Fact]
    public void DownAdapterIsNeverUsedEvenWhenExplicitlySelected()
    {
        using var db = new TestDatabase();
        using var controller = new CaptureValidationController(db.Path, new(), Services(() => Game(),
            adapters: new FakeAdapterProvider().Add("wifi", "WiFi", isUp: false, addresses: "192.168.1.2")));
        controller.Start("wifi");
        Until(controller, "reason", "WAITING_ADAPTER");
        // The card was chosen: the sentence says it is that card which is not usable, and
        // does not tell the player to choose one (2026-11-20).
        Assert.Equal("capture.validation.waiting_adapter_chosen",
            controller.Snapshot()["message_ref"]!["key"]!.GetValue<string>());
    }

    [Fact]
    public void WithNoCardChosenTheWaitStillAsksForOne()
    {
        using var db = new TestDatabase();
        using var controller = new CaptureValidationController(db.Path, new(), Services(() => Game(),
            adapters: new FakeAdapterProvider().Add("wifi", "WiFi", isUp: false, addresses: "192.168.1.2")));
        controller.Start();
        Until(controller, "reason", "WAITING_ADAPTER");
        Assert.Equal("capture.validation.waiting_adapter",
            controller.Snapshot()["message_ref"]!["key"]!.GetValue<string>());
    }

    [Fact]
    public void AutomaticValidationRetainsEveryUsableTrafficAdapter()
    {
        using var db = new TestDatabase();
        var source = new FakeCaptureSource();
        var services = Services(() => Game(), source);
        services = services with { Trace = services.Trace with
        {
            Adapters = new AdapterEnumerator(new FakeAdapterProvider()
                .Add("a", "A", addresses: "192.168.1.2").Add("b", "B", addresses: "192.168.2.2"),
                new FakeProcessTcpTable().With(42, "192.168.1.2", "192.168.2.2")),
        } };
        using var controller = new CaptureValidationController(db.Path, new(), services);
        controller.Start();
        Until(controller, "state", "RECORDING");
        var plan = Assert.IsType<CapturePathPlan>(source.LastOptions!.PathPlan);
        Assert.True(plan.Automatic);
        Assert.Equal(new[] { "a", "b" }, plan.Bindings.Select(binding => binding.AdapterId));
        controller.Stop();
        Until(controller, "state", "COMPLETED");
    }

    /// <summary>
    /// Audit 2026-10-03 CS1-X1. Without the host's locator - the command-line path - the recording
    /// loop asked the bare locator, which reads a failed process listing as "not running" and ended
    /// the session on one unanswered read. A failed listing cannot tell and keeps recording; a
    /// listing that answers without the client still ends it.
    /// </summary>
    [Fact]
    public void WithoutTheHostsLocatorAFailedListingDoesNotEndTheRecording()
    {
        using var db = new TestDatabase();
        const string executable = @"D:\SdoA\game\ffxiv_dx11.exe";
        var processes = new FakeGameProcessProvider()
            .Add(GameProcessLocator.Dx11ProcessName, 42, DateTimeOffset.UnixEpoch, executable);
        var files = new FakeGameFileReader().With(@"D:\SdoA\game\" + GameProcessLocator.VersionFileName, "2026.01");
        var services = Services(() => Game());
        services = services with
        {
            LocateGame = null,
            Trace = services.Trace with { Game = new GameProcessLocator(processes, files) },
        };
        using var controller = new CaptureValidationController(db.Path, new(), services);
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");

        processes.Fails = true;
        Assert.False(SpinWait.SpinUntil(
            () => controller.Snapshot()["state"]!.GetValue<string>() != "RECORDING", 300),
            controller.Snapshot().ToJsonString());

        processes.Fails = false;
        processes.Clear();
        Until(controller, "state", "COMPLETED");
    }

    private sealed class SwitchingAdapters : IAdapterProvider
    {
        public volatile bool Switched;
        private readonly FakeAdapterProvider _first = new FakeAdapterProvider().Add("a", "A", addresses: "192.168.1.2");
        private readonly FakeAdapterProvider _second = new FakeAdapterProvider().Add("b", "B", addresses: "192.168.2.2");
        public IReadOnlyList<AdapterInfo> List() => (Switched ? _second : _first).List();
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void OnlyAutomaticValidationFollowsANewAdapterAfterRestart(bool explicitAdapter)
    {
        using var db = new TestDatabase();
        var source = new FakeCaptureSource();
        var adapters = new SwitchingAdapters();
        var game = Game();
        var services = Services(() => Volatile.Read(ref game), source, (pid, _) => pid == 42 ? 1 : 0);
        services = services with { Trace = services.Trace with
        {
            Adapters = new AdapterEnumerator(adapters, new FakeProcessTcpTable()
                .With(42, "192.168.1.2").With(43, "192.168.2.2")),
        } };
        using var controller = new CaptureValidationController(db.Path, new(), services);
        controller.Start(explicitAdapter ? "a" : null);
        Until(controller, "reason", "WAITING_RESTART");
        adapters.Switched = true;
        Volatile.Write(ref game, Game(43));
        if (explicitAdapter)
        {
            Until(controller, "reason", "WAITING_ADAPTER");
            Assert.Equal(0, source.StartCount);
        }
        else
        {
            Until(controller, "state", "RECORDING");
            Assert.Equal("b", source.LastOptions!.AdapterId);
        }
        controller.Stop();
        Until(controller, "state", "COMPLETED");
    }

    [Fact]
    public void CandidateIsRecheckedBeforeSourceStart()
    {
        using var db = new TestDatabase();
        var reads = 0;
        var source = new FakeCaptureSource();
        using var controller = new CaptureValidationController(db.Path, new(), Services(
            () => Interlocked.Increment(ref reads) == 1 ? Game() : GameProcessDetection.NotRunning, source));
        controller.Start("wifi");
        Assert.True(SpinWait.SpinUntil(() => Volatile.Read(ref reads) >= 2, 5000));
        Until(controller, "reason", "WAITING_GAME");
        controller.Stop();
        Until(controller, "state", "COMPLETED");
        Assert.Equal(0, source.StartCount);
        Assert.Null(controller.Snapshot()["trace_path"]);
    }

    [Fact]
    public void SamePidCannotBecomeEligibleAfterConnectionsDropButNewPidCan()
    {
        using var db = new TestDatabase();
        var game = Game();
        var connections = 1;
        using var controller = new CaptureValidationController(db.Path, new(), Services(() => Volatile.Read(ref game), tcp: (_, _) => Volatile.Read(ref connections)));
        controller.Start("wifi");
        Until(controller, "reason", "WAITING_RESTART");
        Volatile.Write(ref connections, 0);
        Assert.False(SpinWait.SpinUntil(() => controller.Snapshot()["state"]!.GetValue<string>() == "RECORDING", 100));
        Volatile.Write(ref game, Game(43));
        Until(controller, "state", "RECORDING");
        controller.Stop();
        Until(controller, "state", "COMPLETED");
        var snapshot = controller.Snapshot();
        var path = snapshot["trace_path"]!.GetValue<string>();
        Assert.Equal(CaptureTraceDigest.Compute(path), snapshot["sha256"]!.GetValue<string>());
        Assert.True(JsonNode.Parse(File.ReadLines(path).First())!["synthetic"]!.GetValue<bool>());
    }

    [Theory]
    [InlineData("queued")]
    [InlineData("pop")]
    [InlineData("entered")]
    [InlineData("victory")]
    [InlineData("left")]
    public void AllowedMarkerIsSavedExactlyOnce(string marker)
    {
        using var db = new TestDatabase();
        using var controller = new CaptureValidationController(db.Path, new(), Services(() => Game()));
        Assert.Throws<CollectorException>(() => controller.AddMarker(marker));
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");
        controller.AddMarker(marker);
        controller.Stop();
        Until(controller, "state", "COMPLETED");
        var lines = File.ReadLines(controller.Snapshot()["trace_path"]!.GetValue<string>()).Select(l => JsonNode.Parse(l)!).ToArray();
        Assert.Single(lines, l => l["marker"]?.GetValue<string>() == marker);
        Assert.Throws<CollectorException>(() => controller.AddMarker(marker));
    }

    [Theory]
    [InlineData("QUEUED")]
    [InlineData(" queued ")]
    [InlineData("name")]
    [InlineData("")]
    public void MarkerWhitelistIsStrict(string marker)
    {
        using var db = new TestDatabase();
        using var controller = new CaptureValidationController(db.Path, new(), Services(() => Game()));
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");
        Assert.Throws<CollectorException>(() => controller.AddMarker(marker));
        Assert.Equal(0, controller.Snapshot()["marker_count"]!.GetValue<long>());
    }

    [Fact]
    public void WriterFailureIsFailedWithoutHashAndReleasesOwnership()
    {
        using var db = new TestDatabase();
        var ownership = new CaptureOwnership();
        using var controller = new CaptureValidationController(db.Path, ownership, Services(() => Game(), writer: _ => throw new IOException("sensitive detail")));
        controller.Start("wifi");
        Until(controller, "state", "FAILED");
        Assert.Null(controller.Snapshot()["sha256"]);
        Assert.DoesNotContain("sensitive detail", controller.Snapshot().ToJsonString());
        using var lease = ownership.Acquire();
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void SourceFaultPreservesHashOfClosedPartialEvidence(bool duringStart)
    {
        using var db = new TestDatabase();
        var source = new FakeCaptureSource { FaultDuringStart = duringStart ? "private detail" : null };
        using var controller = new CaptureValidationController(db.Path, new(), Services(() => Game(), source));
        controller.Start("wifi");
        if (!duringStart) { Until(controller, "state", "RECORDING"); source.Fault("private detail"); }
        Until(controller, "state", "FAILED");
        Assert.NotNull(controller.Snapshot()["sha256"]);
        Assert.DoesNotContain("private detail", controller.Snapshot().ToJsonString());
        Assert.False(source.IsRunning);
    }

    /// <summary>
    /// Review 2026-12-16, M8. The real monitor reports a read failure on its own reader thread, and the round is
    /// cancelled from there, inside the controller's lock. The round's cleanup must not run on that thread: stopping the
    /// monitor would then wait for the very thread doing it, the partial evidence would lose its digest, and the source
    /// and the capture lease would stay held. It does not, because the round waits on a token-bound Task.Delay, whose
    /// cancellation queues its continuations instead of running them inside Cancel; this keeps it that way. The poll
    /// interval is long so the round is surely waiting when the fault arrives.
    /// </summary>
    [Fact]
    public void AFaultReportedOnTheReaderThreadStillReleasesTheSourceAndHashesTheTrace()
    {
        using var db = new TestDatabase();
        var reader = new FirstPacketLifecycleTests.Reader();
        MachinaCaptureSource? source = null;
        source = new MachinaCaptureSource(options => source!.Configure(options, reader,
            () => Array.Empty<Machina.Infrastructure.TCPConnection>(), initialize: () => { }));
        var ownership = new CaptureOwnership();
        using var controller = new CaptureValidationController(db.Path, ownership,
            Services(() => Game(), source) with { PollInterval = TimeSpan.FromHours(1) });
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");

        reader.FailRead = true;
        Until(controller, "state", "FAILED");

        Assert.NotNull(controller.Snapshot()["sha256"]);
        Assert.Equal("NpcapRead", controller.LastFailure!.Category.ToString());
        Assert.False(source.IsRunning);
        using var lease = ownership.Acquire();
    }

    /// <summary>
    /// A failure whose category tells the player what to do ends on that sentence; any
    /// other failure keeps the general one.
    /// </summary>
    [Theory]
    [InlineData(true, "capture.validation.failed_npcap")]
    [InlineData(false, "capture.validation.failed")]
    public void AFailedRoundSaysWhatThePlayerCanDoWhenItsCategoryIsKnown(bool npcapRead, string expectedKey)
    {
        using var db = new TestDatabase();
        var source = new FakeCaptureSource
        {
            FaultTextDuringStart = npcapRead ? CollectorTexts.CaptureFaultNpcapRead() : CollectorTexts.CaptureFaultMonitor(),
        };
        using var controller = new CaptureValidationController(db.Path, new(), Services(() => Game(), source));
        controller.Start("wifi");
        Until(controller, "state", "FAILED");
        Assert.Equal(expectedKey, controller.Snapshot()["message_ref"]!["key"]!.GetValue<string>());
        Assert.Equal(npcapRead ? "NpcapRead" : "MonitorFault", controller.LastFailure!.Category.ToString());
        // The advice says nothing was read: a round that had been recording keeps the general sentence.
        Assert.Null((controller.LastFailure with { Stage = CaptureValidationStage.Recording }).Advice);
    }

    /// <summary>
    /// Review 2026-12-16 (gate refusal reasons): each refusal of the elevated gate ends the round on its own sentence; an
    /// executable that could not be read just now is neither called unknown nor blamed on the protected folder.
    /// </summary>
    [Theory]
    [InlineData(ElevatedOodleGate.UnrecognisedExecutable, "ElevatedExecutableUnrecognised", "capture.oodle.elevated_executable_unrecognised")]
    [InlineData(ElevatedOodleGate.UnreadableExecutable, "ElevatedExecutableUnreadable", "capture.oodle.elevated_executable_unreadable")]
    [InlineData(ElevatedOodleGate.FolderUnsafe, "ElevatedFolderUnsafe", "capture.oodle.elevated_folder_unsafe")]
    public void AnElevatedGateRefusalEndsTheRoundOnItsOwnSentence(string token, string category, string key)
    {
        using var db = new TestDatabase();
        var source = new FakeCaptureSource
        {
            StartFailure = new CollectorException(ErrorCodes.Internal, CollectorTexts.CaptureFaultMonitor(),
                new Dictionary<string, object?> { [ElevatedOodleGate.DetailKey] = token }),
        };
        using var controller = new CaptureValidationController(db.Path, new(), Services(() => Game(), source));
        controller.Start("wifi");
        Until(controller, "state", "FAILED");
        Assert.Equal(category, controller.LastFailure!.Category.ToString());
        Assert.Equal(key, controller.Snapshot()["message_ref"]!["key"]!.GetValue<string>());
    }

    /// <summary>
    /// Logs a bounded classification even without an exception, and keeps upstream wording
    /// out of the validation snapshot, log and report.
    /// </summary>
    [Fact]
    public void ASourceFaultWithoutAnExceptionKeepsItsSafeCategory()
    {
        using var db = new TestDatabase();
        using var temp = new TempDirectory("ValidationFault");
        using (var logger = new MentorRecorder.Collector.Diagnostics.RotatingFileLogger(temp.Path, db.Clock))
        {
            var source = new FakeCaptureSource();
            var services = Services(() => Game(), source);
            using var controller = new CaptureValidationController(db.Path, new(),
                services with { Trace = services.Trace with { Logger = logger } });
            controller.Start("wifi");
            Until(controller, "state", "RECORDING");
            source.Fault(@"private trace D:\Games\ffxiv.exe 10.1.2.3");
            Until(controller, "state", "FAILED");

            var lines = File.ReadAllText(logger.CurrentPath);
            Assert.Contains("validation_failed", lines);
            Assert.Contains("\"category\":\"MonitorFault\"", lines);
            Assert.Contains("\"stage\":\"Recording\"", lines);
            Assert.DoesNotContain("ffxiv.exe", lines);
            using var formal = new CaptureController(new CaptureServices { EnableFollowTimer = false });
            var report = SanitizedDiagnosticsReport.Build(formal.Snapshot() with
            {
                LastValidationFailure = controller.LastFailure,
            }, "test", db.Clock.UtcNow);
            Assert.Equal("MonitorFault", report["last_validation_failure"]!["category"]!.GetValue<string>());
            Assert.Equal("Recording", report["last_validation_failure"]!["stage"]!.GetValue<string>());
            Assert.DoesNotContain("private trace", report.ToJsonString());
        }
    }

    [Fact]
    public void WaitingOwnsFormalAndFollowCaptureAndDuplicateStartIsRejected()
    {
        using var db = new TestDatabase();
        var ownership = new CaptureOwnership();
        using var controller = new CaptureValidationController(db.Path, ownership, Services(() => GameProcessDetection.NotRunning));
        using var formal = new CaptureController(new CaptureServices { Ownership = ownership, EnableFollowTimer = false });
        controller.Start();
        Assert.Throws<CollectorException>(() => controller.Start());
        Assert.Equal(ErrorCodes.BadRequest, Assert.Throws<CollectorException>(() => formal.Start()).Code);
        controller.Stop();
        Until(controller, "state", "COMPLETED");
        using var lease = ownership.Acquire();
        Assert.Throws<CollectorException>(() => controller.Start());
    }

    [Fact]
    public async Task StopIsAsynchronousAndLeaseRemainsOwnedUntilSourceIsReleased()
    {
        using var db = new TestDatabase();
        using var source = new BlockingSource { BlockStop = true };
        var ownership = new CaptureOwnership();
        using var controller = new CaptureValidationController(db.Path, ownership, Services(() => Game(), source));
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");
        try
        {
            Assert.Equal("STOPPING", controller.Stop()["state"]!.GetValue<string>());
            Assert.True(source.Stopping.Wait(5000));
            Assert.Throws<CollectorException>(() => ownership.Acquire());
            Assert.Null(controller.Snapshot()["sha256"]);
            // Dispose waits for the source: it has begun - it refuses a start as disposed - and still has not returned a
            // moment later. Checked straight after Task.Run, it proved nothing (R4, L-B5).
            var disposing = OnOwnThread(controller.Dispose);
            Assert.True(SpinWait.SpinUntil(() => RefusesAsDisposed(controller), 5000));
            Assert.NotSame(disposing, await Task.WhenAny(disposing, Task.Delay(300)));
            source.ReleaseStop.Set();
            await disposing.WaitAsync(TimeSpan.FromSeconds(5));
            Assert.Equal("COMPLETED", controller.Snapshot()["state"]!.GetValue<string>());
            Assert.True(source.Disposed);
            using var lease = ownership.Acquire();
        }
        finally { source.ReleaseStop.Set(); }
    }

    [Fact]
    public void CancellingDuringSourceStartupStillCreatesNoSavedTrace()
    {
        using var db = new TestDatabase();
        using var source = new BlockingSource { BlockStart = true };
        using var controller = new CaptureValidationController(db.Path, new(), Services(() => Game(), source));
        controller.Start("wifi");
        Assert.True(source.Starting.Wait(5000));
        try
        {
            Assert.Equal("WAITING", controller.Snapshot()["state"]!.GetValue<string>());
            Assert.Null(controller.Snapshot()["message_count"]);
            controller.Stop();
        }
        finally { source.ReleaseStart.Set(); }
        Until(controller, "state", "COMPLETED");
        Assert.Equal("CANCELLED", controller.Snapshot()["reason"]!.GetValue<string>());
        Assert.Null(controller.Snapshot()["trace_path"]);
        Assert.Empty(Directory.GetFiles(Path.Combine(Path.GetDirectoryName(db.Path)!, "traces"), "*", SearchOption.AllDirectories));
    }

    [Fact]
    public async Task FormalShutdownDuringStartMustNotReleaseLeaseOrLeakTheSource()
    {
        using var db = new TestDatabase();
        using var source = new BlockingSource { BlockStart = true };
        var ownership = new CaptureOwnership();
        using var formal = new CaptureController(FormalServices(source, ownership));
        var starting = Task.Run(() => formal.Start("wifi"));
        Assert.True(source.Starting.Wait(5000));
        using var disposeCalled = new ManualResetEventSlim();
        try
        {
            // The dispose has begun and waits for the start; the capture stays taken meanwhile. A fixed 50 ms could pass
            // before the dispose had even begun (R4, L-B6).
            var disposing = OnOwnThread(() => { disposeCalled.Set(); formal.Dispose(); });
            Assert.True(disposeCalled.Wait(5000));
            Assert.NotSame(disposing, await Task.WhenAny(disposing, Task.Delay(300)));
            Assert.Throws<CollectorException>(() => ownership.Acquire());
            source.ReleaseStart.Set();
            await Task.WhenAll(starting, disposing).WaitAsync(TimeSpan.FromSeconds(5));
            Assert.True(source.Disposed);
            Assert.False(source.IsRunning);
            using var lease = ownership.Acquire();
        }
        finally { source.ReleaseStart.Set(); }
    }

    [Fact]
    public async Task QueueMustFullyDrainBeforeWriterCloseOrOwnershipRelease()
    {
        using var db = new TestDatabase();
        var source = new FakeCaptureSource();
        var ownership = new CaptureOwnership();
        ControlledWriter? writer = null;
        // The drain's bound, explicitly far beyond this test: only the write in flight may end the wait.
        using var controller = new CaptureValidationController(db.Path, ownership, Services(() => Game(), source,
            writer: path => writer = new ControlledWriter(path) { BlockMessage = true })
            with { ShutdownTimeout = TimeSpan.FromSeconds(30) });
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");
        source.PushOpcode(0x1234);
        Assert.True(writer!.MessageEntered.Wait(5000));
        try
        {
            controller.Stop();
            // The round has reached its drain - the source is stopped - and waits there for the write in flight. A fixed
            // 2.2 s aimed at the legacy queue's two-second abandonment, long gone (R4, L-B7).
            Assert.True(SpinWait.SpinUntil(() => !source.IsRunning, 5000));
            await Task.Delay(300);
            Assert.Equal("STOPPING", controller.Snapshot()["state"]!.GetValue<string>());
            Assert.False(writer.Closed);
            Assert.Null(controller.Snapshot()["sha256"]);
            Assert.Throws<CollectorException>(() => ownership.Acquire());
        }
        finally { writer.ReleaseMessage.Set(); }
        Until(controller, "state", "COMPLETED");
        Assert.True(writer.Closed);
        Assert.Equal(1, controller.Snapshot()["message_count"]!.GetValue<long>());
    }

    [Theory]
    [InlineData("marker")]
    [InlineData("message")]
    [InlineData("close")]
    public void EveryWriterFailureIsFailedAndNeverPublishesHash(string fault)
    {
        using var db = new TestDatabase();
        var source = new FakeCaptureSource();
        using var controller = new CaptureValidationController(db.Path, new(), Services(() => Game(), source,
            writer: path => new ControlledWriter(path) { Failure = fault }));
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");
        if (fault == "marker") controller.AddMarker("queued");
        else if (fault == "message") source.PushOpcode(0x1234);
        else controller.Stop();
        Until(controller, "state", "FAILED");
        Assert.Null(controller.Snapshot()["sha256"]);
        Assert.False(source.IsRunning);
    }

    [Fact]
    public void LateCallbacksCannotChangeFinalizedCountersOrNewSession()
    {
        using var db = new TestDatabase();
        var source = new LateSource();
        using var controller = new CaptureValidationController(db.Path, new(), Services(() => Game(), source));
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");
        var old = source.Observer!;
        controller.Stop();
        Until(controller, "state", "COMPLETED");
        old.OnDecodeError();
        old.OnFault("late private fault", null);
        Assert.Equal("COMPLETED", controller.Snapshot()["state"]!.GetValue<string>());
        Assert.Equal(0, controller.Snapshot()["decode_error_count"]!.GetValue<long>());
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");
        old.OnFault("obsolete", null);
        Assert.Equal("RECORDING", controller.Snapshot()["state"]!.GetValue<string>());
    }

    [Fact]
    public void FailedSourceReleaseRetainsOwnershipUntilShutdownRetriesSuccessfully()
    {
        using var db = new TestDatabase();
        var ownership = new CaptureOwnership();
        var source = new LateSource { FailCleanup = true };
        using var controller = new CaptureValidationController(db.Path, ownership, Services(() => Game(), source));
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");
        controller.Stop();
        Until(controller, "state", "FAILED");
        Assert.Throws<CollectorException>(() => ownership.Acquire());
        Assert.Null(controller.Snapshot()["sha256"]);
        source.FailCleanup = false;
        controller.Dispose();
        using var lease = ownership.Acquire();
    }

    /// <summary>
    /// Audit 2026-10-20, A2-2. A validation whose source could not be released kept the shared
    /// capture lease until the Collector exited, with no retry, so automatic recording stayed
    /// blocked while the capture status told the player to stop a validation that had already
    /// ended. The release is retried in the background, and the status says what is going on.
    /// </summary>
    [Fact]
    public void AFailedSourceReleaseIsRetriedWithoutWaitingForShutdown()
    {
        using var db = new TestDatabase();
        var ownership = new CaptureOwnership();
        var source = new LateSource { FailCleanup = true };
        using var formal = new CaptureController(FormalServices(new FakeCaptureSource(), ownership));
        using var controller = new CaptureValidationController(db.Path, ownership,
            Services(() => Game(), source) with { ReleaseRetryInterval = TimeSpan.FromMilliseconds(20) });
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");
        controller.Stop();
        Until(controller, "state", "FAILED");

        Assert.True(ownership.IsHeld);
        var warning = Assert.Single(formal.Snapshot().Warnings, text => text.Chinese.Contains("验证", StringComparison.Ordinal));
        Assert.Equal(CollectorTexts.CaptureWarningValidationReleasing(), warning);

        source.FailCleanup = false;
        Assert.True(SpinWait.SpinUntil(() => !ownership.IsHeld, 5000));
        Assert.False(source.IsRunning);
        Assert.Equal("FAILED", controller.Snapshot()["state"]!.GetValue<string>());
        Assert.DoesNotContain(formal.Snapshot().Warnings, text => text.Chinese.Contains("验证", StringComparison.Ordinal));
        formal.Start("wifi");
        Assert.Equal(CaptureControllerState.Running, formal.State);
    }

    private static CaptureServices FormalServices(ICaptureSource source, CaptureOwnership ownership) => new()
    {
        Ownership = ownership, EnableFollowTimer = false,
        Npcap = new NpcapDetector(FakeNpcapEnvironment.Healthy()),
        Game = new GameProcessLocator(new FakeGameProcessProvider().Add("ffxiv_dx11", 42, path: @"D:\SdoA\game\ffxiv_dx11.exe"), new FakeGameFileReader()),
        Adapters = new AdapterEnumerator(new FakeAdapterProvider().Add("wifi", "WiFi", addresses: "192.168.1.2"), new FakeProcessTcpTable()),
        Profile = new FakeProfileStatusProvider(ProfileStatus.Verified), SourceFactory = () => source,
    };

    [Fact]
    public void FormalCleanupFailureAlsoRetainsTheSharedLease()
    {
        using var db = new TestDatabase();
        var ownership = new CaptureOwnership();
        var source = new LateSource { FailCleanup = true };
        using var formal = new CaptureController(FormalServices(source, ownership));
        formal.Start("wifi");
        Assert.Equal(ErrorCodes.Internal, Assert.Throws<CollectorException>(() => formal.Stop()).Code);
        Assert.Throws<CollectorException>(() => ownership.Acquire());
        Assert.Equal(CaptureControllerState.Faulted, formal.State);
        source.FailCleanup = false;
        formal.Dispose();
        Assert.False(source.IsRunning);
        using var lease = ownership.Acquire();
    }

    [Fact]
    public void AutomaticFollowCannotStartDuringValidationWaiting()
    {
        using var db = new TestDatabase();
        var ownership = new CaptureOwnership();
        var source = new FakeCaptureSource();
        var settings = db.Settings();
        settings.SetSetting(CaptureController.FollowGameSetting, "true");
        settings.SetSetting(CaptureController.AdapterSetting, "\"wifi\"");
        using var formal = new CaptureController(FormalServices(source, ownership) with { Settings = settings });
        using var validation = new CaptureValidationController(db.Path, ownership, Services(() => GameProcessDetection.NotRunning));
        validation.Start();
        formal.Poll();
        Assert.Equal(0, source.StartCount);
        validation.Stop();
        Until(validation, "state", "COMPLETED");
        formal.Poll();
        Assert.Equal(1, source.StartCount);
        Assert.Equal(ErrorCodes.BadRequest, Assert.Throws<CollectorException>(() => validation.Start()).Code);
    }

    /// <summary>
    /// Audit 2026-10-03, OA-8. The two-hour cap is on the session, not on recording alone. A
    /// validation left waiting for a restart that never comes held the capture for good, and
    /// with it every automatic recording.
    /// </summary>
    [Fact]
    public void AValidationWaitingForARestartEndsAtTheSessionCapAndFreesTheCapture()
    {
        using var db = new TestDatabase();
        var ownership = new CaptureOwnership();
        long elapsedMs = 0;
        var services = Services(() => Game(), tcp: (_, _) => 1) with
        {
            MaxSessionDuration = TimeSpan.FromMinutes(1),
            Elapsed = () => TimeSpan.FromMilliseconds(Interlocked.Read(ref elapsedMs)),
        };
        using var controller = new CaptureValidationController(db.Path, ownership, services);
        controller.Start("wifi");
        Until(controller, "reason", "WAITING_RESTART");
        Assert.Throws<CollectorException>(() => ownership.Acquire());

        Interlocked.Exchange(ref elapsedMs, 60_000);
        Until(controller, "state", "COMPLETED");

        var snapshot = controller.Snapshot();
        Assert.Contains("时长上限", snapshot["message"]!.GetValue<string>(), StringComparison.Ordinal);
        Assert.Null(snapshot["trace_path"]);
        using var lease = ownership.Acquire();
    }

    /// <summary>
    /// Audit 2026-10-03, OA-8. While a validation holds the capture, automatic recording waits
    /// in silence; the capture status says why.
    /// </summary>
    [Fact]
    public void AValidationHoldingTheCaptureIsNamedInTheCaptureWarnings()
    {
        using var db = new TestDatabase();
        var ownership = new CaptureOwnership();
        using var formal = new CaptureController(FormalServices(new FakeCaptureSource(), ownership));
        Assert.DoesNotContain(formal.Snapshot().Warnings, warning => warning.Chinese.Contains("验证", StringComparison.Ordinal));

        using var validation = new CaptureValidationController(db.Path, ownership, Services(() => GameProcessDetection.NotRunning));
        validation.Start();
        Assert.Contains(formal.Snapshot().Warnings, warning => warning.Chinese.Contains("验证", StringComparison.Ordinal));

        validation.Stop();
        Until(validation, "state", "COMPLETED");
        Assert.DoesNotContain(formal.Snapshot().Warnings, warning => warning.Chinese.Contains("验证", StringComparison.Ordinal));

        // The formal capture's own lease is not somebody else's.
        formal.Start("wifi");
        Assert.DoesNotContain(formal.Snapshot().Warnings, warning => warning.Chinese.Contains("验证", StringComparison.Ordinal));
    }

    [Fact]
    public void LateFormalFaultCannotStopValidationOrANewerFormalSession()
    {
        using var db = new TestDatabase();
        var ownership = new CaptureOwnership();
        var source = new LateSource();
        using var formal = new CaptureController(FormalServices(source, ownership));
        formal.Start("wifi");
        var old = source.Observer!;
        formal.Stop();
        formal.Start("wifi");
        old.OnFault("obsolete session", null);
        Assert.Equal(CaptureControllerState.Running, formal.State);
    }

    private sealed class LateSource : ICaptureSource
    {
        public bool FailCleanup;
        public ICaptureSourceObserver? Observer;
        public string Kind => "synthetic-late";
        public bool IsRunning { get; private set; }
        public bool ReadsGameExecutable => false;
        public void Start(CaptureStartOptions options, ICaptureSourceObserver observer) { Observer = observer; IsRunning = true; }
        public void Stop() { if (FailCleanup) throw new IOException(); IsRunning = false; }
        public void Dispose() => Stop();
    }

    private sealed class ControlledWriter(string path) : TextWriter
    {
        private readonly StreamWriter _inner = new(path, append: false);
        public readonly ManualResetEventSlim MessageEntered = new(), ReleaseMessage = new();
        public readonly ManualResetEventSlim MarkerEntered = new(), ReleaseMarker = new();
        public bool BlockMessage, BlockMarker, Closed;
        public string? Failure;
        public override System.Text.Encoding Encoding => _inner.Encoding;
        public override void Write(string? value)
        {
            if (value?.Contains("\"seq\"", StringComparison.Ordinal) == true)
            {
                MessageEntered.Set();
                if (BlockMessage && !ReleaseMessage.Wait(10000)) throw new TimeoutException();
                if (Failure == "message") throw new IOException("message failed");
            }
            if (value?.Contains("\"marker\"", StringComparison.Ordinal) == true)
            {
                MarkerEntered.Set();
                if (BlockMarker && !ReleaseMarker.Wait(10000)) throw new TimeoutException();
                if (Failure == "marker") throw new IOException("marker failed");
            }
            _inner.Write(value);
        }
        public override void Write(char value) => _inner.Write(value);
        public override void Flush() => _inner.Flush();
        protected override void Dispose(bool disposing)
        {
            _inner.Dispose(); Closed = true;
            if (Failure == "close") throw new IOException("close failed");
            base.Dispose(disposing);
        }
    }

    [Fact]
    public async Task TimedOutTraceDrainRetainsItsWriterAndOwnershipUntilCallbacksReallyStop()
    {
        using var db = new TestDatabase();
        var ownership = new CaptureOwnership();
        var source = new FakeCaptureSource();
        ControlledWriter? writer = null;
        var services = Services(() => Game(), source,
            writer: path => writer = new ControlledWriter(path) { BlockMessage = true })
            with { ShutdownTimeout = TimeSpan.FromMilliseconds(40) };
        using var controller = new CaptureValidationController(db.Path, ownership, services);
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");
        source.PushOpcode(1);
        Assert.True(writer!.MessageEntered.Wait(5000));
        source.PushOpcode(2);
        try
        {
            controller.Stop();
            // The drain gave up after its 40 ms and said so; the writer and the capture are still held a while later,
            // until the write in flight returns. A fixed 150 ms missed a close that came after it (R4, L-B8).
            Assert.True(SpinWait.SpinUntil(() => controller.LastFailure is not null, 5000));
            await Task.Delay(200);
            Assert.Equal("STOPPING", controller.Snapshot()["state"]!.GetValue<string>());
            Assert.False(writer.Closed);
            Assert.Null(controller.Snapshot()["sha256"]);
            Assert.Throws<CollectorException>(() => ownership.Acquire());
        }
        finally { writer.ReleaseMessage.Set(); }
        Until(controller, "state", "FAILED");
        Assert.True(writer.Closed);
        Assert.Equal(1, controller.Snapshot()["queue_dropped"]!.GetValue<long>());
        Assert.Null(controller.Snapshot()["sha256"]);
        using var lease = ownership.Acquire();
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task MarkerReceiptNeverWaitsForDiskAndAcceptedMarkerDrainsAfterStop(bool blockedMarker)
    {
        using var db = new TestDatabase();
        var source = new FakeCaptureSource();
        ControlledWriter? writer = null;
        var clock = new TestClock(DateTimeOffset.Parse("2026-09-05T01:02:03Z"));
        var services = Services(() => Game(), source, writer: path => writer = new ControlledWriter(path)
        { BlockMessage = !blockedMarker, BlockMarker = blockedMarker });
        long elapsedMs = 123;
        services = services with { Trace = services.Trace with { Clock = clock }, Elapsed = () => TimeSpan.FromMilliseconds(Interlocked.Read(ref elapsedMs)) };
        using var controller = new CaptureValidationController(db.Path, new(), services);
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");
        if (!blockedMarker)
        {
            source.PushOpcode(0x1234);
            Assert.True(writer!.MessageEntered.Wait(5000));
        }
        // On threads of their own, with a bound the disk wait they must not make would exceed: a busy thread pool could
        // delay a Task.Run past the old 500 ms (R4, L-B9).
        var receipt = OnOwnThread(() => controller.AddMarker("queued"));
        try
        {
            Assert.Same(receipt, await Task.WhenAny(receipt, Task.Delay(TimeSpan.FromSeconds(5))));
            Assert.Equal(0, (await receipt)["marker_count"]!.GetValue<long>());
            if (blockedMarker) Assert.True(writer!.MarkerEntered.Wait(5000));
            var snapshot = OnOwnThread(controller.Snapshot);
            var stop = OnOwnThread(controller.Stop);
            await Task.WhenAll(snapshot, stop).WaitAsync(TimeSpan.FromSeconds(5));
            Assert.Equal("STOPPING", (await stop)["state"]!.GetValue<string>());
            clock.UtcNow = clock.UtcNow.AddHours(1);
            Interlocked.Exchange(ref elapsedMs, 60000);
            await Task.Delay(80);
        }
        finally { writer!.ReleaseMessage.Set(); writer.ReleaseMarker.Set(); }
        await receipt;
        Until(controller, "state", "COMPLETED");
        var path = controller.Snapshot()["trace_path"]!.GetValue<string>();
        var marker = Assert.Single(File.ReadLines(path).Select(line => JsonNode.Parse(line)!), row => row["marker"] is not null);
        Assert.Equal("2026-09-05T01:02:03.000Z", marker["at_utc"]!.GetValue<string>());
        Assert.Equal(123, marker["t_ms"]!.GetValue<long>());
        Assert.Equal(1, controller.Snapshot()["marker_count"]!.GetValue<long>());
    }

    [Fact]
    public void FullMarkerQueueRefusesNewWorkWithoutDroppingAcceptedMarkers()
    {
        using var db = new TestDatabase();
        ControlledWriter? writer = null;
        using var controller = new CaptureValidationController(db.Path, new(), Services(() => Game(),
            writer: path => writer = new ControlledWriter(path) { BlockMarker = true }));
        controller.Start("wifi");
        Until(controller, "state", "RECORDING");
        controller.AddMarker("queued");
        Assert.True(writer!.MarkerEntered.Wait(5000));
        try
        {
            for (var i = 0; i < CaptureValidationController.MarkerQueueCapacity; i++) controller.AddMarker("pop");
            Assert.Throws<CollectorException>(() => controller.AddMarker("left"));
            Assert.Equal(0, controller.Snapshot()["marker_count"]!.GetValue<long>());
            controller.Stop();
        }
        finally { writer.ReleaseMarker.Set(); }
        Until(controller, "state", "COMPLETED");
        var rows = File.ReadLines(controller.Snapshot()["trace_path"]!.GetValue<string>()).Select(line => JsonNode.Parse(line)!).ToArray();
        Assert.Equal(CaptureValidationController.MarkerQueueCapacity + 1, rows.Count(row => row["marker"] is not null));
        Assert.DoesNotContain(rows, row => row["marker"]?.GetValue<string>() == "left");
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void RealMachinaSourceAdapterFailureCannotFinalizeOrReleaseValidationOwnership(bool failStartup)
    {
        using var db = new TestDatabase();
        var native = new MachinaCleanupTests.NativeMonitor { FailStart = failStartup, FailStop = true, FailDispose = true };
        var source = new MachinaCaptureSource(_ => native);
        var ownership = new CaptureOwnership();
        using var controller = new CaptureValidationController(db.Path, ownership, Services(() => Game(), source));
        controller.Start("wifi");
        if (!failStartup) { Until(controller, "state", "RECORDING"); controller.Stop(); }
        Until(controller, "state", "FAILED");
        Assert.Null(controller.Snapshot()["sha256"]);
        Assert.True(source.IsRunning);
        Assert.Throws<CollectorException>(() => ownership.Acquire());
        native.FailStop = native.FailDispose = false;
        controller.Dispose();
        Assert.True(native.Released);
        Assert.False(source.IsRunning);
        using var lease = ownership.Acquire();
    }

    [Fact]
    public void RealMachinaSourceAdapterFailureKeepsFormalLeaseUntilConfirmedRetry()
    {
        using var db = new TestDatabase();
        var native = new MachinaCleanupTests.NativeMonitor { FailStop = true, FailDispose = true };
        var source = new MachinaCaptureSource(_ => native);
        var ownership = new CaptureOwnership();
        using var formal = new CaptureController(FormalServices(source, ownership));
        formal.Start("wifi");
        var failure = Assert.Throws<CollectorException>(() => formal.Stop());
        Assert.Equal(ErrorCodes.Internal, failure.Code);
        Assert.Equal("capture.stop.source_busy", failure.Text?.Key);
        Assert.Equal(CaptureControllerState.Faulted, formal.State);
        Assert.Throws<CollectorException>(() => ownership.Acquire());
        native.FailStop = native.FailDispose = false;
        formal.Stop();
        Assert.True(native.Released);
        using var lease = ownership.Acquire();
    }

    /// <summary>Runs <paramref name="work"/> on a thread of its own, so a busy thread pool cannot delay its start.</summary>
    private static Task OnOwnThread(Action work) =>
        Task.Factory.StartNew(work, CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default);

    /// <inheritdoc cref="OnOwnThread(Action)"/>
    private static Task<T> OnOwnThread<T>(Func<T> work) =>
        Task.Factory.StartNew(work, CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default);

    /// <summary>Whether the controller's dispose has begun: it then refuses a start as disposed, before anything else.</summary>
    private static bool RefusesAsDisposed(CaptureValidationController controller)
    {
        try
        {
            controller.Start("wifi");
            return false;
        }
        catch (ObjectDisposedException)
        {
            return true;
        }
        catch (CollectorException)
        {
            // Still stopping: a start is refused as one already running.
            return false;
        }
    }

    private sealed class BlockingSource : ICaptureSource
    {
        public readonly ManualResetEventSlim Starting = new(), ReleaseStart = new(), Stopping = new(), ReleaseStop = new();
        public bool BlockStart, BlockStop, Disposed;
        public string Kind => "synthetic-blocking";
        public bool IsRunning { get; private set; }
        public bool ReadsGameExecutable => false;
        public void Start(CaptureStartOptions options, ICaptureSourceObserver observer)
        {
            Starting.Set();
            if (BlockStart && !ReleaseStart.Wait(5000)) throw new TimeoutException();
            IsRunning = true;
        }
        public void Stop()
        {
            Stopping.Set();
            if (BlockStop && !ReleaseStop.Wait(5000)) throw new TimeoutException();
            IsRunning = false;
        }
        public void Dispose() { Stop(); Disposed = true; }
    }

    [Fact]
    public void WaitingCanBeCancelledWithoutInventingMeasurementsOrFiles()
    {
        using var database = new TestDatabase();
        using var host = CollectorHost.Open(database.Database.Path + ".validation.db", capture: new CaptureServices
        {
            Npcap = new NpcapDetector(FakeNpcapEnvironment.Healthy()),
            Game = new GameProcessLocator(new FakeGameProcessProvider(), new FakeGameFileReader()),
            EnableFollowTimer = false,
        });
        var dispatcher = new MessageDispatcher(host);
        JsonObject Call(string name) => dispatcher.Dispatch(new IpcRequest(Guid.NewGuid().ToString("D"), name, new JsonObject()));
        var started = Call("StartCaptureValidation");
        Assert.Equal("WAITING", started["state"]!.GetValue<string>());
        Assert.Null(started["message_count"]);
        Assert.Null(started["trace_path"]);
        Call("StopCaptureValidation");
        Assert.True(SpinWait.SpinUntil(() => !Call("GetCaptureValidationStatus")["active"]!.GetValue<bool>(), 5000));
        var stopped = Call("GetCaptureValidationStatus");
        Assert.Equal("CANCELLED", stopped["reason"]!.GetValue<string>());
        Assert.Null(stopped["trace_path"]);
    }
}
