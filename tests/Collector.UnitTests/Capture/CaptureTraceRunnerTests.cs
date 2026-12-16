using System.Net;
using System.Reflection;
using System.Text;
using System.Text.Json.Nodes;
using Machina.Infrastructure;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The <c>--capture-trace</c> run around the sanitized trace: what it checks before it opens live evidence (game
/// identity, region, adapter, connections already open), how it starts and ends the source, and what it leaves on
/// disk when writing fails. The trace file itself is covered by <see cref="CaptureTraceTests"/>.
///
/// Everything runs on a machine with no Npcap and no game: fake process, file, adapter and connection tables stand
/// in for the real ones.
/// </summary>
public sealed class CaptureTraceRunnerTests
{
    [Fact]
    public async Task TraceDrainTimeoutReturnsFailureWithoutClosingAnInFlightWriterOrHashingIt()
    {
        using var directory = new TempDirectory("Trace");
        var path = Path.Combine(directory.Path, "blocked-trace.jsonl");
        var source = new FakeCaptureSource();
        BlockingTraceWriter? writer = null;
        var run = Task.Run(() => CaptureTraceRunner.Run(new CaptureTraceOptions(path, DurationSeconds: 1, AdapterId: "adapter"),
            TraceServices(source, processes: Client(executable: null), files: new FakeGameFileReader(),
                tcp: new FakeProcessTcpTable()) with
            {
                TraceWriterFactory = output => writer = new BlockingTraceWriter(output),
                // A short drain, so the run settles well inside the budget below (R4, L-C3): about 1.4 s, not 3 s of 6.
                DrainTimeout = TimeSpan.FromMilliseconds(200),
            }));
        Assert.True(SpinWait.SpinUntil(() => source.IsRunning, 5000));
        source.PushOpcode(1);
        Assert.True(writer!.Entered.Wait(5000));
        try
        {
            Assert.Equal(1, await run.WaitAsync(TimeSpan.FromSeconds(6)));
            Assert.False(writer.Closed);
            Assert.False(File.Exists(path + CaptureTraceDigest.SidecarExtension));
        }
        finally { writer.Release.Set(); }
        Assert.True(SpinWait.SpinUntil(() => writer.Closed, 5000));
    }

    private sealed class BlockingTraceWriter(string path) : TextWriter
    {
        private readonly StreamWriter _inner = new(path, append: false);
        internal readonly ManualResetEventSlim Entered = new(), Release = new();
        internal volatile bool Closed;
        public override Encoding Encoding => _inner.Encoding;
        public override void Write(string? value)
        {
            if (value?.Contains("\"seq\"", StringComparison.Ordinal) == true)
            { Entered.Set(); Release.Wait(); }
            _inner.Write(value);
        }
        public override void Write(char value) => _inner.Write(value);
        public override void Flush() => _inner.Flush();
        protected override void Dispose(bool disposing) { _inner.Dispose(); Closed = true; base.Dispose(disposing); }
    }

    [Fact]
    public void TraceRun_StopsAndKeepsAValidSummary_WhenMarkerWritingFails()
    {
        using var directory = new TempDirectory("Trace");
        var tracePath = Path.Combine(directory.Path, "marker-write-failure.jsonl");
        var source = new RecordingTraceSource(faultOnStart: false);
        var output = new StringWriter();

        var result = CaptureTraceRunner.Run(
            new CaptureTraceOptions(tracePath, AdapterId: "adapter"),
            TraceServices(source, output) with
            {
                Markers = new StringReader("pop\nentered\n"),
                TraceWriterFactory = path => new MarkerFailingFileWriter(path),
            });

        Assert.Equal(1, result);
        Assert.True(source.WasStopped);
        Assert.True(source.Disposed);
        Assert.True(File.Exists(tracePath + CaptureTraceDigest.SidecarExtension));
        Assert.Contains("抓包中断", output.ToString(), StringComparison.Ordinal);
        Assert.Contains("写入取证文件失败", output.ToString(), StringComparison.Ordinal);

        var analysis = CaptureTraceAnalysis.Load(tracePath);
        Assert.NotNull(analysis.Summary);
        Assert.Empty(analysis.Markers);
        Assert.Equal(0, (long)analysis.Summary!["markers"]!);
    }

    /// <summary>
    /// Audit 2026-10-03 CS1-X1. A process listing that failed read as "the game is not running",
    /// so one unanswered process-table read ended a trace while the game was still being played.
    /// A failed listing cannot tell; only a listing that answers without the client ends it.
    /// </summary>
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void TraceRun_EndsOnlyWhenAListingAnswersWithoutTheClient(bool clientExits)
    {
        using var directory = new TempDirectory("Trace");
        var tracePath = Path.Combine(directory.Path, clientExits ? "exits.jsonl" : "listing-fails.jsonl");
        var processes = Client();
        var source = new StartHookTraceSource(() =>
        {
            if (clientExits)
            {
                processes.Clear();
            }
            else
            {
                processes.Fails = true;
            }
        });
        var status = new StringWriter();

        var result = CaptureTraceRunner.Run(
            new CaptureTraceOptions(tracePath, DurationSeconds: 1, AdapterId: "adapter"),
            TraceServices(source, processes: processes) with
            {
                Status = status,
                StatusInterval = TimeSpan.FromMilliseconds(50),
                TcpConnectionCounter = (_, _) => 0,
            });

        Assert.Equal(0, result);
        Assert.Equal(clientExits, status.ToString().Contains("游戏进程已退出", StringComparison.Ordinal));
    }

    /// <summary>A source that runs a test's action when it is started, and never faults.</summary>
    private sealed class StartHookTraceSource(Action onStart) : ICaptureSource
    {
        public string Kind => "start-hook-trace";

        public bool IsRunning { get; private set; }

        public bool ReadsGameExecutable => false;

        public void Start(CaptureStartOptions options, ICaptureSourceObserver observer)
        {
            IsRunning = true;
            onStart();
        }

        public void Stop() => IsRunning = false;

        public void Dispose() => Stop();
    }

    [Fact]
    public void TraceRun_OptsIntoCandidateSignature_ForTheDetectedRegionAndBuild()
    {
        using var directory = new TempDirectory("Trace");
        var tracePath = Path.Combine(directory.Path, "candidate-opt-in.jsonl");
        var source = new RecordingTraceSource();

        var result = CaptureTraceRunner.Run(new CaptureTraceOptions(tracePath), TraceServices(source));

        // The source deliberately reports a fault to end the otherwise unbounded trace.
        Assert.Equal(1, result);
        var options = Assert.IsType<CaptureStartOptions>(source.LastOptions);
        Assert.Equal(Region.Cn, options.Region);
        Assert.Equal(ClientBuild, options.GameBuild);
        Assert.True(options.AllowCandidateOodleSignature);
        Assert.Equal(OodleMode.FfxivTcp, options.Oodle);
    }

    [Theory]
    [InlineData(null, "2026.08.05.0000.0000", false)]
    [InlineData(@"D:\sdo\game\ffxiv_dx11.exe", null, false)]
    [InlineData(@"D:\unidentified\game\ffxiv_dx11.exe", "2026.08.05.0000.0000", false)]
    [InlineData(@"D:\sdo\game\ffxiv_dx11.exe", "2026.08.05.0000.0000", true)]
    public void TraceRun_RequiresCompleteGameIdentity_BeforeOpeningLiveEvidence(
        string? executablePath, string? gameBuild, bool identityReady)
    {
        using var directory = new TempDirectory("Trace");
        var tracePath = Path.Combine(directory.Path, "identity-gate.jsonl");
        var files = executablePath is not null && gameBuild is not null
            ? VersionOf(executablePath, gameBuild)
            : new FakeGameFileReader();
        var source = new RecordingTraceSource(CaptureTraceRunner.LiveSourceKind);
        var output = new StringWriter();

        var result = CaptureTraceRunner.Run(
            new CaptureTraceOptions(tracePath, AdapterId: "adapter"),
            TraceServices(source, output, Client(executablePath), files, new FakeProcessTcpTable()) with
            {
                TcpConnectionCounter = (_, _) => 0,
            });

        Assert.Equal(1, result); // The ready source reports a fault to end the test run.
        Assert.True(source.Disposed);
        Assert.Equal(identityReady, File.Exists(tracePath));
        if (identityReady)
        {
            var options = Assert.IsType<CaptureStartOptions>(source.LastOptions);
            Assert.Equal(Region.Cn, options.Region);
            Assert.Equal(gameBuild, options.GameBuild);
            Assert.Equal(executablePath, options.GameExecutablePath);
            Assert.True(options.AllowCandidateOodleSignature);
        }
        else
        {
            Assert.Null(source.LastOptions);
            Assert.False(File.Exists(tracePath + CaptureTraceDigest.SidecarExtension));
            Assert.DoesNotContain(CaptureTraceRunner.MarkerPrompt, output.ToString(), StringComparison.Ordinal);
        }
    }

    /// <summary>
    /// Audit 2026-11-03, A2-4. A client whose path names no region (a custom
    /// folder) is refused with a sentence that says so and names the one way out on the command
    /// line, never "wait for the client" or "use the settings", which the trace does not read. A
    /// region given with <c>--region</c> is used for such a path, but never relabels a path that
    /// names another region.
    /// </summary>
    [Fact]
    public void TraceRun_NamesTheMissingRegion_AndTakesItFromTheCommandLine()
    {
        // A Steam install names the Global region since audit 2026-11-20, A2-5.
        const string unmarked = @"D:\Games\FF14\game\ffxiv_dx11.exe";
        const string userjoy = @"C:\Program Files\USERJOY GAMES\FINAL FANTASY XIV TC\game\ffxiv_dx11.exe";
        using var directory = new TempDirectory("Trace");
        var files = new FakeGameFileReader()
            .With(Path.Combine(Path.GetDirectoryName(unmarked)!, GameProcessLocator.VersionFileName), "2026.10.01.0000.0000")
            .With(Path.Combine(Path.GetDirectoryName(userjoy)!, GameProcessLocator.VersionFileName), "2026.10.01.0000.0000");

        (int Result, string Output, RecordingTraceSource Source) Run(string exe, Region? region, string name)
        {
            var source = new RecordingTraceSource(CaptureTraceRunner.LiveSourceKind);
            var output = new StringWriter();
            var result = CaptureTraceRunner.Run(
                new CaptureTraceOptions(Path.Combine(directory.Path, name), AdapterId: "adapter", Region: region),
                TraceServices(source, output, Client(exe), files, new FakeProcessTcpTable()) with
                {
                    TcpConnectionCounter = (_, _) => 0,
                });
            return (result, output.ToString(), source);
        }

        var refused = Run(unmarked, null, "unmarked.jsonl");
        Assert.Equal(1, refused.Result);
        Assert.Null(refused.Source.LastOptions);
        Assert.Contains(CaptureTraceRunner.RegionRefusal, refused.Output, StringComparison.Ordinal);
        Assert.Contains(CaptureTraceCli.RegionFlag, CaptureTraceRunner.RegionRefusal, StringComparison.Ordinal);
        Assert.DoesNotContain(CaptureTraceRunner.GameIdentityRefusal, refused.Output, StringComparison.Ordinal);

        var named = Run(unmarked, Region.Global, "named.jsonl");
        Assert.Equal(Region.Global, Assert.IsType<CaptureStartOptions>(named.Source.LastOptions).Region);
        Assert.True(File.Exists(Path.Combine(directory.Path, "named.jsonl")));

        var contradicted = Run(userjoy, Region.Cn, "contradicted.jsonl");
        Assert.Equal(1, contradicted.Result);
        Assert.Null(contradicted.Source.LastOptions);
        Assert.Contains(CaptureTraceRunner.RegionRefusal, contradicted.Output, StringComparison.Ordinal);
    }

    [Theory]
    [InlineData("CN", Region.Cn)]
    [InlineData("tc", Region.Tc)]
    [InlineData("Global", Region.Global)]
    [InlineData("UNKNOWN", null)]
    [InlineData("JP", null)]
    [InlineData("", null)]
    public void TraceCli_ReadsOnlyTheThreeNamedRegions(string text, Region? expected) =>
        Assert.Equal(expected, CaptureTraceCli.ParseRegion(text));

    [Fact]
    public void TraceRun_RefusesMidstreamLiveCapture_BeforeStartingTheSource()
    {
        using var directory = new TempDirectory("Trace");
        var tracePath = Path.Combine(directory.Path, "midstream-refused.jsonl");
        var output = new StringWriter();
        var source = new RecordingTraceSource(CaptureTraceRunner.LiveSourceKind);

        var result = CaptureTraceRunner.Run(
            new CaptureTraceOptions(tracePath, AdapterId: "adapter"),
            TraceServices(source, output) with { TcpConnectionCounter = (_, _) => 2 });

        Assert.Equal(1, result);
        Assert.Null(source.LastOptions);
        Assert.False(File.Exists(tracePath));
        Assert.Contains(CaptureTraceRunner.MidstreamRefusalPrefix, output.ToString(), StringComparison.Ordinal);
        Assert.Contains("当前连接数: 2", output.ToString(), StringComparison.Ordinal);
        // The doctor block above lists adapters by name only; the advice names where the id is.
        Assert.Contains(CaptureTraceRunner.AdapterIdSource, output.ToString(), StringComparison.Ordinal);
        Assert.DoesNotContain("id 见 --capture-doctor", output.ToString(), StringComparison.Ordinal);
        // Title-screen web connections are not counted, so a refused client has logged in: it is sent back to
        // the title screen, and the flag stays for a proxy that still counts there (audit 2026-12-06, A2b-3, Q4-2).
        Assert.Contains(CaptureTraceCli.AllowMidstreamFlag, output.ToString(), StringComparison.Ordinal);
        Assert.Contains("请先登出到标题画面", output.ToString(), StringComparison.Ordinal);
        Assert.DoesNotContain("也可能已有连接", output.ToString(), StringComparison.Ordinal);
        Assert.Contains("停在标题画面（不要登录）", CaptureTraceRunner.GameRefusal, StringComparison.Ordinal);
        // The doctor report printed above the refusal does not claim the software has no profile.
        Assert.Contains(CaptureCli.ProfileNotLoadedMessage, output.ToString(), StringComparison.Ordinal);
        Assert.DoesNotContain(NoProfileStatusProvider.Message.Chinese, output.ToString(), StringComparison.Ordinal);
        Assert.True(source.Disposed);
    }

    [Fact]
    public void TcpConnectionProbe_CountsOnlyTheSelectedAdaptersConnections()
    {
        var selected = IPAddress.Parse("10.0.0.2");
        var unrelated = IPAddress.Parse("127.0.0.1");
        // Both are connected: a row without a remote end is a socket, not a connection (2026-12-06).
        var server = ToMachinaAddress(IPAddress.Parse("203.0.113.30"));
        var connections = new[]
        {
            new TCPConnection { LocalIP = ToMachinaAddress(selected), LocalPort = 50000, RemoteIP = server, RemotePort = 55025 },
            new TCPConnection { LocalIP = ToMachinaAddress(unrelated), LocalPort = 50001, RemoteIP = server, RemotePort = 55025 },
        };

        var probe = typeof(CaptureTraceRunner).Assembly.GetType(
            "MentorRecorder.Collector.Capture.GameTcpConnectionProbe");
        var count = probe?.GetMethod(
            "CountOnLocalAddress", BindingFlags.Static | BindingFlags.NonPublic);

        Assert.NotNull(count);
        Assert.Equal(1, Assert.IsType<int>(count!.Invoke(null, new object[] { connections, selected })));
    }

    [Fact]
    public void TraceRun_RefusesALiveAdapterWithoutAnIpv4BindAddress()
    {
        using var directory = new TempDirectory("Trace");
        var tracePath = Path.Combine(directory.Path, "missing-bind-address.jsonl");
        var source = new RecordingTraceSource(CaptureTraceRunner.LiveSourceKind);
        var output = new StringWriter();
        var counterCalled = false;

        var result = CaptureTraceRunner.Run(
            new CaptureTraceOptions(tracePath, AdapterId: "adapter"),
            TraceServices(source, output) with
            {
                Adapters = new AdapterEnumerator(
                    new FakeAdapterProvider().Add("adapter", "No IPv4 adapter"), new FakeProcessTcpTable()),
                TcpConnectionCounter = (_, _) =>
                {
                    counterCalled = true;
                    return 0;
                },
            });

        Assert.Equal(1, result);
        Assert.False(counterCalled);
        Assert.Null(source.LastOptions);
        Assert.False(File.Exists(tracePath));
        Assert.Contains(CaptureTraceRunner.AdapterRefusal, output.ToString(), StringComparison.Ordinal);
        // The doctor block above lists adapters by name only; the advice names where the id is.
        Assert.Contains(CaptureTraceRunner.AdapterIdSource, CaptureTraceRunner.AdapterRefusal, StringComparison.Ordinal);
        Assert.DoesNotContain("网卡列表中挑一张", CaptureTraceRunner.AdapterRefusal, StringComparison.Ordinal);
        Assert.True(source.Disposed);
    }

    [Fact]
    public void TraceRun_DisposesSource_WhenOutputPathCannotBeCreated()
    {
        using var directory = new TempDirectory("Trace");
        var blocker = Path.Combine(directory.Path, "not-a-directory");
        File.WriteAllText(blocker, "blocks Directory.CreateDirectory", new UTF8Encoding(false));
        var tracePath = Path.Combine(blocker, "trace.jsonl");
        var source = new RecordingTraceSource();

        Assert.ThrowsAny<IOException>(() => CaptureTraceRunner.Run(new CaptureTraceOptions(tracePath), TraceServices(source)));

        Assert.True(source.Disposed);
    }

    [Fact]
    public void TraceRun_DoesNotOverwriteExistingEvidence()
    {
        using var directory = new TempDirectory("Trace");
        var tracePath = Path.Combine(directory.Path, "existing.jsonl");
        const string original = "existing evidence\n";
        File.WriteAllText(tracePath, original, new UTF8Encoding(false));
        var source = new RecordingTraceSource();

        Assert.Throws<IOException>(() => CaptureTraceRunner.Run(new CaptureTraceOptions(tracePath), TraceServices(source)));

        Assert.Equal(original, File.ReadAllText(tracePath));
        Assert.Null(source.LastOptions);
        Assert.True(source.Disposed);
    }

    private const int ClientPid = 1234;
    private const string ClientExecutable = @"D:\sdo\game\ffxiv_dx11.exe";
    private const string ClientBuild = "2026.08.05.0000.0000";

    /// <summary>The DX11 client at pid 1234, running <paramref name="executable"/> (unknown when null).</summary>
    private static FakeGameProcessProvider Client(string? executable = ClientExecutable) =>
        new FakeGameProcessProvider().Add(GameProcessLocator.Dx11ProcessName, ClientPid, path: executable);

    /// <summary>The build file beside <paramref name="executable"/>.</summary>
    private static FakeGameFileReader VersionOf(string executable, string build = ClientBuild) =>
        new FakeGameFileReader().With(
            Path.Combine(Path.GetDirectoryName(executable)!, GameProcessLocator.VersionFileName), build);

    /// <summary>
    /// A trace run on a declared machine: healthy Npcap, the CN client <see cref="Client"/> with its build file,
    /// its traffic on the adapter "adapter" (10.0.0.2), no marker typed, nothing printed to the console.
    /// </summary>
    private static CaptureTraceServices TraceServices(
        ICaptureSource source,
        TextWriter? output = null,
        IGameProcessProvider? processes = null,
        IGameFileReader? files = null,
        IProcessTcpTable? tcp = null) => new()
    {
        Npcap = new NpcapDetector(FakeNpcapEnvironment.Healthy()),
        Game = new GameProcessLocator(processes ?? Client(), files ?? VersionOf(ClientExecutable)),
        Adapters = new AdapterEnumerator(
            new FakeAdapterProvider().Add("adapter", "Ethernet", addresses: "10.0.0.2"),
            tcp ?? new FakeProcessTcpTable().With(ClientPid, "10.0.0.2")),
        SourceFactory = () => source,
        Markers = new StringReader(string.Empty),
        Output = output ?? new StringWriter(),
        Status = new StringWriter(),
        InstallCancelHandler = false,
    };

    [Theory]
    [InlineData(2)]
    [InlineData(null)]
    public void TraceRun_PreservesKnownAndUnknownConnectionCounts(int? connectionCount)
    {
        using var directory = new TempDirectory("Trace");
        var tracePath = Path.Combine(directory.Path, "midstream-allowed.jsonl");
        var output = new StringWriter();
        var source = new RecordingTraceSource(CaptureTraceRunner.LiveSourceKind);

        var result = CaptureTraceRunner.Run(
            new CaptureTraceOptions(tracePath, AdapterId: "adapter", AllowMidstream: connectionCount.HasValue),
            TraceServices(source, output) with { TcpConnectionCounter = (_, _) => connectionCount });

        // The recording source faults on start to end the run; what matters is that the source
        // was started at all and that the evidence file records the midstream join.
        Assert.Equal(1, result);
        Assert.NotNull(source.LastOptions);
        Assert.True(File.Exists(tracePath));
        if (connectionCount.HasValue)
            Assert.Contains(CaptureTraceRunner.MidstreamWarningPrefix, output.ToString(), StringComparison.Ordinal);
        else
            Assert.DoesNotContain(CaptureTraceRunner.MidstreamWarningPrefix, output.ToString(), StringComparison.Ordinal);
        Assert.DoesNotContain(CaptureTraceRunner.MidstreamRefusalPrefix, output.ToString(), StringComparison.Ordinal);

        var header = JsonNode.Parse(File.ReadLines(tracePath).First())!.AsObject();
        Assert.True(header.ContainsKey("midstream"));
        Assert.True(header.ContainsKey("preexisting_connections"));
        Assert.Equal(connectionCount.HasValue ? (bool?)true : null, header["midstream"]?.GetValue<bool>());
        Assert.Equal(connectionCount, header["preexisting_connections"]?.GetValue<int>());
        Assert.Equal(CaptureDiagnosticsSnapshot.LiveCaptureStatus, header["live_capture_status"]!.GetValue<string>());
    }

    private static uint ToMachinaAddress(IPAddress address) =>
        BitConverter.ToUInt32(address.GetAddressBytes());

    /// <summary>A trace file writer that throws on the first marker line.</summary>
    private sealed class MarkerFailingFileWriter : TextWriter
    {
        private readonly StreamWriter _inner;
        private bool _failed;

        public MarkerFailingFileWriter(string path) =>
            _inner = new StreamWriter(
                new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.Read),
                new UTF8Encoding(false));

        public override Encoding Encoding => _inner.Encoding;

        public override void Write(string? value)
        {
            if (!_failed && value?.Contains("\"marker\":", StringComparison.Ordinal) == true)
            {
                _failed = true;
                throw new IOException("simulated marker sink failure");
            }

            _inner.Write(value);
        }

        public override void Write(char value) => _inner.Write(value);

        public override void Flush() => _inner.Flush();

        protected override void Dispose(bool disposing)
        {
            if (disposing)
            {
                _inner.Dispose();
            }

            base.Dispose(disposing);
        }
    }

    /// <summary>Captures start options and optionally ends a trace without waiting on real time.</summary>
    private sealed class RecordingTraceSource(
        string? kind = null,
        bool faultOnStart = true) : ICaptureSource
    {
        public string Kind { get; } = kind ?? "recording-trace";

        public bool IsRunning { get; private set; }

        public bool ReadsGameExecutable => false;

        public CaptureStartOptions? LastOptions { get; private set; }

        public bool Disposed { get; private set; }

        public bool WasStopped { get; private set; }

        public void Start(CaptureStartOptions options, ICaptureSourceObserver observer)
        {
            LastOptions = options;
            IsRunning = true;
            if (faultOnStart)
            {
                observer.OnFault("test trace complete", null);
            }
        }

        public void Stop()
        {
            WasStopped = true;
            IsRunning = false;
        }

        public void Dispose()
        {
            Disposed = true;
            Stop();
        }
    }
}
