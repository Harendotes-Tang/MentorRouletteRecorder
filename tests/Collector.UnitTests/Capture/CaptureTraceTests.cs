using System.Text;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Decoded;
using static MentorRecorder.Collector.UnitTests.TraceSinkTestKit;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The sanitized live-capture trace: its shape, its bounds, and what it must never contain.
///
/// A trace is written from live traffic and then handed to a human to read, so the privacy
/// rules are asserted negatively over the produced bytes -- no hexadecimal run longer than a
/// digest prefix, no address, no payload -- which is the property a reviewer of a real trace
/// can check for themselves.
///
/// Everything runs on a machine with no Npcap and no game: <see cref="FakeCaptureSource"/>
/// drives the same sink the live pipeline drives. The <c>--capture-trace</c> run that opens and
/// closes the file is covered by <see cref="CaptureTraceRunnerTests"/>.
/// </summary>
public sealed class CaptureTraceTests
{
    private const ushort PlantedOpcode = 0x0345;
    private const ushort NoiseOpcode = 0x0111;

    [Fact]
    public void WritesHeaderMessagesAndSummary_AsOneJsonObjectPerLine()
    {
        var writer = new StringWriter();
        var sink = NewSink(writer);

        sink.WriteHeader(Header());
        Drive(sink, (PlantedOpcode, 24), (NoiseOpcode, 8));
        sink.WriteSummary(dropped: 0);

        var lines = Lines(writer);
        Assert.Equal(4, lines.Count);

        var header = Parse(lines[0]);
        Assert.Equal(CaptureTraceSink.TraceVersion, (int)header["trace_version"]!);
        Assert.False((bool)header["synthetic"]!);
        Assert.Equal(CaptureDiagnosticsSnapshot.LiveCaptureStatus, (string)header["live_capture_status"]!);
        Assert.Equal("CN", (string)header["region"]!);
        Assert.Equal("FfxivTcp", (string)header["oodle_mode"]!);
        Assert.Equal("1.79", (string)header["npcap_version"]!);

        var first = Parse(lines[1]);
        Assert.Equal(1, (long)first["seq"]!);
        Assert.Equal("S2C", (string)first["dir"]!);
        Assert.Equal("0x0345", (string)first["op"]!);
        Assert.Equal(24, (int)first["len"]!);
        Assert.Equal(FfxivFraming.SegmentTypeIpc, (ushort)first["seg"]!);
        Assert.Equal(CaptureTraceSink.HashPrefixLength, ((string)first["h12"]!).Length);
        Assert.Matches("^[0-9a-f]+$", (string)first["h12"]!);

        var summary = Parse(lines[3]);
        Assert.True((bool)summary["summary"]!);
        Assert.Equal(2, (long)summary["messages"]!);
        Assert.Equal(0, (long)summary["dropped"]!);
        Assert.False((bool)summary["truncated"]!);
        Assert.Equal(2, summary["top_opcodes"]!.AsArray().Count);
    }

    [Fact]
    public void CountsEveryPayloadLength_ButNeverWritesAPayload()
    {
        var writer = new StringWriter();
        var sink = NewSink(writer);
        sink.WriteHeader(Header());

        using var source = Started(sink, StartOptions());
        for (var i = 0; i < 3; i++)
        {
            source.PushRaw(Message(PlantedOpcode, 32, fill: 0xAB));
        }

        sink.WriteSummary(dropped: 0);
        var text = writer.ToString();

        // A length-and-digest trace must never carry the bytes it measured, in any spelling.
        Assert.DoesNotContain("abababab", text, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain(Convert.ToBase64String(new byte[] { 0xAB, 0xAB, 0xAB }), text, StringComparison.Ordinal);

        var top = Parse(Lines(writer)[^1])["top_opcodes"]!.AsArray()[0]!;
        Assert.Equal(3, (long)top["count"]!);
        Assert.Equal(32, (int)top["len_min"]!);
        Assert.Equal(32, (int)top["len_max"]!);
    }

    [Fact]
    public void MarkerAllowlist_RejectsAddressesHexAndArbitraryText()
    {
        var writer = new StringWriter();
        var sink = NewSink(writer);
        sink.WriteHeader(Header());

        using (var source = Started(sink, StartOptions()))
        {
            source.PushRaw(Message(PlantedOpcode, 64, fill: 0xDE));
        }

        // Everything a careless tester might type at the prompt.
        sink.WriteMarker("pop 192.168.1.44");
        sink.WriteMarker("deadbeefdeadbeefdeadbeef");
        sink.WriteMarker("xdeadbeefdeadbeefy");
        sink.WriteMarker("entered");
        sink.WriteSummary(dropped: 0);

        var text = writer.ToString();
        var withoutDigests = Regex.Replace(text, "\"h12\":\"[0-9a-f]{12}\"", "\"h12\":\"\"");

        Assert.DoesNotMatch("[0-9a-fA-F]{13,}", withoutDigests);
        Assert.DoesNotMatch(@"\b\d{1,3}(\.\d{1,3}){3}\b", text);
        Assert.DoesNotContain("192.168", text, StringComparison.Ordinal);
        Assert.DoesNotContain("deadbeef", text, StringComparison.OrdinalIgnoreCase);
        var markers = Lines(writer).Where(line => Kind(line) == "marker")
            .Select(line => (string)Parse(line)["marker"]!).ToList();
        Assert.Equal(new[] { "entered" }, markers);
    }

    [Fact]
    public void InterleavesMarkersWithMessages_WhenTheyAreReadFromAReader()
    {
        var writer = new StringWriter();
        var sink = NewSink(writer);
        sink.WriteHeader(Header());

        using (var source = Started(sink, StartOptions()))
        {
            source.PushOpcode(NoiseOpcode);
            CaptureTraceMarkerPump.PumpAll(new StringReader("pop\n\n   \nentered\n"), sink);
            source.PushOpcode(PlantedOpcode);
        }

        sink.WriteSummary(dropped: 0);

        var kinds = Lines(writer).Select(Kind).ToList();
        Assert.Equal(
            new[] { "header", "message", "marker", "marker", "message", "summary" }, kinds);
        Assert.Equal(2, sink.MarkerCount);

        // Blank and whitespace-only lines are not markers: pressing Enter by accident must
        // not put a nameless marker in the evidence.
        var markers = Lines(writer).Where(line => Kind(line) == "marker")
            .Select(line => (string)Parse(line)["marker"]!).ToList();
        Assert.Equal(new[] { "pop", "entered" }, markers);
    }

    [Fact]
    public void BackgroundMarkerPump_WritesEveryNonEmptyLineAfterStart()
    {
        var writer = new StringWriter();
        var sink = NewSink(writer);
        sink.WriteHeader(Header());

        using (var pump = new CaptureTraceMarkerPump(
                   new StringReader("QUEUED\n\n pop \nentered\n"), sink))
        {
            pump.Start();
            Assert.True(SpinWait.SpinUntil(
                () => sink.MarkerCount == 3,
                TimeSpan.FromSeconds(2)));
        }

        sink.WriteSummary(dropped: 0);
        var markers = Lines(writer).Where(line => Kind(line) == "marker")
            .Select(line => (string)Parse(line)["marker"]!).ToList();
        Assert.Equal(new[] { "queued", "pop", "entered" }, markers);
    }

    [Fact]
    public void MarkerPump_ContainsReaderFailures_InsteadOfCrashingItsThread()
    {
        Exception? reported = null;
        var escaped = Record.Exception(() => CaptureTraceMarkerPump.PumpAll(
            new ThrowingTextReader(),
            NewSink(new StringWriter()),
            onError: error => reported = error));

        Assert.Null(escaped);
        var failure = Assert.IsType<InvalidOperationException>(reported);
        Assert.Equal("simulated marker reader failure", failure.Message);
    }

    [Fact]
    public void MarkerPump_ReportsSinkFailuresSeparately_AndStopsReading()
    {
        Exception? inputFailure = null;
        Exception? sinkFailure = null;
        var escaped = Record.Exception(() => CaptureTraceMarkerPump.PumpAll(
            new StringReader("pop\nentered\n"),
            NewSink(new ThrowingTextWriter()),
            onError: error => inputFailure = error,
            onSinkError: error => sinkFailure = error));

        Assert.Null(escaped);
        Assert.Null(inputFailure);
        var failure = Assert.IsType<IOException>(sinkFailure);
        Assert.Equal("simulated marker sink failure", failure.Message);
    }

    [Fact]
    public void UsesMessageObservationTime_WhenQueueDeliveryIsDelayed()
    {
        var writer = new StringWriter();
        var writeClock = new TestClock(
            new DateTimeOffset(2026, 1, 1, 0, 0, 30, TimeSpan.Zero));
        var sink = new CaptureTraceSink(
            writer, writeClock, () => TimeSpan.FromSeconds(30));
        sink.WriteHeader(Header());

        var observed = new DateTimeOffset(2026, 1, 1, 0, 0, 2, TimeSpan.Zero);
        sink.Accept(Captured(PlantedOpcode, 16, 0x2A, TimeSpan.FromSeconds(2), observed));
        sink.WriteSummary(dropped: 0);

        var message = Parse(Lines(writer)[1]);
        Assert.Equal(2000, (long)message["t_ms"]!);
        Assert.Equal("2026-01-01T00:00:02.000Z", (string)message["at_utc"]!);
    }

    [Fact]
    public void StopsWritingAndReportsTruncation_WhenTheLineCapIsReached()
    {
        var writer = new StringWriter();
        var sink = NewSink(writer, maxLines: 3);
        sink.WriteHeader(Header());

        using (var source = Started(sink, StartOptions()))
        {
            for (var i = 0; i < 10; i++)
            {
                source.PushOpcode(NoiseOpcode);
            }
        }

        sink.WriteSummary(dropped: 2);

        Assert.True(sink.Truncated);
        Assert.Equal(3, sink.WrittenCount);
        Assert.Equal(10, sink.MessageCount);

        var summary = Parse(Lines(writer)[^1]);
        Assert.True((bool)summary["truncated"]!);
        Assert.Equal(10, (long)summary["messages"]!);
        Assert.Equal(3, (long)summary["written"]!);
        Assert.Equal(2, (long)summary["dropped"]!);
        Assert.Equal(5, Lines(writer).Count);
    }

    [Fact]
    public void WritesASha256Sidecar_ThatMatchesTheTraceFile()
    {
        using var directory = new TempDirectory("Trace");
        var path = Path.Combine(directory.Path, "trace.jsonl");

        using (var file = new StreamWriter(path, false, new UTF8Encoding(false)))
        {
            var sink = NewSink(file);
            sink.WriteHeader(Header());
            sink.WriteSummary(dropped: 0);
        }

        var digest = CaptureTraceDigest.WriteSidecar(path);
        var sidecar = File.ReadAllText(path + CaptureTraceDigest.SidecarExtension);

        Assert.Equal(64, digest.Length);
        Assert.Equal(CaptureTraceDigest.Compute(path), digest);
        Assert.StartsWith(digest, sidecar, StringComparison.Ordinal);
        Assert.Contains("trace.jsonl", sidecar, StringComparison.Ordinal);
    }

    /// <summary>
    /// docs/privacy-boundary.md section 4.4. Elevated, in the data directory, a trace is hashed and its sidecar written
    /// only as plain files of one name: a second name of a file kept elsewhere is neither hashed nor written through.
    /// </summary>
    [Fact]
    public void Elevated_TheSidecarIsNeverWrittenAndNoTraceHashedThroughASecondName()
    {
        using var root = new PinnedDataRoot("Trace");
        var kept = Path.Combine(root.Protected, "kept.txt");
        File.WriteAllText(kept, "not a sidecar");
        var before = root.ProtectedContents();
        var path = root.Combine("trace.jsonl");
        File.WriteAllText(path, "{}\n");
        HardLink.Create(path + CaptureTraceDigest.SidecarExtension, kept);
        HardLink.Create(root.Combine("other.jsonl"), kept);

        Assert.Throws<Storage.UnsafeDataPathException>(() => CaptureTraceDigest.WriteSidecar(path));
        Assert.Throws<Storage.UnsafeDataPathException>(() => CaptureTraceDigest.Compute(root.Combine("other.jsonl")));

        Assert.Equal(before, root.ProtectedContents());
    }

    [Fact]
    public void RanksThePlantedOpcodeFirst_WhenItAppearsAtEveryPop()
    {
        using var directory = new TempDirectory("Trace");
        var path = Path.Combine(directory.Path, "sample.jsonl");
        File.WriteAllText(path, Sample(), new UTF8Encoding(false));

        var analysis = CaptureTraceAnalysis.Load(path);
        Assert.Equal(2, analysis.Markers.Count);
        Assert.Equal(0, analysis.UnreadableLines);

        var candidates = analysis.Candidates(CaptureTraceReport.DefaultWindowMs, "pop");
        var top = candidates[0];

        Assert.Equal("pop", top.Marker);
        Assert.Equal(CaptureTraceSink.FormatOpcode(PlantedOpcode), top.Opcode);
        Assert.Equal(2, top.MarkerHits);
        Assert.Equal(2, top.MarkerCount);
        Assert.Equal(1.0, top.Ratio, 3);

        // The background opcode falls inside both windows, so it is a candidate; it is also
        // everywhere else, which is what the ratio must demote.
        var noise = candidates.Single(row => row.Opcode == CaptureTraceSink.FormatOpcode(NoiseOpcode));
        Assert.True(noise.Ratio < top.Ratio);
    }

    [Fact]
    public void PrintsTheCandidateAsACandidate_NeverAsVerified()
    {
        using var directory = new TempDirectory("Trace");
        var path = Path.Combine(directory.Path, "sample.jsonl");
        File.WriteAllText(path, Sample(), new UTF8Encoding(false));

        var writer = new StringWriter();
        Assert.Equal(0, CaptureTraceReport.Run(path, markerName: null, windowMs: 5000, output: writer));

        var text = writer.ToString();
        Assert.Contains(CaptureTraceSink.FormatOpcode(PlantedOpcode), text, StringComparison.Ordinal);
        Assert.Contains("候选", text, StringComparison.Ordinal);
        Assert.Contains(CaptureTraceReport.CandidateWarning, text, StringComparison.Ordinal);

        // A report never promotes anything: the file it came from says UNVERIFIED and the
        // table says 候选, and neither word may be quietly upgraded on the way out.
        Assert.Contains(CaptureDiagnosticsSnapshot.LiveCaptureStatus, text, StringComparison.Ordinal);
        Assert.DoesNotContain("已验证的 opcode", text, StringComparison.Ordinal);
    }

    [Fact]
    public void ReadsATruncatedTrace_WithoutLosingTheLinesThatSurvived()
    {
        using var directory = new TempDirectory("Trace");
        var path = Path.Combine(directory.Path, "cut.jsonl");
        var lines = Sample().Split('\n', StringSplitOptions.RemoveEmptyEntries);
        File.WriteAllText(
            path,
            string.Join('\n', lines.Take(lines.Length - 1)) + "\n{\"seq\":9,\"t_",
            new UTF8Encoding(false));

        var analysis = CaptureTraceAnalysis.Load(path);

        Assert.Null(analysis.Summary);
        Assert.Equal(1, analysis.UnreadableLines);
        Assert.NotEmpty(analysis.Messages);
    }

    [Fact]
    public void ReportRefusesAFileAboveItsInMemorySizeLimit()
    {
        using var directory = new TempDirectory("Trace");
        var path = Path.Combine(directory.Path, "oversized.jsonl");
        using (var file = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None))
        {
            file.SetLength(CaptureTraceAnalysis.MaxInputBytes + 1);
        }

        var failure = Assert.Throws<InvalidDataException>(() => CaptureTraceAnalysis.Load(path));

        Assert.Contains(
            CaptureTraceAnalysis.MaxInputBytes.ToString(),
            failure.Message,
            StringComparison.Ordinal);
    }

    [Fact]
    public void ReportRefusesMoreThanItsMessageRowLimit()
    {
        using var directory = new TempDirectory("Trace");
        var path = Path.Combine(directory.Path, "too-many-rows.jsonl");
        using (var writer = new StreamWriter(path, false, new UTF8Encoding(false)))
        {
            const string row = "{\"op\":\"0x0001\",\"dir\":\"S2C\",\"len\":0}";
            for (var index = 0; index <= CaptureTraceAnalysis.MaxMessageRows; index++)
            {
                writer.WriteLine(row);
            }
        }

        var failure = Assert.Throws<InvalidDataException>(() => CaptureTraceAnalysis.Load(path));

        Assert.Contains(
            CaptureTraceAnalysis.MaxMessageRows.ToString(),
            failure.Message,
            StringComparison.Ordinal);
    }

    /// <summary>
    /// Audit 2026-10-03 OB-9. The writer accepted up to ten million message lines and advised
    /// raising <c>--max-lines</c>, while <c>--trace-report</c> refuses anything above its own row
    /// limit: a long trace was recorded and then could not be read. The writer's ceiling is the
    /// reader's limit.
    /// </summary>
    [Fact]
    public void TheWriterNeverAcceptsMoreMessageLinesThanTheReportReads()
    {
        Assert.True(CaptureTraceSink.MaxMaxLines <= CaptureTraceAnalysis.MaxMessageRows);
        Assert.True(CaptureTraceSink.DefaultMaxLines <= CaptureTraceSink.MaxMaxLines);

        Assert.Throws<FormatException>(() => CommandLineOptions.Parse(new[]
        {
            "--capture-trace", "t.jsonl", "--max-lines",
            (CaptureTraceAnalysis.MaxMessageRows + 1).ToString(System.Globalization.CultureInfo.InvariantCulture),
        }));

        using var directory = new TempDirectory("Trace");
        using var file = new StreamWriter(Path.Combine(directory.Path, "clamped.jsonl"));
        var sink = new CaptureTraceSink(file, new TestClock(DateTimeOffset.UnixEpoch), () => TimeSpan.Zero, int.MaxValue);
        Assert.Equal(CaptureTraceAnalysis.MaxMessageRows, sink.MaxLines);
    }

    /// <summary>
    /// Builds a small trace by hand: a steady background opcode, one planted opcode that only
    /// ever appears just before a <c>pop</c>, and two <c>pop</c> markers.
    /// </summary>
    private static string Sample()
    {
        var writer = new StringWriter();
        var now = TimeSpan.Zero;
        var sink = new CaptureTraceSink(
            writer, new TestClock(new DateTimeOffset(2026, 1, 1, 0, 0, 0, TimeSpan.Zero)), () => now);
        sink.WriteHeader(Header());

        for (var tick = 0; tick <= 60; tick++)
        {
            now = TimeSpan.FromSeconds(tick);
            sink.Accept(Captured(NoiseOpcode, 16, 0x01, now));

            if (tick is 10 or 40)
            {
                now = TimeSpan.FromMilliseconds((tick * 1000) + 100);
                sink.Accept(Captured(PlantedOpcode, 48, 0x02, now));
                now = TimeSpan.FromMilliseconds((tick * 1000) + 300);
                sink.WriteMarker("pop");
            }
        }

        now = TimeSpan.FromSeconds(61);
        sink.WriteSummary(dropped: 0);
        return writer.ToString();
    }

    private static CaptureStartOptions StartOptions() =>
        new("trace-test", 1234, null, "adapter", OodleMode.FfxivTcp, null, null);

    [Fact]
    public void Sink_TagsEveryLineWithItsConnection_AndSummarisesPerConnection()
    {
        var writer = new StringWriter();
        var now = TimeSpan.Zero;
        var sink = new CaptureTraceSink(
            writer, new TestClock(new DateTimeOffset(2026, 1, 1, 0, 0, 0, TimeSpan.Zero)), () => now);
        sink.WriteHeader(Header());

        sink.Accept(Captured(0x0101, 8, 0x11, TimeSpan.FromMilliseconds(10)) with { ConnectionKey = "aaaaaaaaaaaaaaaa" });
        sink.Accept(Captured(0x0102, 8, 0x22, TimeSpan.FromMilliseconds(20)) with { ConnectionKey = "aaaaaaaaaaaaaaaa" });
        sink.Accept(Captured(0x0101, 8, 0x33, TimeSpan.FromMilliseconds(30)) with { ConnectionKey = "bbbbbbbbbbbbbbbb" });
        sink.WriteSummary(dropped: 0);

        var lines = writer.ToString().Split('\n', StringSplitOptions.RemoveEmptyEntries)
            .Select(line => JsonNode.Parse(line)!.AsObject())
            .ToList();
        var messageLines = lines.Where(line => line.ContainsKey("op")).ToList();
        Assert.Equal(3, messageLines.Count);
        Assert.All(messageLines, line => Assert.Equal(CaptureTraceSink.ConnectionTagLength, line["conn"]!.GetValue<string>().Length));
        Assert.Equal("aaaaaaaa", messageLines[0]["conn"]!.GetValue<string>());
        Assert.Equal("bbbbbbbb", messageLines[2]["conn"]!.GetValue<string>());

        var summary = lines.Single(line => line.ContainsKey("summary"));
        var connections = summary["connections"]!.AsArray();
        Assert.Equal(2, connections.Count);
        Assert.Equal("aaaaaaaa", connections[0]!["conn"]!.GetValue<string>());
        Assert.Equal(2, connections[0]!["messages"]!.GetValue<long>());
        Assert.Equal(2, connections[0]!["distinct_opcodes"]!.GetValue<int>());
        Assert.Equal(10, connections[0]!["first_t_ms"]!.GetValue<long>());
        Assert.Equal(20, connections[0]!["last_t_ms"]!.GetValue<long>());
        Assert.Equal(1, connections[1]!["messages"]!.GetValue<long>());
        Assert.Equal(0, summary["untracked_connections"]!.GetValue<long>());
        // Never the full key, never an address.
        Assert.DoesNotContain("aaaaaaaaaaaaaaaa", writer.ToString(), StringComparison.Ordinal);
    }

    private static void Drive(CaptureTraceSink sink, params (ushort Opcode, int Length)[] messages)
    {
        using var source = Started(sink, StartOptions());
        foreach (var (opcode, length) in messages)
        {
            source.PushRaw(Message(opcode, length, fill: 0x7F));
        }
    }

    /// <summary>A well-formed IPC message whose payload is filled with a recognisable byte.</summary>
    private static byte[] Message(ushort opcode, int payloadLength, byte fill)
    {
        var message = FakeCaptureSource.BuildIpcMessage(opcode, payloadLength);
        message.AsSpan(FfxivFraming.HeaderBytes).Fill(fill);
        return message;
    }

    private static DecodedMessage Captured(
        ushort opcode,
        int payloadLength,
        byte fill,
        TimeSpan mono,
        DateTimeOffset? observedAt = null)
    {
        var payload = new byte[payloadLength];
        payload.AsSpan().Fill(fill);
        return new DecodedMessage(
            "trace-test",
            MessageDirection.Inbound,
            observedAt ?? new DateTimeOffset(2026, 1, 1, 0, 0, 0, TimeSpan.Zero).Add(mono),
            mono,
            0,
            FfxivFraming.SegmentTypeIpc,
            opcode,
            payload,
            "connection-not-written");
    }

    private static List<string> Lines(StringWriter writer) =>
        writer.ToString().Split('\n', StringSplitOptions.RemoveEmptyEntries).ToList();

    private static JsonObject Parse(string line) => JsonNode.Parse(line)!.AsObject();

    private static string Kind(string line)
    {
        var node = Parse(line);
        if (node.ContainsKey("trace_version"))
        {
            return "header";
        }

        if (node.ContainsKey("summary"))
        {
            return "summary";
        }

        return node.ContainsKey("marker") ? "marker" : "message";
    }

    private sealed class ThrowingTextReader : TextReader
    {
        public override string? ReadLine() =>
            throw new InvalidOperationException("simulated marker reader failure");
    }

    private sealed class ThrowingTextWriter : TextWriter
    {
        public override Encoding Encoding => Encoding.UTF8;

        public override void Write(char value) =>
            throw new IOException("simulated marker sink failure");
    }
}
