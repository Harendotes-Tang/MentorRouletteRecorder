using System.Net;
using Machina.Infrastructure;

namespace MentorRecorder.Collector.Capture;

/// <summary>
/// Which of the game process's TCP connections can carry the game's own traffic.
///
/// Components running inside the client open HTTP and HTTPS connections from the game process,
/// at the title screen as much as in the world: on the owner's gaming PC (2026-12-06) the
/// process held 23 connections to port 443 and 3 to port 80 before login and nothing else, and
/// added two to 55025 and one to 3999 in the world. Those web connections never carry the
/// game's IPC, so none of them shows that the client has connected, was already connected when
/// a capture started, or talks over a given path. Counted as the game's, they made every launch
/// look like a capture that joined mid-game, which started a path recovery and the
/// 「自动记录暂不可用」 warning before login. A connection to a local proxy is the exception:
/// an accelerator may listen on any port, 443 included. The connections this rule leaves out are
/// not decoded either (<see cref="FirstPacketMonitor"/>): a game that reached its servers through
/// a relay on another host's port 80 or 443 would be recorded by nothing (audit 2026-12-06, A3-2;
/// no such setup is known, and the CN and Global servers use other ports).
///
/// Servers inside the game process (an overlay plugin's websocket, a remote-control API) are the
/// same case from the other side: a connection they accept, from a browser overlay on this
/// machine or a phone on the LAN, has one of the game's listening ports as its local port and is
/// never the game's own connection to a server (review 2026-12-06), and neither is a loopback
/// connection the game opens to one of its own servers. A socket that is not connected at all
/// carries nothing either.
///
/// Adapter selection still finds the card carrying the game from every connection; only its
/// title-screen rule (no connection of the game's own yet) uses this one. Path recovery decides
/// with this rule which cards carry the game (audit 2026-12-06, A1-1), and <c>network_path</c>
/// reports both counts: <c>ipv4_connections</c> / <c>ipv6_connections</c> every connection,
/// <c>game_traffic_connections</c> only these.
///
/// The port rule cannot see web traffic that goes through a proxy on this computer or the LAN
/// (Clash or v2rayN in system-proxy mode, 127.0.0.1:7890): such a connection looks like an
/// accelerator's. What it can be told by instead is the time: see <see cref="LaunchedJustNow"/>.
/// </summary>
internal static class GameTrafficConnections
{
    /// <summary>
    /// How young the game process may be for <see cref="LaunchedJustNow"/>. A bound on how fast a
    /// player can leave the title screen, not a measurement: between the launch and the client's
    /// first connection to the game's servers lie the opening, the title screen and a click, and the
    /// zone connection that carries the game's data opens only after character select.
    /// </summary>
    internal static readonly TimeSpan FreshLaunchWindow = TimeSpan.FromSeconds(20);

    /// <summary>
    /// True when the game process started less than <see cref="FreshLaunchWindow"/> before
    /// <paramref name="now"/>: it cannot have reached the world yet, so no connection it holds then
    /// is one whose handshake a capture starting now could miss. That holds whichever port or proxy
    /// a connection uses, so it also covers web traffic through a proxy, which the port rule keeps
    /// (audit 2026-12-06, A1-2). It says nothing about a client that has run longer: a capture
    /// started later, or after the game, still counts every connection the port rule keeps. False
    /// when the start time is unknown or lies ahead of the clock.
    /// </summary>
    /// <param name="gameStartedAtUtc">Creation time of the game process, from the process table.</param>
    /// <param name="now">The current time on the same (UTC wall) clock.</param>
    internal static bool LaunchedJustNow(DateTimeOffset? gameStartedAtUtc, DateTimeOffset now) =>
        gameStartedAtUtc is { } started && now >= started && now - started < FreshLaunchWindow;

    /// <summary>True for a connection to HTTP or HTTPS on another host.</summary>
    /// <param name="remoteAddress">Remote address of the connection.</param>
    /// <param name="remotePort">Remote port, host order.</param>
    internal static bool IsWeb(IPAddress remoteAddress, ushort remotePort) =>
        remotePort is 80 or 443 && !IPAddress.IsLoopback(remoteAddress);

    /// <summary>True for a connection to HTTP or HTTPS on another host.</summary>
    /// <param name="connection">Row of the system connection table.</param>
    internal static bool IsWeb(ProcessNetworkConnection connection) =>
        IsWeb(connection.RemoteAddress, connection.RemotePort);

    /// <summary>
    /// True for a connection to HTTP or HTTPS on another host. Machina keeps addresses as
    /// network-order bytes read little-endian, so the first octet is the low byte.
    /// </summary>
    /// <param name="connection">Machina's row.</param>
    internal static bool IsWeb(TCPConnection connection) =>
        connection.RemotePort is 80 or 443 && (connection.RemoteIP & 0xff) != 127;

    /// <summary>True when a connection of the system table can carry the game's own traffic.</summary>
    /// <param name="connection">Row of the system connection table.</param>
    /// <param name="listeningPorts">Ports the game process listens on (<see cref="ListeningPorts"/>).</param>
    internal static bool IsGameTraffic(ProcessNetworkConnection connection, IReadOnlyCollection<ushort> listeningPorts) =>
        !IsWeb(connection) && !listeningPorts.Contains(connection.LocalPort) &&
        !(IPAddress.IsLoopback(connection.RemoteAddress) && listeningPorts.Contains(connection.RemotePort));

    /// <summary>Ports the process listens on, from every family that was read completely.</summary>
    /// <param name="tables">The process's connection tables.</param>
    internal static IReadOnlyCollection<ushort> ListeningPorts(ProcessNetworkConnectionTables tables)
    {
        ArgumentNullException.ThrowIfNull(tables);
        var ports = new HashSet<ushort>();
        foreach (var query in new[] { tables.IPv4, tables.IPv6 })
        {
            if (query.Status == NetworkQueryStatus.Success) ports.UnionWith(query.ListeningPorts);
        }

        return ports;
    }

    /// <summary>
    /// Machina's rows that can carry the game's own traffic; the same list when every row can.
    /// Machina leaves out sockets bound to no address, so a listener on 0.0.0.0 is not among the
    /// rows and its port has to come from <paramref name="listeningPorts"/>; a listener or bound
    /// socket that names an address is a row, unconnected, and its port counts as listening too.
    /// </summary>
    /// <param name="connections">Machina's rows for the game process.</param>
    /// <param name="listeningPorts">Ports the game process listens on, from the system table.</param>
    internal static IReadOnlyCollection<TCPConnection> Only(IReadOnlyCollection<TCPConnection> connections,
        IReadOnlyCollection<ushort> listeningPorts)
    {
        ArgumentNullException.ThrowIfNull(connections);
        ArgumentNullException.ThrowIfNull(listeningPorts);
        HashSet<ushort>? unconnectedPorts = null;
        foreach (var connection in connections)
        {
            if (!IsConnected(connection)) (unconnectedPorts ??= new()).Add(connection.LocalPort);
        }

        bool Listening(ushort port) => listeningPorts.Contains(port) || unconnectedPorts?.Contains(port) == true;
        bool Keep(TCPConnection connection) => IsConnected(connection) && !IsWeb(connection) &&
            !Listening(connection.LocalPort) && !((connection.RemoteIP & 0xff) == 127 && Listening(connection.RemotePort));

        return connections.All(Keep) ? connections : connections.Where(Keep).ToArray();
    }

    private static bool IsConnected(TCPConnection connection) => connection.RemoteIP != 0 && connection.RemotePort != 0;
}
