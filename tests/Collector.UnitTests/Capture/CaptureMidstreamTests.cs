using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Storage.Repositories;
using static MentorRecorder.Collector.UnitTests.DeclaredCapture;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The midstream verdict: "this capture attached after the client had already connected, so
/// nothing on that connection can ever be decompressed".
///
/// Oodle's TCP decompressor is stateful and per connection, and the CN client keeps its zone
/// connection across teleports, so changing zones cannot recover it; only a relog can. Without
/// the verdict the user sees only a rising decode-error count, which reads as "the protocol is
/// wrong" rather than "log out and back in" (docs/live-validation-guide.md section 6).
/// </summary>
public sealed class CaptureMidstreamTests : IDisposable
{
    private readonly TestDatabase _database = new();
    private readonly SettingsRepository _settings;
    private readonly List<FakeCaptureSource> _sources = new();
    private readonly RecordingStatusListener _status = new();
    private readonly FakeGameProcessProvider _processes = new();
    private readonly FakeProcessTcpTable _tcp = new();
    private readonly FakeAdapterProvider _adapters = new();
    private int? _preexisting;
    private TimeSpan _uptime = TimeSpan.Zero;

    public CaptureMidstreamTests()
    {
        _settings = _database.Settings();
        _adapters.Add("wifi", "Wi-Fi", addresses: "192.168.31.77");
        _processes.Add(
            GameProcessLocator.Dx11ProcessName,
            4321,
            DateTimeOffset.UnixEpoch,
            CnExecutable);
        _tcp.With(4321, "192.168.31.77");
    }

    private FakeCaptureSource Source => _sources[^1];

    [Fact]
    public void ACaptureThatStartedCleanIsNeverCalledMidstream()
    {
        _preexisting = 0;
        using var controller = Build();
        controller.Start();

        for (var index = 0; index < CaptureController.MidstreamRejectionThreshold * 2; index++)
        {
            Source.PushDecodeError();
        }

        var snapshot = controller.Snapshot();
        Assert.False(snapshot.MidstreamSuspected);
        Assert.Null(snapshot.Hint);
    }

    [Fact]
    public void ARejectionRunOnACaptureThatStartedWithConnectionsIsCalledMidstream()
    {
        _preexisting = 2;
        using var controller = Build();
        controller.Start();

        // One below the threshold is still just noise: a busy adapter rejects the odd frame.
        for (var index = 0; index < CaptureController.MidstreamRejectionThreshold - 1; index++)
        {
            Source.PushDecodeError();
        }

        Assert.False(controller.Snapshot().MidstreamSuspected);

        Source.PushDecodeError();
        var snapshot = WaitFor(controller, status => status.MidstreamSuspected == true);

        Assert.Equal(Contracts.Texts.CollectorTexts.CaptureHintPathRecovering(), snapshot.Hint);
        Assert.Equal(PathRecoveryState.Recovering, snapshot.PathRecovery.State);

        // The user has to be told without asking: the verdict is pushed as a status change.
        WaitForStatus(Contracts.Texts.CollectorTexts.CaptureHintPathRecovering().Chinese);
    }

    [Fact]
    public void OneDecodedIpcMessageWithdrawsTheVerdict()
    {
        _preexisting = 3;
        using var controller = Build();
        controller.Start();

        for (var index = 0; index < CaptureController.MidstreamRejectionThreshold; index++)
        {
            Source.PushDecodeError();
        }

        WaitFor(controller, status => status.MidstreamSuspected == true);

        // Only an IPC segment can provide evidence that business messages are readable;
        // control segments can still arrive when the compressed stream is unavailable.
        Source.PushOpcode(0x0142, payloadLength: 16);
        var snapshot = WaitFor(controller, status => status.MidstreamSuspected == false);

        Assert.Null(snapshot.Hint);
        Assert.Equal(1L, CaptureWire.CaptureStatus(snapshot)["ipc_decoded"]!.GetValue<long>());
    }

    [Theory]
    [InlineData(7, true)]
    [InlineData(8, true)]
    [InlineData(7, false)]
    [InlineData(8, false)]
    public void ControlSegmentsNeitherPreventNorWithdrawTheMidstreamVerdict(
        int segmentType, bool beforeErrors)
    {
        _preexisting = 2;
        using var controller = Build();
        controller.Start();
        var control = FakeCaptureSource.BuildIpcMessage(0, 8, (ushort)segmentType);
        if (beforeErrors)
            Source.PushRaw(control);

        for (var index = 0; index < CaptureController.MidstreamRejectionThreshold; index++)
            Source.PushDecodeError();

        Assert.True(controller.Snapshot().MidstreamSuspected);
        if (!beforeErrors)
            Source.PushRaw(control);

        var snapshot = controller.Snapshot();
        Assert.True(snapshot.MidstreamSuspected);
        Assert.Equal(Contracts.Texts.CollectorTexts.CaptureHintPathRecovering(), snapshot.Hint);
        Assert.Equal(1, snapshot.MessagesDecoded);
        Assert.Equal(0L, CaptureWire.CaptureStatus(snapshot)["ipc_decoded"]!.GetValue<long>());
    }

    [Fact]
    public void AdditionalConnectionsDoNotOverrideConnectionsPresentAtStart()
    {
        // A game can open another connection on its own while keeping the connections that
        // were already open when capture started.
        _preexisting = 2;
        using var controller = Build();
        controller.Start();
        Source.IngressCounters = new CaptureIngressCounters(GameConnections: 3);

        for (var index = 0; index < CaptureController.MidstreamRejectionThreshold; index++)
        {
            Source.PushDecodeError();
        }

        var snapshot = controller.Snapshot();
        Assert.True(snapshot.MidstreamSuspected);
        Assert.Equal(Contracts.Texts.CollectorTexts.CaptureHintPathRecovering(), snapshot.Hint);
        // While the automatic search runs, the "log in again" warning is withheld (audit 2026-12-06, A3-4).
        var priorConnection = Contracts.Texts.CollectorTexts.CaptureWarningPreexisting();
        Assert.DoesNotContain(snapshot.Warnings, warning => warning.Key == priorConnection.Key);

        // Only after the automatic budget expires does the measured specific hint become actionable.
        _uptime = TimeSpan.FromSeconds(0);
        controller.Poll();
        _uptime = TimeSpan.FromSeconds(15);
        controller.Poll();
        _uptime = TimeSpan.FromSeconds(45);
        controller.Poll();
        _uptime = TimeSpan.FromSeconds(105);
        controller.Poll();
        snapshot = controller.Snapshot();
        Assert.Equal(PathRecoveryState.Failed, snapshot.PathRecovery.State);
        // The warning says it once; the hint is a sentence of its own, not the same one again
        // (audit 2026-12-06, A2b-1).
        Assert.Equal(Contracts.Texts.CollectorTexts.CaptureHintMidstream(), snapshot.Hint);
        Assert.Contains(priorConnection, snapshot.Warnings);
    }

    [Fact]
    public void MidstreamIsNotMeasuredWhileNoCaptureIsRunning()
    {
        _preexisting = 4;
        using var controller = Build();

        // Absent, not false: an absent counter means "not measured" by contract, and claiming
        // a clean start for a capture that never ran would be false.
        Assert.Null(controller.Snapshot().MidstreamSuspected);

        var wire = CaptureWire.CaptureStatus(controller.Snapshot());
        Assert.False(wire.ContainsKey("midstream_suspected"));
    }

    [Fact]
    public void TheSignatureSourceInForceIsReportedWhileRunningAndNotOtherwise()
    {
        _preexisting = 0;
        using var controller = Build();
        Assert.Null(controller.Snapshot().OodleSignature.Source);

        controller.Start();
        Source.SignatureUse = new OodleSignatureUse("profile", "cn.2026.08.05", "VERIFIED");

        var wire = CaptureWire.CaptureStatus(controller.Snapshot());
        Assert.Equal("profile", wire["oodle_signature_source"]!.GetValue<string>());
        Assert.Equal("cn.2026.08.05", wire["oodle_profile_id"]!.GetValue<string>());
        Assert.Equal("VERIFIED", wire["oodle_profile_status"]!.GetValue<string>());
    }

    [Fact]
    public void PreexistingConnectionsAndAQuietMinuteAreEnoughWithoutASingleDecodeError()
    {
        // Capture running and the profile matched, yet no parse failures and no valid event:
        // nothing reaches the observer at all, so a rejection threshold alone can never be
        // crossed. Preexisting connections plus a quiet minute must be enough on their own.
        _preexisting = 3;
        StopFollowing(); // Keep the capture up; the adapter retry has its own test.
        using var controller = Build();
        controller.Start();

        Assert.Equal(CaptureSilentReason.None, controller.Snapshot().SilentReason);

        _uptime = TimeSpan.FromSeconds(61);
        controller.Poll();

        var snapshot = controller.Snapshot();
        Assert.Equal(CaptureSilentReason.Midstream, snapshot.SilentReason);
        Assert.True(snapshot.MidstreamSuspected);
        Assert.Equal(Contracts.Texts.CollectorTexts.CaptureHintMidstream(), snapshot.Hint);
        Assert.Contains(Contracts.Texts.CollectorTexts.CaptureWarningPreexisting(), snapshot.Warnings);
        Assert.Equal(3, snapshot.PreexistingConnections);
        Assert.Equal(0, snapshot.DecodeErrors);

        var wire = CaptureWire.CaptureStatus(snapshot);
        Assert.Equal("MIDSTREAM", wire["silent_reason"]!.GetValue<string>());
        Assert.Equal(3, wire["preexisting_connections"]!.GetValue<int>());
        WaitForStatus(snapshot.Hint!.Chinese);
    }

    [Theory]
    [InlineData(null, "capture.hint.midstream")]
    [InlineData(0, "capture.hint.midstream_connected_later")]
    public void EveryFrameDroppedForWantOfAHandshakeIsMidstreamWithoutWaitingOutTheGrace(
        int? preexisting, string hintKey)
    {
        _preexisting = preexisting;
        StopFollowing();
        using var controller = Build();
        controller.Start();

        // The wire shape of a mid-connection attach: nearly everything has no tracked stream
        // at all because the handshake predates the capture, and only the few connections that
        // showed one direction's SYN and not the other's land in dropped_no_syn. The system
        // lists the game's connections on this address, which is what makes them the game's.
        Source.IngressCounters = new CaptureIngressCounters(
            RawPackets: 400, DroppedNoStream: 380, DroppedNoSyn: 20,
            GameConnections: 2, GameConnectionsNow: 2);
        controller.Poll();

        var snapshot = controller.Snapshot();
        Assert.Equal(CaptureSilentReason.Midstream, snapshot.SilentReason);
        Assert.Equal(hintKey, snapshot.Hint?.Key);
        Assert.Equal(400, snapshot.RawPacketsObserved);
        Assert.Equal(0, snapshot.PacketsObserved);
        Assert.True(snapshot.UptimeMs < (long)CaptureController.LivenessGrace.TotalMilliseconds);

        var wire = CaptureWire.CaptureStatus(snapshot);
        Assert.Equal(400, wire["raw_packets_observed"]!.GetValue<long>());
        Assert.Equal(380, wire["ingress"]!["dropped_no_stream"]!.GetValue<long>());
        Assert.Equal(20, wire["ingress"]!["dropped_no_syn"]!.GetValue<long>());
    }

    /// <summary>
    /// Review 2026-12-16. The rejection that completes the verdict is reported on the decode thread, which holds the
    /// reassembly lock - and through it the Npcap reader - while it reports. Whether the verdict starts the automatic
    /// path recovery used to be decided by reading the follow setting from the database there, under the controller's
    /// gate, so a database write in progress held the network reader up. The verdict, and the recovery it starts,
    /// are reached without waiting for the database.
    /// </summary>
    [Fact]
    public async Task AVerdictReachedOnTheDecodeThreadNeverWaitsForTheDatabase()
    {
        _preexisting = 0;
        using var controller = Build();
        controller.Start();
        Source.IngressCounters = new CaptureIngressCounters(
            RawPackets: 400, DroppedNoStream: 380, DroppedNoSyn: 20, GameConnections: 2, GameConnectionsNow: 2);

        await using (var blocker = new DatabaseBlocker(_database.Database))
        {
            await blocker.Entered.WaitAsync(TimeSpan.FromSeconds(5));
            var rejected = Task.Factory.StartNew(Source.PushDecodeError, CancellationToken.None,
                TaskCreationOptions.LongRunning, TaskScheduler.Default);
            Assert.Same(rejected, await Task.WhenAny(rejected, Task.Delay(TimeSpan.FromSeconds(2))));
        }

        var snapshot = controller.Snapshot();
        Assert.Equal(CaptureSilentReason.Midstream, snapshot.SilentReason);
        Assert.Equal(PathRecoveryState.Recovering, snapshot.PathRecovery.State);
    }

    /// <summary>
    /// Audit 2026-10-03, OA-6. Before login the game holds no connection, while other programs'
    /// long-lived connections fill the adapter with continuations nobody saw the handshake of.
    /// Every frame dropped is then not evidence about the game, and telling the player to log
    /// out and in -- and latching the session as midstream -- would be wrong.
    /// </summary>
    [Fact]
    public void EveryFrameDroppedWhileTheGameHoldsNoConnectionIsNotMidstream()
    {
        _preexisting = 0;
        StopFollowing();
        using var controller = Build();
        controller.Start();

        Source.IngressCounters = new CaptureIngressCounters(
            RawPackets: 400, DroppedNoStream: 400, GameConnectionsNow: 0);
        controller.Poll();

        var snapshot = controller.Snapshot();
        Assert.Equal(CaptureSilentReason.None, snapshot.SilentReason);
        Assert.Null(snapshot.Hint);
        Assert.False(snapshot.MidstreamSuspected);
    }

    [Fact]
    public void OrdinaryBackgroundChatterIsTooSmallASampleToAccuseTheStartupOrder()
    {
        // The pcap filter is "this local address", not "this process", so a handful of frames
        // from another program's long-lived connection is enough to make every observed frame
        // a discarded one. That sample is too small to accuse the startup order.
        _preexisting = 0;
        StopFollowing();
        using var controller = Build();
        controller.Start();

        Source.IngressCounters = new CaptureIngressCounters(RawPackets: 6, DroppedNoStream: 6);
        controller.Poll();

        Assert.Equal(CaptureSilentReason.None, controller.Snapshot().SilentReason);
        Assert.Null(controller.Snapshot().Hint);
    }

    [Fact]
    public void NoPacketAtAllOnTheSelectedAdapterIsReportedAsSuchAfterAMinute()
    {
        _preexisting = 0;
        StopFollowing();
        using var controller = Build();
        controller.Start();

        _uptime = TimeSpan.FromSeconds(61);
        controller.Poll();

        var snapshot = controller.Snapshot();
        Assert.Equal(CaptureSilentReason.NoPacketsOnAdapter, snapshot.SilentReason);
        Assert.False(snapshot.MidstreamSuspected);
        Assert.Equal(CaptureController.NoPacketsHint, snapshot.Hint);
        Assert.Contains("重新检测网络路径", snapshot.Hint!.Chinese, StringComparison.Ordinal);
        Assert.DoesNotContain("关闭加速器", snapshot.Hint.Chinese, StringComparison.Ordinal);
        Assert.Equal("NO_PACKETS_ON_ADAPTER", CaptureWire.CaptureStatus(snapshot)["silent_reason"]!.GetValue<string>());
    }

    [Fact]
    public void TrafficThatNeverBelongsToTheGameIsReportedAsAnOwnershipProblem()
    {
        _preexisting = 0;
        StopFollowing();
        using var controller = Build();
        controller.Start();

        Source.IngressCounters = new CaptureIngressCounters(RawPackets: 900, UnconfirmedTuples: 4);
        _uptime = TimeSpan.FromSeconds(61);
        controller.Poll();

        var snapshot = controller.Snapshot();
        Assert.Equal(CaptureSilentReason.NoStreamOwnership, snapshot.SilentReason);
        Assert.Equal(CaptureController.NoOwnershipHint, snapshot.Hint);
        Assert.Equal(4, CaptureWire.CaptureStatus(snapshot)["ingress"]!["unconfirmed_tuples"]!.GetValue<long>());
    }

    /// <summary>
    /// Audit 2026-11-03, A1-5. At the title screen the game holds no connection on any interface,
    /// so other programs' traffic after a quiet minute says nothing about where the game's traffic
    /// goes: no verdict, no advice and no recovery episode. Once the game holds a connection that
    /// this capture does not see, the verdict stands as before.
    /// </summary>
    [Fact]
    public void AGameThatHasNotConnectedAnywhereIsNotJudgedSilent()
    {
        _preexisting = 0;
        using var controller = Build();
        controller.Start();
        _tcp.With(4321);
        Source.IngressCounters = new CaptureIngressCounters(RawPackets: 900, UnconfirmedTuples: 4);

        _uptime = TimeSpan.FromSeconds(61);
        controller.Poll();
        _uptime = TimeSpan.FromSeconds(200);
        controller.Poll();

        var snapshot = controller.Snapshot();
        Assert.Equal(CaptureSilentReason.None, snapshot.SilentReason);
        Assert.Null(snapshot.Hint);
        Assert.Equal(PathRecoverySnapshot.None, snapshot.PathRecovery);
        Assert.Single(_sources);

        _tcp.With(4321, "10.9.9.9");
        _uptime = TimeSpan.FromSeconds(201);
        controller.Poll();
        Assert.Equal(CaptureSilentReason.NoStreamOwnership, controller.Snapshot().SilentReason);
    }

    /// <summary>
    /// Audit 2026-11-03, A1-4. Once the game is readable -- the player logged in again, as asked --
    /// neither "already connected" sentence may remain: following it would restart the software
    /// while logged in and cause the very late attach it warns about.
    /// </summary>
    [Fact]
    public void TheAlreadyConnectedWarningsStopOnceTheGameIsReadable()
    {
        _preexisting = 2;
        using var controller = Build();
        controller.Start();
        Source.IngressCounters = new CaptureIngressCounters(GameConnections: 5);

        Source.PushOpcode(0x0142, payloadLength: 16);

        var snapshot = WaitFor(controller, status => status.PathRecovery.State == PathRecoveryState.None);
        Assert.DoesNotContain(snapshot.Warnings,
            warning => warning.Key == Contracts.Texts.CollectorTexts.CaptureWarningPreexisting().Key);
    }

    /// <summary>
    /// Re-review 2026-11-03, RV1-2. A connection that reconnected on its own -- the chat server --
    /// decodes, while the zone connection the game held at start is still listed and still
    /// unreadable. The warning stays until every listed connection is one this capture saw open.
    /// </summary>
    [Fact]
    public void TheAlreadyConnectedWarningStaysWhileAConnectionHeldAtStartIsStillInUse()
    {
        _preexisting = 2;
        using var controller = Build();
        controller.Start();
        Source.IngressCounters = new CaptureIngressCounters(
            GameConnections: 3, GameConnectionsNow: 2, GameConnectionsReadable: 1);

        Source.PushOpcode(0x0142, payloadLength: 16);

        var snapshot = WaitFor(controller, status => status.PathRecovery.State == PathRecoveryState.None);
        Assert.Contains(snapshot.Warnings,
            warning => warning.Key == Contracts.Texts.CollectorTexts.CaptureWarningPreexisting().Key);

        // After the relog every listed connection is one this capture saw open.
        Source.IngressCounters = new CaptureIngressCounters(
            GameConnections: 5, GameConnectionsNow: 3, GameConnectionsReadable: 3);
        Assert.DoesNotContain(controller.Snapshot().Warnings,
            warning => warning.Key == Contracts.Texts.CollectorTexts.CaptureWarningPreexisting().Key);
    }

    [Fact]
    public void AnUnchangedSilentPlanIsInspectedWithoutDiscardingItsDecoder()
    {
        // Reinspect the plan before asking the player; an unchanged listener should keep
        // waiting for new handshakes rather than losing state on an unconditional restart.
        _preexisting = 0;
        using var controller = Build();
        controller.Start();

        _uptime = TimeSpan.FromSeconds(61);
        controller.Poll();

        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Single(_sources);

        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Single(_sources);

        // Even after the recovery deadline, the source is not recreated without new paths.
        _uptime = TimeSpan.FromSeconds(200);
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Single(_sources);
        Assert.Equal(CaptureSilentReason.NoPacketsOnAdapter, controller.Snapshot().SilentReason);
    }

    [Fact]
    public void AnAdapterTheUserChoseIsNeverSwappedOutFromUnderThem()
    {
        _preexisting = 0;
        using var controller = Build();
        controller.Start("wifi");

        _uptime = TimeSpan.FromSeconds(61);
        controller.Poll();

        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Single(_sources);
        Assert.Equal(CaptureSilentReason.NoPacketsOnAdapter, controller.Snapshot().SilentReason);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void NormalCapturePreparesAutomaticPathsButRetainsExplicitAdapterScope(bool manual)
    {
        _preexisting = 0;
        _adapters.Add("opaque-tunnel", "Unnamed interface", addresses: new[] { "10.24.0.2", "10.24.0.3" });
        _adapters.Add(CapturePathPlan.LoopbackDeviceId, "Any display name", isLoopback: true);
        _adapters.Add("offline", "Offline interface", isUp: false, addresses: "10.25.0.2");
        using var controller = Build();

        controller.Start(manual ? "wifi" : null);

        var options = Assert.IsType<CaptureStartOptions>(Source.LastOptions);
        var plan = Assert.IsType<CapturePathPlan>(options.PathPlan);
        Assert.Equal(!manual, plan.Automatic);
        Assert.Equal("wifi", options.AdapterId);
        if (manual)
        {
            Assert.Equal("wifi", Assert.Single(plan.Bindings).AdapterId);
        }
        else
        {
            Assert.Equal(3, plan.Bindings.Count);
            Assert.Contains(plan.Bindings, binding => binding.AdapterId == "wifi");
            var tunnel = Assert.Single(plan.Bindings, binding => binding.AdapterId == "opaque-tunnel");
            Assert.Equal(new[] { "10.24.0.2", "10.24.0.3" }, tunnel.LocalAddresses.Select(address => address.ToString()));
            Assert.True(Assert.Single(plan.Bindings,
                binding => binding.AdapterId == CapturePathPlan.LoopbackDeviceId).IsLoopback);
        }
        Assert.DoesNotContain(plan.Bindings, binding => binding.AdapterId == "offline");
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void CanonicalLoopbackCanStartWithoutAnOrdinaryBindAddress(bool manual)
    {
        _preexisting = 0;
        _tcp.With(4321); // Before login there is no ordinary interface to recommend.
        var adapters = new FakeAdapterProvider()
            .Add(CapturePathPlan.LoopbackDeviceId, "Any display name", isLoopback: true);
        using var controller = Build(adapters);

        controller.Start(manual ? CapturePathPlan.LoopbackDeviceId : null);

        Assert.Equal(CaptureControllerState.Running, controller.State);
        var options = Assert.IsType<CaptureStartOptions>(Source.LastOptions);
        Assert.Null(options.BindAddress);
        var plan = Assert.IsType<CapturePathPlan>(options.PathPlan);
        var binding = Assert.Single(plan.Bindings);
        Assert.Equal(CapturePathPlan.LoopbackDeviceId, binding.AdapterId);
        Assert.True(binding.IsLoopback);
        Assert.Contains(System.Net.IPAddress.Loopback, binding.LocalAddresses);
    }

    [Fact]
    public void OrdinaryTrafficWithoutGameOwnershipReplansANewVirtualPathOnce()
    {
        _preexisting = 0;
        using var controller = Build();
        controller.Start();
        var first = Source;
        var originalPlan = Assert.IsType<CapturePathPlan>(first.LastOptions!.PathPlan);
        Assert.Single(originalPlan.Bindings);
        first.IngressCounters = new CaptureIngressCounters(RawPackets: 900, UnconfirmedTuples: 4);

        // An accelerator creates a virtual interface after the original cold capture started.
        // The old interface still has abundant ordinary traffic, and remains recommended.
        _adapters.Add("new-tunnel", "Unnamed interface", addresses: "10.24.0.2");
        _uptime = TimeSpan.FromSeconds(61);
        controller.Poll();

        Assert.Equal(CaptureControllerState.Idle, controller.State);
        Assert.Single(_sources);
        Assert.False(first.IsRunning);
        Assert.Equal(1, first.StopCount);

        // Releasing the source and starting its replacement occur on separate follow ticks.
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(2, _sources.Count);
        var replacementPlan = Assert.IsType<CapturePathPlan>(Source.LastOptions!.PathPlan);
        Assert.True(replacementPlan.Automatic);
        Assert.Equal(2, replacementPlan.Bindings.Count);
        Assert.Contains(replacementPlan.Bindings, binding => binding.AdapterId == "new-tunnel");
        Assert.Equal(1, first.StopCount);

        // Continued silence cannot turn the per-game recheck into a restart loop.
        Source.IngressCounters = new CaptureIngressCounters(RawPackets: 1800, UnconfirmedTuples: 8);
        _uptime = TimeSpan.FromSeconds(200);
        controller.Poll();
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(2, _sources.Count);
        Assert.Equal(0, Source.StopCount);
        Assert.Equal(CaptureSilentReason.NoStreamOwnership, controller.Snapshot().SilentReason);
    }

    [Fact]
    public void OrdinaryTrafficWithoutGameOwnershipKeepsAnUnchangedAutomaticPlan()
    {
        _preexisting = 0;
        _adapters.Add("tunnel", "Unnamed interface", addresses: "10.24.0.2");
        using var controller = Build();
        controller.Start();
        var source = Source;
        var originalPlan = Assert.IsType<CapturePathPlan>(source.LastOptions!.PathPlan);
        source.IngressCounters = new CaptureIngressCounters(RawPackets: 900, UnconfirmedTuples: 4);
        _uptime = TimeSpan.FromSeconds(61);

        controller.Poll();
        controller.Poll();

        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Single(_sources);
        Assert.Equal(0, source.StopCount);
        Assert.Same(originalPlan, source.LastOptions!.PathPlan);
        Assert.Equal(CaptureSilentReason.NoStreamOwnership, controller.Snapshot().SilentReason);
    }

    [Fact]
    public void OrdinaryTrafficWithoutGameOwnershipNeverExpandsExplicitManualScope()
    {
        _preexisting = 0;
        using var controller = Build();
        controller.Start("wifi");
        var source = Source;
        source.IngressCounters = new CaptureIngressCounters(RawPackets: 900, UnconfirmedTuples: 4);
        _adapters.Add("new-tunnel", "Unnamed interface", addresses: "10.24.0.2");
        _tcp.With(4321, "10.24.0.2");
        _uptime = TimeSpan.FromSeconds(61);

        controller.Poll();
        controller.Poll();

        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Single(_sources);
        Assert.Equal(0, source.StopCount);
        var plan = Assert.IsType<CapturePathPlan>(source.LastOptions!.PathPlan);
        Assert.False(plan.Automatic);
        Assert.Equal("wifi", Assert.Single(plan.Bindings).AdapterId);
        Assert.Equal(CaptureSilentReason.NoStreamOwnership, controller.Snapshot().SilentReason);
    }

    /// <inheritdoc />
    public void Dispose()
    {
        foreach (var source in _sources)
        {
            source.Dispose();
        }

        _database.Dispose();
    }

    private CaptureController Build(IAdapterProvider? adapters = null) => new(
        Services(_database, _settings, _processes, adapters ?? _adapters, _tcp, CreateSource) with
        {
            StatusListener = _status,
            Uptime = () => _uptime,
            ProcessUptime = () => _uptime,
        });

    /// <summary>
    /// Turns off the follow poll's own reaction to a silent capture, so a test can inspect
    /// the verdict instead of racing the automatic adapter retry that follows from it.
    /// </summary>
    private void StopFollowing() =>
        _settings.SetSetting(CaptureController.FollowGameSetting, "false");

    private ICaptureSource CreateSource()
    {
        var source = new FakeCaptureSource { PreexistingTcpConnections = _preexisting };
        _sources.Add(source);
        return source;
    }

    private void WaitForStatus(string message) =>
        Poll.Until(() => _status.Entries.Any(entry => entry.Message == message),
            "the midstream verdict never reached a status listener");
}
