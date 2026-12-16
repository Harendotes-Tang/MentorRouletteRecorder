using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Runtime.InteropServices;

namespace MentorRecorder.Collector.Capture;

/// <summary>One local network interface, as far as capture is concerned.</summary>
/// <param name="Id">Interface identifier; opaque, used as <c>adapter_id</c> on the wire.</param>
/// <param name="FriendlyName">Name the user sees in Windows.</param>
/// <param name="Description">Driver description.</param>
/// <param name="IsUp">True when the interface is operational.</param>
/// <param name="IsLoopback">True for the loopback interface.</param>
/// <param name="IPv4Addresses">Unicast IPv4 addresses bound to the interface.</param>
/// <param name="HasDefaultRoute">True when the interface has an IPv4 default gateway.</param>
/// <param name="PreferredRoute">
/// True when Windows' own route lookup sends a connection to an internet address through this
/// interface: interface and route metrics decide it, and a tunnel that routes everything
/// through itself is named even without a default gateway of its own.
/// </param>
public sealed record AdapterInfo(
    string Id,
    string FriendlyName,
    string Description,
    bool IsUp,
    bool IsLoopback,
    IReadOnlyList<IPAddress> IPv4Addresses,
    bool HasDefaultRoute = false,
    bool PreferredRoute = false);

/// <summary>An adapter as it is shown to a client: addresses masked, carrier flag resolved.</summary>
/// <param name="Id">Opaque adapter identifier.</param>
/// <param name="FriendlyName">Name the user sees in Windows.</param>
/// <param name="Description">Driver description.</param>
/// <param name="IsUp">True when the interface is operational.</param>
/// <param name="IsLoopback">True for the loopback interface.</param>
/// <param name="MaskedIPv4">IPv4 addresses with the host part replaced, for display only.</param>
/// <param name="CarriesGameTraffic">
/// True when any TCP connection of the game process is bound to this interface, the web connections
/// components inside the client open included (<see cref="GameTrafficConnections"/>): at the title
/// screen these usually mark the routed card. <c>--capture-doctor</c> prints this as 「游戏流量」.
/// </param>
/// <param name="Recommended">True when this is the adapter capture should use.</param>
public sealed record CaptureAdapterView(
    string Id,
    string FriendlyName,
    string Description,
    bool IsUp,
    bool IsLoopback,
    IReadOnlyList<string> MaskedIPv4,
    bool CarriesGameTraffic,
    bool Recommended)
{
    /// <summary>Unmasked address Machina binds its capture to. Never rendered to a client.</summary>
    public IPAddress? BindAddress { get; init; }

    /// <summary>All raw local IPv4 addresses, retained only inside capture planning.</summary>
    internal IReadOnlyList<IPAddress> LocalAddresses { get; init; } = Array.Empty<IPAddress>();

    /// <summary>
    /// True when one of the game's connections that can carry its own traffic is bound to this
    /// interface: web connections and connections accepted by the game's own servers are left out
    /// (<see cref="GameTrafficConnections"/>). Path recovery decides with this which cards carry the
    /// game, so the web connections the client holds at the title screen neither make a card it
    /// cannot read look abandoned by the game nor open a recovery before login (audit 2026-12-06,
    /// A1-1). Equal to <see cref="CarriesGameTraffic"/> when that narrower reading failed.
    /// </summary>
    internal bool CarriesOwnGameTraffic => ConfirmedGameTraffic ?? CarriesGameTraffic;

    /// <summary>Null when the filtered TCP query failed. Only a positive reading warrants a UI badge.</summary>
    internal bool? ConfirmedGameTraffic { get; init; }

    /// <summary>
    /// True when this interface has an IPv4 default gateway, i.e. it is the one Windows would
    /// send a new connection over. Used only before the game has opened any connection at
    /// all, so capture can already be listening when it does.
    /// </summary>
    public bool HasDefaultRoute { get; init; }

    /// <summary>
    /// True when Windows' own route lookup sends a connection to an internet address through
    /// this interface. Preferred over <see cref="HasDefaultRoute"/> before the game has any
    /// connection, because it is the route actually taken rather than the first card listed.
    /// </summary>
    public bool PreferredRoute { get; init; }

    /// <summary>
    /// True when this is the adapter the user chose earlier and it no longer carries the
    /// game's traffic while another one does. Reported so the UI can explain the switch
    /// rather than capturing on a card with nothing on it.
    /// </summary>
    public bool PreferenceStale { get; init; }
}

/// <summary>Lists local network interfaces. Abstracted so masking and recommendation can be tested.</summary>
public interface IAdapterProvider
{
    /// <summary>Lists every interface on this machine.</summary>
    IReadOnlyList<AdapterInfo> List();
}

/// <summary>
/// Answers "which local addresses does this process currently have TCP connections on".
///
/// The only implementation reads the system TCP table, which is a read of operating-system
/// state, not of the game process (docs/privacy-boundary.md section 2).
/// </summary>
public interface IProcessTcpTable
{
    /// <summary>
    /// Local addresses of the process's current TCP connections. Throws when the IPv4 table
    /// cannot be read: an empty list means "no connection", which is a different answer. An
    /// IPv6 table that cannot be read is tolerated, since capture reads IPv4 only
    /// (<see cref="SystemProcessConnectionTable.LocalAddresses"/>).
    /// </summary>
    /// <param name="processId">Process identifier.</param>
    IReadOnlyList<IPAddress> LocalAddresses(int processId);

    /// <summary>
    /// Local addresses of the process's connections that can carry the game's own traffic: the
    /// evidence that the client has connected. Web connections to other hosts are left out
    /// (<see cref="GameTrafficConnections"/>). Throws like <see cref="LocalAddresses"/>. A table
    /// that knows no ports (a test double) has nothing to leave out.
    /// </summary>
    /// <param name="processId">Process identifier.</param>
    IReadOnlyList<IPAddress> GameTrafficLocalAddresses(int processId) => LocalAddresses(processId);
}

/// <summary>
/// Enumerates capture adapters, marks the one that currently carries the game's connections,
/// and masks every address before it can reach a client.
///
/// Addresses are masked to a /24 for display (<c>192.168.1.34</c> becomes
/// <c>192.168.1.x</c>): enough for a user to recognise their own network card, not enough to
/// be a network identifier in a log or a bug report. The unmasked address stays inside this
/// process, where Machina needs it to pick a capture device
/// (docs/capture-diagnostics.md section 3).
/// </summary>
public sealed class AdapterEnumerator
{
    /// <summary>Placeholder that replaces the host part of a displayed address.</summary>
    public const string HostPlaceholder = "x";

    private readonly IAdapterProvider _adapters;
    private readonly IProcessTcpTable _tcpTable;

    /// <summary>Creates an enumerator.</summary>
    /// <param name="adapters">Interface source; the real machine when null.</param>
    /// <param name="tcpTable">TCP table source; the system table when null.</param>
    public AdapterEnumerator(IAdapterProvider? adapters = null, IProcessTcpTable? tcpTable = null)
    {
        _adapters = adapters ?? SystemAdapterProvider.Instance;
        _tcpTable = tcpTable ?? SystemProcessConnectionTable.Instance;
    }

    /// <summary>
    /// Masks an IPv4 address to its /24 for display. Anything that is not a dotted quad comes
    /// back fully masked rather than partially leaked.
    /// </summary>
    /// <param name="address">Address to mask.</param>
    public static string Mask(IPAddress? address)
    {
        if (address is null || address.AddressFamily != AddressFamily.InterNetwork)
        {
            return string.Join('.', HostPlaceholder, HostPlaceholder, HostPlaceholder, HostPlaceholder);
        }

        var octets = address.GetAddressBytes();
        return $"{octets[0]}.{octets[1]}.{octets[2]}.{HostPlaceholder}";
    }

    /// <summary>
    /// Lists adapters, flagging the one that carries the game's traffic and the one capture
    /// should use.
    ///
    /// Recommendation is deliberately conservative: an adapter is recommended only when the
    /// user has chosen it before, when it demonstrably carries the game's connections, or --
    /// while the running game has no connection at all yet -- when it is the route Windows will
    /// take for the one about to open. Otherwise nothing is recommended and the user picks --
    /// guessing an adapter would produce a capture that silently observes nothing.
    /// </summary>
    /// <param name="gameProcessId">Game process id, when one is running.</param>
    /// <param name="preferredAdapterId">Adapter the user chose previously, if any.</param>
    public IReadOnlyList<CaptureAdapterView> List(int? gameProcessId, string? preferredAdapterId = null)
        => List(gameProcessId, preferredAdapterId, out _);

    /// <summary>
    /// Reports whether the interface inventory was actually read. An unreadable inventory
    /// must not be treated as confirmation that previously bound interfaces disappeared.
    /// </summary>
    internal IReadOnlyList<CaptureAdapterView> List(int? gameProcessId, string? preferredAdapterId,
        out bool inventoryKnown)
    {
        var gameAddresses = gameProcessId is { } pid ? SafeLocalAddresses(pid) : Array.Empty<IPAddress>();
        var gameAddressSet = new HashSet<IPAddress>(gameAddresses ?? Array.Empty<IPAddress>());
        // Read again only when the game holds a connection at all; null when that reading failed.
        var trafficAddresses = gameProcessId is { } trafficProcessId && gameAddresses is { Count: > 0 }
            ? SafeLocalAddresses(trafficProcessId, gameTrafficOnly: true)
            : gameAddresses;
        var trafficAddressSet = trafficAddresses is null ? null : new HashSet<IPAddress>(trafficAddresses);

        // The game is running and holds no TCP connection yet: the title screen. That is the
        // only moment at which capture can start early enough to observe the connection's
        // SYN, and it is exactly the moment the traffic-based rule has nothing to say. A table
        // that could not be read is not that moment: the game may be talking on another card
        // (audit 2026-10-03, OB-4). The web connections components inside the client open at
        // the title screen leave it idle (GameTrafficConnections, 2026-12-06): over IPv6 alone
        // they would otherwise leave no card to recommend until login, a mid-game attach. Over
        // IPv4 they still mark their card as the carrier below, which wins over this rule, so
        // the plan made now is the plan after login.
        var gameIsIdle = gameProcessId is not null && gameAddresses is { } allAddresses &&
            (allAddresses.Count == 0 || trafficAddresses is { Count: 0 });

        var views = new List<CaptureAdapterView>();
        foreach (var adapter in SafeList(out inventoryKnown))
        {
            var carries = Carries(adapter, gameAddressSet);
            views.Add(new CaptureAdapterView(
                adapter.Id,
                adapter.FriendlyName,
                adapter.Description,
                adapter.IsUp,
                adapter.IsLoopback,
                adapter.IPv4Addresses.Select(Mask).ToArray(),
                carries,
                Recommended: false)
            {
                BindAddress = carries
                    ? adapter.IPv4Addresses.FirstOrDefault(gameAddressSet.Contains) ?? IPAddress.Loopback
                    : adapter.IPv4Addresses.FirstOrDefault(),
                LocalAddresses = adapter.IPv4Addresses.ToArray(),
                HasDefaultRoute = adapter.HasDefaultRoute,
                PreferredRoute = adapter.PreferredRoute,
                ConfirmedGameTraffic = trafficAddressSet is null ? null : Carries(adapter, trafficAddressSet),
            });
        }

        var (chosen, stale) = Choose(views, preferredAdapterId, gameIsIdle);
        for (var i = 0; i < views.Count; i++)
        {
            if (stale is not null && ReferenceEquals(views[i], stale))
            {
                views[i] = stale with { PreferenceStale = true };
            }
            else if (chosen is not null && ReferenceEquals(views[i], chosen))
            {
                views[i] = chosen with { Recommended = true };
            }
        }

        return views;
    }

    /// <summary>
    /// True when one of <paramref name="addresses"/> is the interface's own, or, for the canonical
    /// loopback path, any IPv4 loopback address.
    /// </summary>
    private static bool Carries(AdapterInfo adapter, IReadOnlySet<IPAddress> addresses) =>
        adapter.IPv4Addresses.Any(addresses.Contains) ||
        (CapturePathPlan.IsCanonicalLoopback(adapter.Id) && addresses.Any(address =>
            address.AddressFamily == AddressFamily.InterNetwork && IPAddress.IsLoopback(address)));

    /// <summary>Finds one adapter by its opaque identifier, or null.</summary>
    /// <param name="adapters">Adapters as returned by <see cref="List"/>.</param>
    /// <param name="adapterId">Identifier to look for.</param>
    public static CaptureAdapterView? Find(IReadOnlyList<CaptureAdapterView> adapters, string? adapterId)
    {
        if (string.IsNullOrWhiteSpace(adapterId))
        {
            return null;
        }

        return adapters.FirstOrDefault(
            adapter => string.Equals(adapter.Id, adapterId, StringComparison.OrdinalIgnoreCase));
    }

    /// <summary>
    /// Picks the adapter capture should use, and names the remembered one when it has gone
    /// stale.
    ///
    /// The remembered choice stays authoritative while it can still work. It is overridden in
    /// exactly one case: it demonstrably does not carry the game's traffic and another adapter
    /// demonstrably does. That is the 加速器/VPN case, where honouring the stale preference
    /// binds capture to a card the game no longer uses, so the pcap filter and the
    /// local-address check drop every packet and capture reports RUNNING while observing
    /// nothing.
    /// </summary>
    /// <param name="adapters">Adapters as built by <see cref="List"/>.</param>
    /// <param name="preferredAdapterId">Adapter the user chose previously, if any.</param>
    /// <param name="gameIsIdle">True when the game is running with no TCP connection yet.</param>
    private static (CaptureAdapterView? Chosen, CaptureAdapterView? Stale) Choose(
        IReadOnlyList<CaptureAdapterView> adapters, string? preferredAdapterId, bool gameIsIdle)
    {
        var carrier = adapters.FirstOrDefault(
            adapter => adapter.CarriesGameTraffic && CapturePathPlan.IsUsable(adapter));

        if (Find(adapters, preferredAdapterId) is { } remembered && CapturePathPlan.IsUsable(remembered))
        {
            return carrier is null || remembered.CarriesGameTraffic
                ? (remembered, null)
                : (carrier, remembered);
        }

        if (carrier is not null)
        {
            return (carrier, null);
        }

        // No traffic to follow yet. Guessing is normally refused, but at the title screen the
        // default route is not a guess about which card the user prefers: it is the card
        // Windows will itself use for the connection that is about to open. Starting there is
        // the difference between capturing the handshake and never decoding this session.
        // Windows' own route lookup decides -- metrics, and a tunnel that carries every route
        // without a gateway of its own -- and listing order only when it gave no usable answer
        // (audit 2026-10-03, OB-4).
        if (!gameIsIdle)
        {
            return (null, null);
        }

        var usable = adapters
            .Where(CapturePathPlan.IsUsable)
            .ToArray();
        return (usable.FirstOrDefault(adapter => adapter.PreferredRoute)
            ?? usable.FirstOrDefault(adapter => adapter.HasDefaultRoute)
            ?? usable.FirstOrDefault(adapter => CapturePathPlan.IsCanonicalLoopback(adapter.Id)), null);
    }

    private IReadOnlyList<AdapterInfo> SafeList(out bool inventoryKnown)
    {
        try
        {
            var adapters = _adapters.List();
            inventoryKnown = true;
            return adapters;
        }
        catch (NetworkInformationException)
        {
            inventoryKnown = false;
            return Array.Empty<AdapterInfo>();
        }
    }

    /// <summary>
    /// Whether the game holds a TCP connection that can carry its own traffic, on any interface the
    /// readable tables show; null when the IPv4 table could not be read. False is the title screen,
    /// before the client has connected anywhere: the web connections components inside the client
    /// open there do not count (<see cref="GameTrafficConnections"/>). An IPv6 table that could not
    /// be read is not consulted: capture reads IPv4 only
    /// (<see cref="SystemProcessConnectionTable.LocalAddresses"/>).
    /// </summary>
    /// <param name="processId">Game process id.</param>
    internal bool? GameHoldsConnections(int processId) =>
        SafeLocalAddresses(processId, gameTrafficOnly: true) is { } addresses ? addresses.Count > 0 : null;

    /// <summary>The game's local addresses, or null when the table could not be read.</summary>
    /// <param name="processId">Game process id.</param>
    /// <param name="gameTrafficOnly">Leave out the connections that cannot carry the game's own traffic.</param>
    private IReadOnlyList<IPAddress>? SafeLocalAddresses(int processId, bool gameTrafficOnly = false)
    {
        try
        {
            return gameTrafficOnly
                ? _tcpTable.GameTrafficLocalAddresses(processId)
                : _tcpTable.LocalAddresses(processId);
        }
        catch (Exception ex) when (ExceptionFilter.Recoverable(ex))
        {
            // Without the TCP table nothing is recommended -- the remembered adapter aside -- and
            // the user picks the adapter. Nothing here may take the process down or block a
            // capture the user asked for explicitly.
            return null;
        }
    }
}

/// <summary>Lists interfaces with <see cref="NetworkInterface.GetAllNetworkInterfaces"/>.</summary>
public sealed class SystemAdapterProvider : IAdapterProvider
{
    /// <summary>Shared instance.</summary>
    public static SystemAdapterProvider Instance { get; } = new();

    private readonly Func<int?> _routedInterfaceIndex;

    /// <summary>A provider that asks Windows' routing table.</summary>
    public SystemAdapterProvider()
        : this(RoutedInterfaceIndex)
    {
    }

    /// <param name="routedInterfaceIndex">
    /// The routing table's answer (<see cref="RoutedInterfaceIndex"/> in production): a test gives a fixed one, since the
    /// real answer depends on the machine (review R4, L-B3).
    /// </param>
    internal SystemAdapterProvider(Func<int?> routedInterfaceIndex) => _routedInterfaceIndex = routedInterfaceIndex;

    /// <summary>
    /// Stands for "a host on the internet" in the route lookup: a documentation address
    /// (RFC 5737) is never a real host, so no route a program adds for particular servers
    /// covers it, and the lookup answers with the path an ordinary internet connection takes.
    /// Nothing is ever sent to it -- the lookup reads the routing table and nothing else.
    /// </summary>
    private static readonly IPAddress RouteProbe = IPAddress.Parse("203.0.113.1");

    /// <summary>
    /// IP Helper's routing-table query: which interface Windows would send a packet for the
    /// destination through. Reads operating-system routing state only; it opens no process
    /// and sends nothing (docs/privacy-boundary.md section 2).
    /// </summary>
    [DllImport("iphlpapi.dll", ExactSpelling = true)]
    private static extern uint GetBestInterface(uint destinationAddress, out uint bestInterfaceIndex);

    /// <inheritdoc />
    public IReadOnlyList<AdapterInfo> List()
    {
        var routed = _routedInterfaceIndex();
        var results = new List<AdapterInfo>();
        foreach (var nic in NetworkInterface.GetAllNetworkInterfaces())
        {
            var addresses = new List<IPAddress>();
            try
            {
                foreach (var unicast in nic.GetIPProperties().UnicastAddresses)
                {
                    if (unicast.Address.AddressFamily == AddressFamily.InterNetwork)
                    {
                        addresses.Add(unicast.Address);
                    }
                }
            }
            catch (Exception ex) when (ex is NetworkInformationException or PlatformNotSupportedException)
            {
                // An interface that refuses to describe itself is listed without addresses
                // rather than dropped: the user may still recognise it by name.
            }

            var isLoopback = nic.NetworkInterfaceType == NetworkInterfaceType.Loopback;
            results.Add(new AdapterInfo(
                isLoopback ? CapturePathPlan.LoopbackDeviceId : nic.Id,
                nic.Name,
                nic.Description,
                nic.OperationalStatus == OperationalStatus.Up,
                isLoopback,
                addresses,
                HasDefaultRoute(nic),
                routed is { } index && Ipv4Index(nic) == index));
        }

        return results;
    }

    /// <summary>
    /// The interface Windows routes an ordinary internet connection through, or null when the
    /// routing table could not answer. Route and interface metrics decide it, so it is the card
    /// actually used rather than the first one listed with a gateway, and a tunnel that takes
    /// every route without a gateway of its own is named too (audit 2026-10-03, OB-4).
    /// </summary>
    private static int? RoutedInterfaceIndex()
    {
        try
        {
            var destination = BitConverter.ToUInt32(RouteProbe.GetAddressBytes(), 0);
            return GetBestInterface(destination, out var index) == 0 ? (int)index : null;
        }
        catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException)
        {
            return null;
        }
    }

    /// <summary>The interface's IPv4 index, or null when it has no IPv4 configuration to describe.</summary>
    private static int? Ipv4Index(NetworkInterface nic)
    {
        try
        {
            return nic.GetIPProperties().GetIPv4Properties()?.Index;
        }
        catch (Exception ex) when (ex is NetworkInformationException or PlatformNotSupportedException)
        {
            return null;
        }
    }

    /// <summary>
    /// True when the interface has a usable IPv4 default gateway. An interface that refuses
    /// to describe itself is reported as having none rather than being guessed at.
    /// </summary>
    private static bool HasDefaultRoute(NetworkInterface nic)
    {
        try
        {
            foreach (var gateway in nic.GetIPProperties().GatewayAddresses)
            {
                if (gateway.Address is { AddressFamily: AddressFamily.InterNetwork } address &&
                    !address.Equals(IPAddress.Any) && !address.Equals(IPAddress.None))
                {
                    return true;
                }
            }
        }
        catch (Exception ex) when (ex is NetworkInformationException or PlatformNotSupportedException)
        {
            // Same rule as the address list above: unreadable means unknown, never assumed.
        }

        return false;
    }
}
