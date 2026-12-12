using MentorRecorder.Collector.Domain.Time;

namespace MentorRecorder.Collector.Protocol.Decoded;

/// <summary>Direction of a decoded FF14 IPC message relative to the local client.</summary>
public enum MessageDirection
{
    /// <summary>Server to client.</summary>
    Inbound,

    /// <summary>Client to server.</summary>
    Outbound,
}

/// <summary>
/// One FF14 IPC segment as produced by the capture layer (Phase 2) after Machina has
/// reassembled TCP and decoded the bundle. This is the ONLY hand-off type between capture
/// and protocol parsing (Phase 3). It carries raw bytes in memory for the parser and is
/// never persisted as-is (docs/privacy-boundary.md section 5).
/// </summary>
/// <param name="CaptureSessionId">Capture session that observed the message.</param>
/// <param name="Direction">Server to client or client to server.</param>
/// <param name="ObservedAtUtc">Wall-clock time of observation.</param>
/// <param name="Mono">Monotonic reading taken at observation; durations use this only.</param>
/// <param name="Epoch">Epoch carried in the bundle header (milliseconds), 0 when absent.</param>
/// <param name="SegmentType">Segment type from the segment header.</param>
/// <param name="Opcode">IPC opcode from the IPC header; 0 when the segment carries no IPC header.</param>
/// <param name="Payload">IPC payload bytes AFTER the IPC header (data only).</param>
/// <param name="ConnectionKey">Opaque, sanitized identifier of the TCP connection (never a full IP).</param>
public sealed record DecodedMessage(
    string CaptureSessionId,
    MessageDirection Direction,
    DateTimeOffset ObservedAtUtc,
    TimeSpan Mono,
    long Epoch,
    ushort SegmentType,
    ushort Opcode,
    ReadOnlyMemory<byte> Payload,
    string ConnectionKey)
{
    /// <summary>
    /// Source actor of the segment header; 0 when the source did not supply one. Like the payload
    /// it is held in memory only and never persisted, logged or exported as-is.
    /// </summary>
    public uint SourceActor { get; init; }

    /// <summary>Target actor of the segment header, under the same rule.</summary>
    public uint TargetActor { get; init; }

    /// <summary>Shared lifetime of the live TCP stream, held through queueing and replay.</summary>
    internal DecodedTcpStream? TcpStream { get; init; }

    /// <summary>Decode-error count in the live capture when this observation was queued.</summary>
    internal long PreviousDecodeErrors { get; set; }

    /// <summary>
    /// In-memory timestamp before the bounded queue. Keep its clock with it so the pipeline never
    /// subtracts elapsed times with different origins. Direct deliveries have no queue timestamp.
    /// </summary>
    internal (IClock? Clock, TimeSpan At) QueuedAt { get; set; }

    /// <summary>
    /// Deliberately not the generated record text, which would print both actors: a message that
    /// ends up in a log line or a failed assertion says only what a trace may say.
    /// </summary>
    public override string ToString() => string.Create(
        System.Globalization.CultureInfo.InvariantCulture,
        $"DecodedMessage {{ Direction = {Direction}, SegmentType = {SegmentType}, Opcode = 0x{Opcode:x4}, PayloadLength = {Payload.Length} }}");
}

/// <summary>Opaque identity of one TCP stream, shared by its decoder and every observation it produced.</summary>
/// <param name="key">Unique key of this stream's generation.</param>
/// <param name="tupleKey">Session-salted key for enforcing the cumulative TCP tuple quota.</param>
internal sealed class DecodedTcpStream(string key, string tupleKey)
{
    internal string Key { get; } = key;
    internal string TupleKey { get; } = tupleKey;
}
