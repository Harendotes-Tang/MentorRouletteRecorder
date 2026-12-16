using System.Buffers.Binary;
using MentorRecorder.Collector.Capture;
using static MentorRecorder.Collector.UnitTests.FirstPacketTests;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Sequence numbers in the first-packet buffer: each direction counted from its own SYN across the 32-bit wrap,
/// an ambiguous distance giving up only that direction, and a SYN that carries data. The packets, owners and
/// decoders are those of <see cref="FirstPacketTests"/>, which holds the rest of the buffer's tests.
/// </summary>
public sealed class FirstPacketSequenceTests
{
    [Fact]
    public void SynPayloadIsRejectedInsteadOfLosingTcpFastOpenPrefix()
    {
        // The game's own connection: Machina would consume the SYN/ACK's sequence space and
        // ignore its data, so the inbound decoder would start after a lost prefix. That
        // direction is given up; the decoder never sees the frame and the capture goes on.
        var sink = new Sink();
        var buffer = new FirstPacketBuffer(Local, 42, _ => sink);
        buffer.Offer(Packet(false, 100, 2), 101);
        buffer.Pump(new[] { Owned() });
        Assert.Single(sink.Packets);

        buffer.Offer(Packet(true, 500, 18, Bundle(1)), 101);
        buffer.Pump(new[] { Owned() });

        Assert.Null(buffer.Failure);
        Assert.Single(sink.Packets);
        Assert.Equal(1, buffer.Counters.DamagedGameDirections);
        buffer.Offer(Packet(true, 577, 24, Bundle(2)), 101);
        buffer.Pump(new[] { Owned() });
        Assert.Single(sink.Packets);
    }

    /// <summary>
    /// Audit 2026-10-03, OA-1. The pcap filter is "this local address", so every program's TCP
    /// reaches the buffer. A sequence wrap happens about once per 4 GiB on any connection, and
    /// one of them -- or a TCP Fast Open SYN, or an ambiguous segment -- on a connection the
    /// game does not own must cost that connection at most, never the capture and the duty in
    /// flight with it.
    /// </summary>
    [Fact]
    public void AnotherProgramsWrappingOrFastOpenTrafficNeverEndsTheCapture()
    {
        var messages = new List<ushort>();
        var buffer = new FirstPacketBuffer(Local, 42, Decoding(messages));
        buffer.Offer(Packet(false, 100, 2), 101);
        buffer.Offer(Packet(true, 500, 18), 101);
        buffer.Pump(new[] { Owned() });

        // Untracked: a long download crossing zero, and a Fast Open handshake.
        buffer.Offer(Packet(true, uint.MaxValue - 10, 24, new byte[100], port: 41005), 101);
        buffer.Offer(Packet(false, 7000, 2, Bundle(1), port: 41006), 101);
        // Tracked but nobody's: one runs back across its own SYN, one jumps half the sequence
        // space. (Crossing zero on the wire is no longer a refusal at all: A1-1.)
        buffer.Offer(Packet(false, 1000, 2, port: 41007), 101);
        buffer.Offer(Packet(false, 990, 24, new byte[100], port: 41007), 101);
        buffer.Offer(Packet(false, 100, 2, port: 41008), 101);
        buffer.Offer(Packet(false, 0x80000065u, 24, new byte[10], port: 41008), 101);

        Assert.Null(buffer.Failure);
        Assert.Equal(2, buffer.Counters.DroppedNoStream);
        Assert.Equal(2, buffer.Counters.StreamResets);
        Assert.Equal(1, buffer.Usage.Tuples);

        // The game's stream is untouched and still decodes.
        buffer.Offer(Packet(true, 501, 24, Bundle(5)), 101);
        buffer.Pump(new[] { Owned(), Owned(41006), Owned(41007), Owned(41008) });
        Assert.Equal(new ushort[] { 5 }, messages);
        Assert.Equal(0, buffer.Counters.DamagedGameDirections);
    }

    /// <summary>
    /// Audit 2026-10-20, A1-1. The game's own connection crossing the 32-bit sequence wrap used to
    /// give that direction up for the rest of the connection: on CN the zone connection lasts the
    /// whole login, so every later duty went unrecorded while the status stayed healthy. Each
    /// direction is now counted from its own SYN, by the buffer and by Machina alike, so a direction
    /// reaches the wrap only after 4 GiB of its own data.
    /// </summary>
    [Fact]
    public void AGameDirectionCrossingTheSequenceWrapKeepsDecoding()
    {
        var messages = new List<(bool Inbound, ushort Opcode)>();
        var buffer = new FirstPacketBuffer(Local, 42, Decoding(messages));
        const uint syn = uint.MaxValue - 50;
        buffer.Offer(Packet(false, 100, 2), 101);
        buffer.Offer(Packet(true, syn, 18), 101);
        buffer.Pump(new[] { Owned() });

        // Three bundles: the first crosses zero, the other two follow it.
        for (var i = 0u; i < 3; i++)
        {
            buffer.Offer(Packet(true, unchecked(syn + 1 + i * 76), 24, Bundle((ushort)(i + 1))), 101);
        }

        // Before Pump on purpose: a refused frame must fail the test, never reach the decoder.
        Assert.Equal(0, buffer.Counters.DamagedGameDirections);
        Assert.Equal(3, buffer.Usage.Packets);
        buffer.Pump(new[] { Owned() });
        buffer.Offer(Packet(false, 101, 24, Bundle(9)), 101);
        buffer.Pump(new[] { Owned() });

        Assert.Null(buffer.Failure);
        Assert.Equal(new[] { (true, (ushort)1), (true, (ushort)2), (true, (ushort)3), (false, (ushort)9) }, messages);
        Assert.Equal(0, buffer.Counters.DamagedGameDirections);
        Assert.Equal(0, buffer.Counters.StreamResets);
    }

    /// <summary>
    /// Audit 2026-10-20, A1-1. Machina compares sequences as plain unsigned numbers and treats a next
    /// sequence of zero as "not started", so it must see the same counted-from-the-SYN numbers the
    /// buffer decides on, not the ones on the wire. Only the sequence field changes.
    /// </summary>
    [Fact]
    public void MachinaIsFedSequencesCountedFromEachDirectionsOwnSyn()
    {
        var sink = new Sink();
        var buffer = new FirstPacketBuffer(Local, 42, _ => sink);
        buffer.Offer(Packet(false, 1000, 2), 101);
        buffer.Offer(Packet(true, uint.MaxValue - 10, 18), 101);
        buffer.Offer(Packet(false, 1001, 24, Bundle(1)), 101);
        buffer.Offer(Packet(true, uint.MaxValue - 9, 24, Bundle(2)), 101);
        buffer.Offer(Packet(false, 1077, 24, Bundle(3)), 101);
        buffer.Pump(new[] { Owned() });

        var fed = sink.Packets.Select(p => (Inbound: BinaryPrimitives.ReadUInt32LittleEndian(p.AsSpan(12)) == Remote,
            Sequence: BinaryPrimitives.ReadUInt32BigEndian(p.AsSpan(24)))).ToArray();
        Assert.Equal(new[] { (false, 0u), (true, 0u), (false, 1u), (true, 1u), (false, 77u) }, fed);
        Assert.Equal(Packet(true, 1, 24, Bundle(2)), sink.Packets[3]);
    }

    [Theory]
    [InlineData(uint.MaxValue - 76, 0)] // Data ends at zero on the wire.
    [InlineData(uint.MaxValue - 50, 0)] // Data crosses zero.
    [InlineData(uint.MaxValue - 76, 20)] // Overlap retransmission ends at zero.
    [InlineData(uint.MaxValue - 50, 20)] // Overlap retransmission crosses zero.
    public void SequenceWrapOnTheWireDecodesWithoutTheActualMachinaDecoderLooping(uint synSequence, int prefixLength)
    {
        var messages = 0;
        var buffer = new FirstPacketBuffer(Local, 42, stream => new FirstPacketDecoder(stream.Connection,
            (_, _, _, _) => messages++));
        buffer.Offer(Packet(false, synSequence, 2), 101);
        buffer.Pump(new[] { Owned() });
        var bundle = Bundle(9);
        var start = synSequence + 1;
        if (prefixLength != 0)
        {
            buffer.Offer(Packet(false, start, 24, bundle[..prefixLength]), 101);
            buffer.Pump(new[] { Owned() });
        }
        var overlapOffset = prefixLength / 2;
        buffer.Offer(Packet(false, unchecked(start + (uint)overlapOffset), 24, bundle[overlapOffset..]), 101);
        // These assertions precede Pump deliberately: a frame that ends at zero on the wire, handed
        // to Machina as it is, can make its decoder return the frame forever. The buffer must have
        // taken it in its own direction's numbering, without giving the direction up.
        Assert.Equal(1, buffer.Usage.Packets);
        Assert.Equal(0, buffer.Counters.DamagedGameDirections);
        Assert.Null(buffer.Failure);
        buffer.Pump(new[] { Owned() });
        buffer.Stop();
        Assert.Equal(1, messages);
    }

    [Fact]
    public void MaximumSynSequenceOpensAStreamThatDecodes()
    {
        var created = 0;
        var messages = 0;
        var buffer = new FirstPacketBuffer(Local, 42, stream =>
        {
            created++;
            return new FirstPacketDecoder(stream.Connection, (_, _, _, _) => messages++);
        });
        buffer.Offer(Packet(false, uint.MaxValue, 2), 101);
        buffer.Offer(Packet(false, 0, 24, Bundle(9)), 101);
        // Counted from the SYN, the handshake is zero and its data starts at one: Machina never
        // sees a next sequence of zero (see MachinaIsFedSequencesCountedFromEachDirectionsOwnSyn).
        Assert.Equal(0, buffer.Counters.DroppedNoStream);
        Assert.Equal(2, buffer.Usage.Packets);
        buffer.Pump(new[] { Owned() });
        buffer.Stop();
        Assert.Null(buffer.Failure);
        Assert.Equal(1, created);
        Assert.Equal(1, messages);
        Assert.Equal((0, 0, 0), buffer.Usage);
    }

    [Theory]
    [InlineData(uint.MaxValue - 200, 0x80000000u - 200u)] // Half the sequence space past a SYN near the wrap.
    [InlineData(100u, 0x80000065u)] // Exactly half the sequence space is ambiguous.
    [InlineData(1000u, 900u)] // A segment from before its own SYN, which only an earlier connection can send.
    [InlineData(1000u, 990u)] // A segment running across its own SYN.
    public void AmbiguousSequenceDistanceAbandonsThatDirectionWithoutAdvancingTheDecoder(uint synSequence, uint sequence)
    {
        var sink = new Sink();
        var buffer = new FirstPacketBuffer(Local, 42, _ => sink);
        buffer.Offer(Packet(false, synSequence, 2), 101);
        buffer.Pump(new[] { Owned() });
        buffer.Offer(Packet(false, sequence, 24, Bundle(9)), 101);
        Assert.Null(buffer.Failure);
        Assert.Equal(1, buffer.Counters.DamagedGameDirections);
        buffer.Pump(new[] { Owned() });
        Assert.Single(sink.Packets); // Only the established SYN reached the decoder.
        Assert.Equal(0, buffer.Usage.Packets);
    }

    /// <summary>
    /// Audit 2026-10-03, CS-8. The decode-time recheck catches a frame that was in range when it
    /// arrived and is no longer, because the decoder advanced past segments queued in front of it.
    /// It is the game stream's own frame, so it costs that direction - reported with its connection,
    /// behind what was decoded - and never the capture with every other connection in it.
    /// Sequences count from each direction's own SYN (audit 2026-10-20, A1-1), so a frame can only
    /// lie half the sequence space behind the decoder once the direction has carried 2 GiB: the
    /// test pushes that much through first.
    /// </summary>
    [Fact]
    public void AFrameThatBecomesAmbiguousBeforeDecodingAbandonsOnlyItsDirection()
    {
        var reports = new List<string>();
        var buffer = new FirstPacketBuffer(Local, 42, _ => new SmallFrameRecorder(reports),
            clock: () => TimeSpan.Zero,
            directionDamaged: (stream, inbound) => reports.Add(
                "damaged " + stream.Connection.LocalPort + (inbound ? " in" : " out")));
        const uint syn = 0x80000100u;
        buffer.Offer(Packet(false, syn, 2), 101);
        buffer.Offer(Packet(true, 500, 18), 101);
        buffer.Pump(new[] { Owned() });

        // Just over 2 GiB on the outbound direction, one large segment at a time.
        const uint chunk = 65_000;
        var bulk = Packet(false, 0, 24, new byte[chunk]);
        var next = 1u;
        while (next <= 0x80000000u)
        {
            BinaryPrimitives.WriteUInt32BigEndian(bulk.AsSpan(24), unchecked(syn + next));
            buffer.Offer(bulk, 101);
            buffer.Pump(new[] { Owned() });
            next += chunk;
        }

        // Both arrive before the next decode, while the outbound side still expects next: the
        // second is a stale retransmission just inside half the sequence space, so it is accepted.
        // Feeding the first moves the expected sequence 76 bytes on, and the second is then
        // exactly as far away as an ambiguous frame.
        buffer.Offer(Packet(false, unchecked(syn + next), 24, Bundle(1)), 101);
        buffer.Offer(Packet(false, unchecked(syn + next - 0x7FFFFFF0u), 24, Bundle(2)), 101);
        Assert.Equal(0, buffer.Counters.DamagedGameDirections);
        buffer.Pump(new[] { Owned() });

        Assert.Null(buffer.Failure);
        Assert.Equal(1, buffer.Counters.DamagedGameDirections);
        Assert.Equal(0, buffer.Usage.Packets);

        // The inbound direction of the same connection still decodes.
        buffer.Offer(Packet(true, 501, 24, Bundle(9)), 101);
        buffer.Pump(new[] { Owned() });

        Assert.Null(buffer.Failure);
        Assert.Equal(new[] { "out 0", "in 0", "out " + next, "damaged 41000 out", "in 1" }, reports);
    }

    /// <summary>Records direction and fed sequence of every frame short enough to be a handshake or a test bundle.</summary>
    private sealed class SmallFrameRecorder(List<string> reports) : IFirstPacketDecoder
    {
        public void Feed(byte[] ipv4, bool inbound)
        {
            if (ipv4.Length > 200) return;
            reports.Add((inbound ? "in " : "out ") + BinaryPrimitives.ReadUInt32BigEndian(ipv4.AsSpan(24)));
        }
    }

    [Theory]
    [InlineData(uint.MaxValue - 77)] // End at uint.MaxValue remains valid; only crossing zero is refused.
    [InlineData(0u)] // Initial SYN zero is valid because its next sequence is one.
    public void NonWrappingBoundarySequencesStillDecodeExactlyOnce(uint synSequence)
    {
        var messages = 0;
        var buffer = new FirstPacketBuffer(Local, 42, stream => new FirstPacketDecoder(stream.Connection,
            (_, _, _, _) => messages++));
        buffer.Offer(Packet(false, synSequence, 2), 101);
        buffer.Offer(Packet(false, synSequence + 1, 24, Bundle(9)), 101);
        buffer.Pump(new[] { Owned() });
        buffer.Offer(Packet(false, synSequence + 1, 24, Bundle(9)), 101);
        buffer.Pump(new[] { Owned() });
        buffer.Stop();
        Assert.Null(buffer.Failure);
        Assert.Equal(1, messages);
    }
}
