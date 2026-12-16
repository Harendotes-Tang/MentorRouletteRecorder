using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Storage.Repositories;
using static MentorRecorder.Collector.UnitTests.DeclaredCapture;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Which network card the controller captures on: an explicit choice, the card carrying the game's traffic over a
/// stale preference, the route Windows would take before the first connection, the refusal when nothing locates
/// the traffic, and the quick retries of a card Npcap does not list. The rest of the state machine is in
/// <see cref="CaptureControllerTests"/>, whose fixture this copies.
/// </summary>
public sealed class CaptureControllerAdapterTests : IDisposable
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
    private CollectorException? _startFailure;

    public CaptureControllerAdapterTests()
    {
        _settings = _database.Settings();
        _adapters.Add("wifi", "Wi-Fi", addresses: "192.168.31.77");
    }

    private int StartCount => _sources.Sum(source => source.StartCount);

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
