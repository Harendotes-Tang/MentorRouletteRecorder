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
    public void RefusesAnAdapterThatDoesNotExist()
    {
        WithGame();
        using var controller = Build();

        var error = Assert.Throws<CollectorException>(() => controller.Start("no-such-adapter"));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
        Assert.Equal("adapter_id", error.Field);
    }

    [Fact]
    public void RefusesAnExplicitAdapterWithoutAnIpv4BindAddress()
    {
        _adapters.Add("no-ipv4", "No IPv4 adapter");
        WithGame();
        using var controller = Build();

        var error = Assert.Throws<CollectorException>(() => controller.Start("no-ipv4"));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
        Assert.Equal("adapter_id", error.Field);
        Assert.Contains("IPv4", error.Message, StringComparison.Ordinal);
        Assert.Equal(0, StartCount);
    }

    [Fact]
    public void AStaleAdapterPreferenceYieldsToTheOneActuallyCarryingTheGame()
    {
        // The 加速器/VPN case. Honouring the remembered card binds capture to an address the
        // game no longer uses, and the pcap filter then drops every packet: a capture that
        // reports RUNNING and observes nothing for the whole session.
        WithGame();
        _adapters.Add("vpn", "VPN", addresses: "10.8.0.2");
        _settings.SetSetting(CaptureController.AdapterSetting, "\"vpn\"");
        using var controller = Build();

        var adapters = controller.RescanAdapters();
        var vpn = adapters.Single(adapter => adapter.Id == "vpn");
        var wifi = adapters.Single(adapter => adapter.Id == "wifi");

        Assert.True(vpn.PreferenceStale);
        Assert.False(vpn.Recommended);
        Assert.True(wifi.Recommended);
        Assert.False(wifi.PreferenceStale);
        Assert.True(CaptureWire.Adapter(vpn)["preference_stale"]!.GetValue<bool>());
        Assert.False(CaptureWire.Adapter(vpn)["has_game_connection"]!.GetValue<bool>());
        Assert.True(CaptureWire.Adapter(wifi)["has_game_connection"]!.GetValue<bool>());

        // The capture follows the traffic, not the remembered preference.
        Assert.Equal("wifi", controller.Start().AdapterId);
    }

    [Fact]
    public void ARememberedAdapterIsKeptWhileNoOtherAdapterCarriesTheGame()
    {
        WithGame(withTraffic: false);
        _adapters.Add("vpn", "VPN", addresses: "10.8.0.2");
        _settings.SetSetting(CaptureController.AdapterSetting, "\"vpn\"");
        using var controller = Build();

        var vpn = controller.RescanAdapters().Single(adapter => adapter.Id == "vpn");

        Assert.True(vpn.Recommended);
        Assert.False(vpn.PreferenceStale);
    }

    [Fact]
    public void BeforeTheFirstConnectionTheDefaultRouteCarriesTheGuess()
    {
        // At the title screen the game has no connection to follow, and that is exactly the
        // moment capture has to be listening already: the Oodle stream can only be decoded
        // from the connection's first packet.
        WithGame(withTraffic: false);
        _adapters.Add("eth", "Ethernet", hasDefaultRoute: true, addresses: "192.168.31.5");
        using var controller = Build();

        Assert.Equal("eth", controller.Start().AdapterId);
    }

    /// <summary>
    /// Audit 2026-10-03, OB-4. With two cards that both have a gateway, the one Windows routes
    /// through is decided by the routing table, not by the order the cards are listed in.
    /// </summary>
    [Fact]
    public void BeforeTheFirstConnectionTheRouteWindowsWouldTakeBeatsListingOrder()
    {
        WithGame(withTraffic: false);
        _adapters.Add("eth", "Ethernet", hasDefaultRoute: true, addresses: "192.168.31.5");
        _adapters.Add("wlan", "WLAN", hasDefaultRoute: true, preferredRoute: true, addresses: "192.168.43.9");
        using var controller = Build();

        Assert.Equal("wlan", controller.Start().AdapterId);
    }

    /// <summary>
    /// Audit 2026-10-03, OB-4. A full-tunnel VPN or 加速器 card routes everything through itself
    /// without a default gateway of its own; the routing table still names it.
    /// </summary>
    [Fact]
    public void BeforeTheFirstConnectionATunnelWithoutAGatewayIsChosenWhenWindowsRoutesThroughIt()
    {
        WithGame(withTraffic: false);
        _adapters.Add("eth", "Ethernet", hasDefaultRoute: true, addresses: "192.168.31.5");
        _adapters.Add("tun", "Accelerator", preferredRoute: true, addresses: "10.8.0.2");
        using var controller = Build();

        Assert.Equal("tun", controller.Start().AdapterId);
    }

    /// <summary>
    /// The route lookup itself, on this machine: one interface at most can be the route, and
    /// it is one that is up and has an address to bind to. A machine with no route has none;
    /// one with a usable default gateway has exactly one, so a lookup that never names anything
    /// fails here wherever there is a route to find (R4, L-B3).
    /// </summary>
    [Fact]
    public void TheRealRouteLookupNamesAtMostOneUsableInterface()
    {
        var adapters = SystemAdapterProvider.Instance.List();
        var routed = adapters.Where(adapter => adapter.PreferredRoute).ToArray();

        Assert.True(routed.Length <= 1, string.Join(", ", routed.Select(adapter => adapter.FriendlyName)));
        if (adapters.Any(adapter => adapter.IsUp && !adapter.IsLoopback && adapter.HasDefaultRoute &&
                adapter.IPv4Addresses.Count > 0))
        {
            Assert.Single(routed);
        }

        Assert.All(routed, adapter =>
        {
            Assert.True(adapter.IsUp);
            Assert.False(adapter.IsLoopback);
            Assert.NotEmpty(adapter.IPv4Addresses);
        });
    }

    /// <summary>
    /// The routing table's answer marks exactly the interface it names, by IPv4 index, and nothing when the table cannot
    /// answer or names an interface that is not listed. A fixed answer makes this the same on every machine; the real
    /// lookup above depends on the machine's routes (R4, L-B3).
    /// </summary>
    [Fact]
    public void TheRoutingTablesAnswerMarksExactlyTheInterfaceItNames()
    {
        static AdapterInfo[] Routed(int? answer) =>
            new SystemAdapterProvider(() => answer).List().Where(adapter => adapter.PreferredRoute).ToArray();

        Assert.True(Assert.Single(Routed(System.Net.NetworkInformation.NetworkInterface.LoopbackInterfaceIndex)).IsLoopback);
        foreach (var nic in System.Net.NetworkInformation.NetworkInterface.GetAllNetworkInterfaces())
        {
            int? index;
            try
            {
                index = nic.GetIPProperties().GetIPv4Properties()?.Index;
            }
            catch (Exception ex) when (ex is System.Net.NetworkInformation.NetworkInformationException
                                           or PlatformNotSupportedException)
            {
                continue; // Listed without an index, as the provider does; nothing can name it.
            }

            if (index is { } named)
                Assert.Equal(nic.Name, Assert.Single(Routed(named)).FriendlyName);
        }

        Assert.Empty(Routed(null));
        Assert.Empty(Routed(int.MaxValue));
    }

    /// <summary>
    /// Audit 2026-10-03, OB-4. A connection table that cannot be read says nothing about the
    /// game, so it is not "no connection yet": the game may well be talking on another card.
    /// Nothing is guessed, and the follow poll asks again on its next tick.
    /// </summary>
    [Theory]
    [InlineData(false)]
    [InlineData(true)] // What Machina's ProcessTCPInfo throws when GetExtendedTcpTable fails.
    public void AnUnreadableConnectionTableIsNotMistakenForAGameWithNoConnectionYet(bool win32)
    {
        WithGame(withTraffic: false);
        _adapters.Add("eth", "Ethernet", hasDefaultRoute: true, preferredRoute: true, addresses: "192.168.31.5");
        _tcp.Failure = win32
            ? new System.ComponentModel.Win32Exception(122, "simulated TCP table failure")
            : new InvalidOperationException("simulated TCP table failure");
        using var controller = Build();

        Assert.DoesNotContain(controller.RescanAdapters(), adapter => adapter.Recommended);
        var error = Assert.Throws<CollectorException>(() => controller.Start());
        Assert.Equal(ErrorCodes.BadRequest, error.Code);
        Assert.Equal("adapter_id", error.Field);
    }

    [Fact]
    public void RefusesToGuessAnAdapter_WhenTheGamesTrafficCannotBeLocated()
    {
        WithGame(withTraffic: false);
        using var controller = Build();

        var error = Assert.Throws<CollectorException>(() => controller.Start());

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
        Assert.Equal("adapter_id", error.Field);

        // The 2026-11-03 report: the Desktop had the code alone and called this "an unrecognised
        // problem" while the refusal had said which card to choose. The status carries the
        // refusal's sentence beside the code, with its catalogue reference for the interface
        // language (contracts/CHANGELOG.md 2026-11-04).
        var snapshot = controller.Snapshot();
        Assert.Equal(ErrorCodes.BadRequest, snapshot.LastErrorCode);
        Assert.Equal("capture.start.adapter_undetermined", snapshot.LastErrorText?.Key);
        var wire = CaptureWire.CaptureStatus(snapshot);
        Assert.Equal(ErrorCodes.BadRequest, wire["last_error_code"]!.GetValue<string>());
        Assert.Equal(error.Message, wire["last_error_text"]!.GetValue<string>());
        Assert.Equal("capture.start.adapter_undetermined", wire["last_error_ref"]!["key"]!.GetValue<string>());
    }

    /// <summary>
    /// <c>last_error_text</c> travels scrubbed like the report's <c>last_error_detail</c>, and
    /// <c>last_error_ref</c> only beside exactly the sentence it names: never beside a redacted
    /// one, whose arguments would carry what the scrubber took out, never for a message worded
    /// outside the catalogue, and never without a code.
    /// </summary>
    [Fact]
    public void TheLastErrorSentenceIsScrubbedAndReferencedOnlyWhenUnchanged()
    {
        WithGame(withTraffic: false);
        using var controller = Build();
        Assert.Throws<CollectorException>(() => controller.Start());
        var refused = controller.Snapshot();
        var text = CollectorTexts.CaptureStartAdapterUndetermined();

        var redacted = CaptureWire.CaptureStatus(refused with
        {
            LastErrorMessage = text.Chinese + " 10.0.0.7",
            LastErrorText = text,
        });
        Assert.Equal(text.Chinese + " [ip]", redacted["last_error_text"]!.GetValue<string>());
        Assert.Null(redacted["last_error_ref"]);

        var plain = CaptureWire.CaptureStatus(refused with { LastErrorText = null });
        Assert.Equal(text.Chinese, plain["last_error_text"]!.GetValue<string>());
        Assert.Null(plain["last_error_ref"]);

        var healthy = CaptureWire.CaptureStatus(refused with { LastErrorCode = null });
        Assert.Null(healthy["last_error_code"]);
        Assert.Null(healthy["last_error_text"]);
        Assert.Null(healthy["last_error_ref"]);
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

    /// <summary>
    /// A card that vanished from the device list is a readiness wait, not a driver fault.
    ///
    /// Reporting it as ERR_NPCAP_MISSING buys a thirty-second back-off behind a message telling
    /// the user to reinstall Npcap. The card -- or a better one -- is usually back on the very
    /// next tick, and the point of the one-second poll is to be listening before the client
    /// opens its connection (review finding H-1).
    /// </summary>
    [Fact]
    public void AVanishedAdapterIsRetriedOnTheNextTickRatherThanBackedOffFor30Seconds()
    {
        WithGame();
        _startFailure = NpcapPacketReader.AdapterListChanged("wifi");
        _settings.SetSetting(CaptureController.FollowGameSetting, "true");
        using var controller = new CaptureController(Services() with
        {
            FollowRetryInterval = TimeSpan.FromMinutes(5),
        });

        // Counted as attempts, not successes: the source is refused before it starts.
        controller.Poll();
        Assert.Single(_sources);

        // A driver back-off would skip this tick entirely.
        controller.Poll();
        Assert.Equal(2, _sources.Count(source => source is not null));

        var snapshot = controller.Snapshot();
        Assert.Equal(ErrorCodes.BadRequest, snapshot.LastErrorCode);
        Assert.DoesNotContain("Npcap", snapshot.LastErrorMessage!, StringComparison.OrdinalIgnoreCase);
        Assert.Equal(CaptureControllerState.Idle, snapshot.State);
    }

    /// <summary>
    /// Audit 2026-10-20, A1-3. The recommended card can be missing from Npcap's own device list for
    /// good - a PPPoE dial-up connection, a card the Npcap filter is not bound to. Every attempt gets
    /// as far as the source, so it writes a capture session row and runs the pipeline's start and stop
    /// work, and at the one-second readiness cadence that went on for as long as the game ran. A card
    /// that is back on the next tick still gets its quick retries; after a few, the attempt waits the
    /// ordinary follow back-off.
    /// </summary>
    [Fact]
    public void AnAdapterNpcapKeepsNotListingIsRetriedQuicklyOnlyAFewTimes()
    {
        WithGame();
        _startFailure = NpcapPacketReader.AdapterListChanged("wifi");
        long elapsedMs = 0;
        using var controller = new CaptureController(Services() with
        {
            ProcessUptime = () => TimeSpan.FromMilliseconds(Interlocked.Read(ref elapsedMs)),
        });

        for (var tick = 0; tick < 10; tick++)
        {
            controller.Poll();
            Interlocked.Add(ref elapsedMs, 1_000);
        }

        Assert.Equal(3, _sources.Count);
        Assert.Equal(3, _lifecycle.Events.Count(entry => entry == "started"));
        Assert.Equal(3, CaptureSessionRowCount());
        Assert.Equal(CaptureControllerState.Idle, controller.State);
        Assert.Equal(ErrorCodes.BadRequest, controller.Snapshot().LastErrorCode);

        // Still retried, thirty seconds after the last quick attempt; once the card is there, it starts.
        Interlocked.Exchange(ref elapsedMs, 31_999);
        controller.Poll();
        Assert.Equal(3, _sources.Count);
        _startFailure = null;
        Interlocked.Exchange(ref elapsedMs, 32_000);
        controller.Poll();
        Assert.Equal(4, _sources.Count);
        Assert.Equal(CaptureControllerState.Running, controller.State);
    }

    /// <summary>
    /// Re-review 2026-10-20, RV1-2. The thirty-second wait is for the card Npcap keeps not listing. A player who turns the
    /// 加速器 off and logs in again in the same game process moves the game's traffic to a card Npcap does list; waiting out
    /// the interval there would miss the new zone connection's handshake, so a different recommended card is tried at once.
    /// </summary>
    [Fact]
    public void ADifferentRecommendedCardIsTriedAtOnceDuringTheMissingCardBackOff()
    {
        WithGame();
        _adapters.Add("eth", "Ethernet", addresses: "192.168.31.5");
        _startFailure = NpcapPacketReader.AdapterListChanged("wifi");
        long elapsedMs = 0;
        using var controller = new CaptureController(Services() with
        {
            ProcessUptime = () => TimeSpan.FromMilliseconds(Interlocked.Read(ref elapsedMs)),
        });

        for (var tick = 0; tick < 5; tick++)
        {
            controller.Poll();
            Interlocked.Add(ref elapsedMs, 1_000);
        }

        Assert.Equal(3, _sources.Count);

        // The game's traffic moves to the Ethernet card, well inside the thirty seconds.
        _tcp.With(4321, "192.168.31.5");
        _startFailure = null;
        controller.Poll();

        Assert.Equal(4, _sources.Count);
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal("eth", controller.Snapshot().AdapterId);
    }

    private int CaptureSessionRowCount() => _database.Database.Read(connection =>
    {
        using var command = connection.CreateCommand();
        command.CommandText = "SELECT COUNT(*) FROM capture_sessions";
        return Convert.ToInt32(command.ExecuteScalar(), System.Globalization.CultureInfo.InvariantCulture);
    });

    /// <summary>
    /// Two overlapping ticks of the follow timer must not leave CAPTURE_ALREADY_RUNNING in
    /// last_error for the rest of a perfectly healthy session (review finding L-1).
    /// </summary>
    [Fact]
    public async Task OverlappingPollTicksNeitherRaceNorRecordAnAlreadyRunningError()
    {
        WithGame();
        _settings.SetSetting(CaptureController.FollowGameSetting, "true");
        var adapters = new GatedAdapterProvider(_adapters);
        using var controller = new CaptureController(Services() with { Adapters = new AdapterEnumerator(adapters, _tcp) });

        // A pre-flight that outran the interval: the first tick is held inside its adapter listing while three more
        // fire. Four ticks merely started together were not made to overlap (R4, L-B2).
        var first = Task.Factory.StartNew(controller.Poll, CancellationToken.None,
            TaskCreationOptions.LongRunning, TaskScheduler.Default);
        try
        {
            Assert.True(adapters.Entered.Wait(TimeSpan.FromSeconds(5)));
            var overlapping = Task.Factory.StartNew(() =>
            {
                for (var tick = 0; tick < 3; tick++) controller.Poll();
            }, CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default);

            // They return at once, without a pre-flight of their own.
            Assert.Same(overlapping, await Task.WhenAny(overlapping, Task.Delay(TimeSpan.FromSeconds(5))));
            Assert.Equal(1, adapters.Listings);
        }
        finally
        {
            adapters.Release.Set();
        }

        await first.WaitAsync(TimeSpan.FromSeconds(10));
        Assert.Equal(1, StartCount);
        var snapshot = controller.Snapshot();
        Assert.Equal(CaptureControllerState.Running, snapshot.State);
        Assert.Null(snapshot.LastErrorCode);

        // And a poll issued while a start is already in force stays quiet.
        controller.Poll();
        Assert.Null(controller.Snapshot().LastErrorCode);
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

    [Fact]
    public void RefusesToStopWhenNothingIsRunning()
    {
        using var controller = Build();

        Assert.Equal(ErrorCodes.CaptureNotRunning, Assert.Throws<CollectorException>(controller.Stop).Code);
    }

    [Fact]
    public void RemembersTheAdapterTheUserChose()
    {
        WithGame();
        using var controller = Build();

        controller.Start("wifi");
        controller.Stop();

        Assert.Equal("\"wifi\"", _settings.GetSetting(CaptureController.AdapterSetting));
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
    public void FollowStartsCaptureWhenTheGameAppears()
    {
        _settings.SetSetting(CaptureController.FollowGameSetting, "true");
        using var controller = Build();

        controller.Poll();
        Assert.Equal(CaptureControllerState.Idle, controller.State);

        WithGame();
        controller.Poll();

        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(1, StartCount);
    }

    [Fact]
    public void FollowIsOnByDefault()
    {
        // Nothing written to capture.follow_game or the legacy capture.autostart: the poll
        // still starts capture, because the Oodle stream can only be read from the start of
        // a connection and nobody should have to remember to press a button before login.
        WithGame();
        using var controller = Build();

        Assert.True(controller.FollowGameEnabled);
        controller.Poll();

        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(1, StartCount);
    }

    [Fact]
    public void FollowBacksOffAfterARefusedAutoStart()
    {
        WithGame();
        _startFailure = new CollectorException(ErrorCodes.NpcapMissing, "无法打开网卡。");
        using var controller = new CaptureController(Services() with
        {
            FollowRetryInterval = TimeSpan.FromHours(1),
        });

        controller.Poll();
        controller.Poll();
        controller.Poll();

        // One attempt, not one per tick: the refusal is recorded and retried later.
        Assert.Single(_sources);
        Assert.Equal(CaptureControllerState.Idle, controller.State);
        Assert.Equal(ErrorCodes.NpcapMissing, controller.Snapshot().LastErrorCode);

        // A manual start is never held back by the poll's back-off.
        Assert.Throws<CollectorException>(() => controller.Start());
        Assert.Equal(2, _sources.Count);
    }

    [Fact]
    public void FollowRetriesOnTheNextTickWhenGameTrafficIdentifiesTheAdapter()
    {
        WithGame(withTraffic: false);
        using var controller = new CaptureController(Services() with
        {
            FollowInterval = TimeSpan.FromSeconds(1),
            FollowRetryInterval = TimeSpan.FromHours(1),
        });

        controller.Poll();
        Assert.Empty(_sources);
        Assert.Equal(ErrorCodes.BadRequest, controller.Snapshot().LastErrorCode);

        _tcp.With(4321, "192.168.31.77");
        controller.Poll();

        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(1, StartCount);
    }

    [Fact]
    public void FollowRetriesOnTheNextTickWhenTheProfileBecomesReadable()
    {
        WithGame();
        _profile.Current = _profile.Current with { Status = ProfileStatus.None };
        using var controller = new CaptureController(Services() with
        {
            FollowInterval = TimeSpan.FromSeconds(1),
            FollowRetryInterval = TimeSpan.FromHours(1),
        });

        controller.Poll();
        Assert.Empty(_sources);
        Assert.Equal(ErrorCodes.ProfileUnsupported, controller.Snapshot().LastErrorCode);

        _profile.Current = _profile.Current with { Status = ProfileStatus.Verified };
        controller.Poll();

        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(1, StartCount);
    }

    [Fact]
    public void FollowRetriesOnceTheBackOffElapses()
    {
        WithGame();
        _startFailure = new CollectorException(ErrorCodes.NpcapMissing, "无法打开网卡。");
        using var controller = new CaptureController(Services() with
        {
            FollowRetryInterval = TimeSpan.Zero,
        });

        controller.Poll();
        controller.Poll();

        Assert.Equal(2, _sources.Count);
    }

    [Fact]
    public void FollowWaitsSilentlyWhileAnotherSessionHoldsTheCapture()
    {
        WithGame();
        var ownership = new CaptureOwnership();
        using var controller = new CaptureController(Services() with { Ownership = ownership });

        using (ownership.Acquire())
        {
            controller.Poll();
            controller.Poll();

            // Held by a validation session: no attempt, no error, no back-off.
            Assert.Equal(CaptureControllerState.Idle, controller.State);
            Assert.Empty(_sources);
            Assert.Null(controller.Snapshot().LastErrorCode);
        }

        // Released: the very next tick starts.
        controller.Poll();
        Assert.Equal(CaptureControllerState.Running, controller.State);
        Assert.Equal(1, StartCount);
    }

    [Fact]
    public void FollowDoesNothingWhenTheSettingIsOff()
    {
        _settings.SetSetting(CaptureController.FollowGameSetting, "false");
        WithGame();
        using var controller = Build();

        controller.Poll();

        Assert.Equal(CaptureControllerState.Idle, controller.State);
        Assert.Equal(0, StartCount);
    }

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

    private CaptureController Build() => new(Services());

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

    /// <summary>Holds the first adapter listing until released, as a slow pre-flight would; later listings pass.</summary>
    private sealed class GatedAdapterProvider(IAdapterProvider inner) : IAdapterProvider
    {
        private int _listings;
        public readonly ManualResetEventSlim Entered = new(), Release = new();

        public int Listings => Volatile.Read(ref _listings);

        public IReadOnlyList<AdapterInfo> List()
        {
            if (Interlocked.Increment(ref _listings) == 1)
            {
                Entered.Set();
                Release.Wait(TimeSpan.FromSeconds(30));
            }

            return inner.List();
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
