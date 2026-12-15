using System.Net;
using System.Security.Cryptography;
using System.Text;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Decoded;

namespace MentorRecorder.Collector.Capture;

/// <summary>
/// How the Oodle decompressor is obtained. Decided in docs/privacy-boundary.md section 4.1
/// as <c>DEC-OODLE-01</c>; both values are disclosed to the user through <c>GetStatus</c>.
/// </summary>
public enum OodleMode
{
    /// <summary>
    /// Default. Machina copies the game executable to a temporary file and loads that copy
    /// into <em>our</em> process to signature-scan it. This reads the game executable
    /// <em>from disk</em>; it never reads the game process's memory.
    /// </summary>
    FfxivTcp,

    /// <summary>
    /// Uses a user-supplied <c>oo2net_9_win64.dll</c>. Preferred when the user provides one,
    /// because it does not touch the game binary at all. Never shipped by this software.
    /// </summary>
    LibraryTcp,
}

/// <summary>Everything a capture source needs to start observing one game session.</summary>
/// <param name="CaptureSessionId">Session identifier stamped on every decoded message.</param>
/// <param name="ProcessId">Game process id whose connections are observed.</param>
/// <param name="BindAddress">IPv4 address of the already-selected adapter; live capture refuses null.</param>
/// <param name="AdapterId">Selected adapter identity, matched with its address before opening Npcap.</param>
/// <param name="Oodle">How the decompressor is obtained.</param>
/// <param name="OodleLibraryPath">Path of the user-supplied Oodle library, when <see cref="OodleMode.LibraryTcp"/>.</param>
/// <param name="GameExecutablePath">Game executable path, needed by <see cref="OodleMode.FfxivTcp"/>.</param>
/// <param name="Region">Region detected for the same process.</param>
/// <param name="GameBuild">Build read for the same process.</param>
/// <param name="AllowCandidateOodleSignature">
/// True only for an explicit research/trace run that is validating a CANDIDATE signature
/// profile. Normal Collector capture keeps this false and accepts VERIFIED profiles only.
/// </param>
public sealed record CaptureStartOptions(
    string CaptureSessionId,
    int ProcessId,
    IPAddress? BindAddress,
    string? AdapterId,
    OodleMode Oodle,
    string? OodleLibraryPath,
    string? GameExecutablePath,
    Region Region = Region.Unknown,
    string? GameBuild = null,
    bool AllowCandidateOodleSignature = false)
{
    /// <summary>Private device/address configuration; null preserves the legacy single-device entry.</summary>
    public CapturePathPlan? PathPlan { get; init; }

    /// <summary>
    /// Creation time of the game process, from the process table; null when unknown. A capture that
    /// starts within <see cref="GameTrafficConnections.FreshLaunchWindow"/> of it counts none of the
    /// game's connections as already open (<see cref="ICaptureSource.PreexistingTcpConnections"/>).
    /// </summary>
    public DateTimeOffset? GameStartedAtUtc { get; init; }
}

/// <summary>
/// What a capture source reports back. Every method is called from the capture callback
/// thread and must return immediately: blocking here drops packets at the driver, which is
/// far harder to diagnose than dropping them in our own bounded queue
/// (docs/architecture.md section 4, rule 1).
/// </summary>
public interface ICaptureSourceObserver
{
    /// <summary>One message arrived and its framing was read.</summary>
    /// <param name="message">Decoded message, ready for the parser queue.</param>
    void OnMessage(DecodedMessage message);

    /// <summary>A message arrived whose framing could not be read. Counted, never thrown.</summary>
    void OnDecodeError();

    /// <summary>The monitor failed and this capture is over.</summary>
    /// <param name="reason">Short, user-facing reason with no path or address in it.</param>
    /// <param name="error">Underlying exception, for the local log only.</param>
    void OnFault(string reason, Exception? error);

    /// <summary>
    /// The monitor failed with a reason worded by the catalogue (contracts/collector-texts.md). An
    /// observer that keeps references overrides this; every other one receives the Chinese.
    /// </summary>
    /// <param name="reason">The reason as a catalogue text.</param>
    /// <param name="error">Underlying exception, for the local log only.</param>
    void OnFault(UserText reason, Exception? error) => OnFault(reason.Chinese, error);

    /// <summary>A source recognized a bounded diagnostic category for its fault.</summary>
    internal void OnMonitorFault(CaptureFailureCategory category, UserText message) => OnFault(message, null);

    /// <summary>
    /// A game connection that had delivered decoded messages ended: closed with FIN or RST, or
    /// no longer listed for the game process by the operating system. Capture itself continues
    /// -- the client may open a new connection -- but a run that was inside a duty when this
    /// happened is DISCONNECTED rather than merely interrupted
    /// (docs/state-machine.md section 3.6).
    ///
    /// Only connections that produced decoded messages are reported: pre-login lobby churn says
    /// nothing about a run (review finding H-6). Defaulted to nothing so a diagnostics-only
    /// observer does not have to care.
    /// </summary>
    void OnConnectionClosed()
    {
    }

    /// <summary>
    /// One direction of a game connection was given up after a gap it could not fill: nothing more
    /// arrives from it this session, while the connection and the capture carry on. Reported with
    /// the connection's opaque key -- the one its decoded messages carry -- so the parser can tell
    /// whether that direction of that connection was carrying the run: damage to the chat server's
    /// connection says nothing about a duty (audit 2026-10-03, CS3a-X1, V2-1). Defaulted to nothing so a
    /// diagnostics-only observer does not have to care.
    /// </summary>
    /// <param name="connectionKey">Opaque key of the connection, as on its decoded messages.</param>
    /// <param name="direction">The direction given up.</param>
    void OnDirectionDamaged(string connectionKey, MessageDirection direction)
    {
    }
}

/// <summary>
/// Which Oodle signature set a running capture is using.
///
/// Reported to the diagnostics page: which signatures are in force decides whether anything
/// can be decompressed at all, and a CANDIDATE profile must never be mistaken for a verified
/// one on the strength of a green capture indicator.
/// </summary>
/// <param name="Source">"builtin", "profile", "pattern-fallback", or null when nothing is running.</param>
/// <param name="ProfileId">Profile identifier, or null for the built-in table.</param>
/// <param name="Status">CANDIDATE or VERIFIED, or null for the built-in table.</param>
public sealed record OodleSignatureUse(string? Source, string? ProfileId, string? Status)
{
    /// <summary>Nothing is running, or this source does not decompress.</summary>
    public static OodleSignatureUse None { get; } = new(null, null, null);

    /// <summary>Machina's own built-in signature table.</summary>
    public static OodleSignatureUse Builtin { get; } = new("builtin", null, null);

    /// <summary>
    /// A sentence for the diagnostics' warnings when the set in force is not the one this round would normally use -
    /// a temporary set held back after a round that did not end cleanly; null otherwise. Not on the wire.
    /// </summary>
    public UserText? Notice { get; init; }
}

/// <summary>
/// What the ingress path actually saw, below the message level.
///
/// <see cref="ICaptureSourceObserver.OnMessage"/> and
/// <see cref="ICaptureSourceObserver.OnDecodeError"/> only fire for packets that survived
/// stream reassembly. These counters cover everything that never got that far -- a
/// continuation with no observed SYN, a tuple the OS never confirmed, a stream that aged out --
/// and are what tells "nothing arrived" apart from "everything arrived and was thrown away"
/// (docs/capture-diagnostics.md section 5).
/// </summary>
/// <param name="RawPackets">
/// IPv4/TCP frames to or from this machine's addresses on the monitored paths, before reassembly. A
/// frame whose IP or TCP header cannot be trusted (a fragment, a truncated body) is counted here and in
/// <paramref name="DroppedNoStream"/>. Frames between two local endpoints -- other programs talking
/// over the loopback path -- count here and in the other stream counters only once the game itself
/// holds such a connection (audit 2026-11-03, A3-2).
/// </param>
/// <param name="DroppedNoStream">
/// Frames dropped before reassembly for want of a stream that could take them: their tuple had no
/// tracked stream, their header could not be trusted, their handshake was refused, or their direction
/// had already been given up.
/// </param>
/// <param name="DroppedNoSyn">Frames dropped because their direction never showed its own SYN.</param>
/// <param name="ExpiredStreams">Streams released after waiting too long for ownership.</param>
/// <param name="UnconfirmedTuples">Distinct tuples the OS TCP table never confirmed as the game's.</param>
/// <param name="StreamResets">
/// Streams and directions given up: every direction counted in <paramref name="DamagedGameDirections"/>,
/// a stream nobody owned yet released over a frame it could not decode safely, and a tracked stream a
/// new handshake replaced.
/// </param>
/// <param name="AdapterDropped">
/// Packets Npcap reported as lost, at the driver or the interface, on the paths that carried one of
/// the game's connections this session (audit 2026-11-03, A1-2).
/// </param>
/// <param name="Handshakes">Streams opened because their TCP handshake was observed, any program.</param>
/// <param name="GameConnections">Distinct connections the OS attributed to the game since the start.</param>
/// <param name="GameConnectionsNow">Connections the OS attributes to the game in the latest reading.</param>
/// <param name="DamagedGameDirections">
/// Directions of owned, decoding streams given up for good: a sequence gap not filled in time, a frame
/// that could not be decoded safely, or a direction that never showed its own SYN. Session-wide; each one
/// is also reported on its own, with its connection, through
/// <see cref="ICaptureSourceObserver.OnDirectionDamaged"/>.
/// </param>
/// <param name="GameConnectionsReadable">
/// Of <paramref name="GameConnectionsNow"/>, the connections this capture saw open and is decoding.
/// Fewer means a connection the game already held when capture started is still in use, which no
/// later decoded message makes readable (re-review 2026-11-03, RV1-2). Diagnostics only, not on the wire.
/// </param>
public sealed record CaptureIngressCounters(
    long RawPackets = 0,
    long DroppedNoStream = 0,
    long DroppedNoSyn = 0,
    long ExpiredStreams = 0,
    long UnconfirmedTuples = 0,
    long StreamResets = 0,
    long AdapterDropped = 0,
    long Handshakes = 0,
    long GameConnections = 0,
    long GameConnectionsNow = 0,
    long DamagedGameDirections = 0,
    long GameConnectionsReadable = 0)
{
    /// <summary>Nothing measured: the reading of a source that does not observe an adapter.</summary>
    public static CaptureIngressCounters Empty { get; } = new();

    /// <summary>Frames that reached the reassembler and were discarded there.</summary>
    public long DroppedBeforeDecode => DroppedNoStream + DroppedNoSyn;

    /// <summary>True when frames arrived and every one of them was discarded before decoding.</summary>
    public bool AllDroppedBeforeDecode => RawPackets > 0 && DroppedBeforeDecode >= RawPackets;
}

/// <summary>Only the counters needed before delivering a message to calibration.</summary>
internal readonly record struct CaptureLoss(long AdapterDropped, long DamagedGameDirections)
{
    internal static CaptureLoss From(CaptureIngressCounters ingress) =>
        new(ingress.AdapterDropped, ingress.DamagedGameDirections);
}

/// <summary>
/// A source of decoded FF14 messages.
///
/// Two implementations exist: <see cref="MachinaCaptureSource"/> over Npcap, and
/// <see cref="FakeCaptureSource"/> for tests. Everything above this interface -- the bounded
/// queue, the controller, the diagnostics, the IPC surface -- is therefore testable on a
/// machine with neither Npcap nor the game.
/// </summary>
public interface ICaptureSource : IDisposable
{
    /// <summary>Short identifier of the implementation, shown in diagnostics.</summary>
    string Kind { get; }

    /// <summary>True while the source is observing.</summary>
    bool IsRunning { get; }

    /// <summary>True when starting this source reads the game executable from disk.</summary>
    bool ReadsGameExecutable { get; }

    /// <summary>
    /// How many TCP connections the game process already had when this source started, or
    /// null when the table could not be read.
    ///
    /// Zero is the good answer: Oodle's TCP decompressor is stateful and per connection, so a
    /// capture that attaches to a connection the client opened earlier can never decode
    /// anything on it. The CN client keeps its zone connection across teleports, making this
    /// the difference between "start the capture, then log in" and a session where every frame
    /// is rejected (docs/live-validation-guide.md section 6).
    ///
    /// Only connections that can carry the game's own traffic count (<see cref="GameTrafficConnections"/>),
    /// and none at all when the game process started moments before the capture
    /// (<see cref="CaptureStartOptions.GameStartedAtUtc"/>): such a client is not in the world yet, so
    /// what it holds is web traffic, through a proxy on this computer where the port rule cannot tell
    /// (audit 2026-12-06, A1-2).
    /// </summary>
    int? PreexistingTcpConnections => null;

    /// <summary>
    /// What the ingress path saw below the message level, for the three-way distinction
    /// between "no packets", "packets that are not the game's" and "the game's packets that
    /// cannot be decoded". <see cref="CaptureIngressCounters.Empty"/> for a source that does
    /// not read an adapter at all.
    /// </summary>
    CaptureIngressCounters IngressCounters => CaptureIngressCounters.Empty;

    /// <summary>Loss so far, sampled before every delivery. Sources may skip unrelated diagnostics.</summary>
    internal CaptureLoss Loss => CaptureLoss.From(IngressCounters);

    /// <summary>Native candidate/open facts without device identities or addresses.</summary>
    CapturePathStatus PathStatus => CapturePathStatus.Unmeasured;

    /// <summary>
    /// Which Oodle signature set this source is using, once it has started.
    /// <see cref="OodleSignatureUse.None"/> before a start and for sources that do not
    /// decompress at all.
    /// </summary>
    OodleSignatureUse SignatureUse => OodleSignatureUse.None;

    /// <summary>
    /// Starts reading further network paths in the running session, beside those it already reads.
    /// Nothing already read is reopened, so the connections being decoded keep decoding: Oodle's
    /// state is per connection and is lost with the session, which a replacement throws away
    /// (owner 2026-12-03: an accelerator turned on mid-session must not cost the game data already
    /// being read).
    /// </summary>
    /// <param name="added">Non-loopback paths the running session does not plan yet.</param>
    /// <returns>
    /// The paths the session plans now: opened, or planned as closed after an open failure. Empty
    /// when none could be taken yet; null from a source that cannot extend, or is not running.
    /// </returns>
    IReadOnlyList<CaptureInterfaceBinding>? ExtendPaths(IReadOnlyList<CaptureInterfaceBinding> added) => null;

    /// <summary>Starts observing. Throws <c>CollectorException</c> when it cannot.</summary>
    /// <param name="options">Session and adapter selection.</param>
    /// <param name="observer">Receives messages, decode errors and faults.</param>
    void Start(CaptureStartOptions options, ICaptureSourceObserver observer);

    /// <summary>Stops observing and releases everything the source acquired. Idempotent.</summary>
    void Stop();
}

/// <summary>
/// Creates opaque keys for connections within a capture session. Live capture keys identify
/// individual TCP streams, including successive streams that use the same address and port tuple.
/// The pipeline receives only the key (docs/privacy-boundary.md section 5).
/// </summary>
public static class ConnectionKey
{
    /// <summary>Hex characters kept from the digest.</summary>
    public const int KeyLength = 16;

    /// <summary>Builds a key from the four parts of a TCP tuple plus a session salt.</summary>
    /// <param name="captureSessionId">Session identifier, so keys do not correlate across runs.</param>
    /// <param name="localIp">Local address as the capture layer saw it.</param>
    /// <param name="localPort">Local port.</param>
    /// <param name="remoteIp">Remote address as the capture layer saw it.</param>
    /// <param name="remotePort">Remote port.</param>
    public static string From(
        string captureSessionId, uint localIp, ushort localPort, uint remoteIp, ushort remotePort)
    {
        var text = string.Create(
            System.Globalization.CultureInfo.InvariantCulture,
            $"{captureSessionId}|{localIp}|{localPort}|{remoteIp}|{remotePort}");
        return Hash(text);
    }

    /// <summary>Builds a key from the capture session and the identifier of one owned TCP stream.</summary>
    internal static string FromStream(string captureSessionId, long streamId) =>
        Hash(string.Create(System.Globalization.CultureInfo.InvariantCulture, $"{captureSessionId}|{streamId}"));

    private static string Hash(string text)
    {
        var digest = SHA256.HashData(Encoding.UTF8.GetBytes(text));
        return Convert.ToHexString(digest).ToLowerInvariant()[..KeyLength];
    }
}
