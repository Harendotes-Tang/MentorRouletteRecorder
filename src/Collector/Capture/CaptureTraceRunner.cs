using System.Diagnostics;
using System.Globalization;
using System.Net;
using System.Net.Sockets;
using System.Text;
using Machina.Infrastructure;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Protocol.Decoded;

namespace MentorRecorder.Collector.Capture;

/// <summary>What one trace run was asked to do.</summary>
/// <param name="OutputPath">JSON Lines file to write.</param>
/// <param name="DurationSeconds">Seconds to run; 0 means until Ctrl+C or the game exits.</param>
/// <param name="AdapterId">Adapter to use; null selects the one carrying the game's traffic.</param>
/// <param name="MaxLines">Cap on message lines written.</param>
/// <param name="Region">
/// Service region named on the command line (<c>--region</c>), for a client whose install path names
/// none; it never relabels a path that names another region. The trace reads no settings.
/// </param>
/// <param name="IdentityProbe">
/// Also write the keyed identity lines of <see cref="CaptureIdentityProbe"/> (<c>--identity-probe</c>).
/// </param>
/// <param name="DutyPhaseProbe">Record NPC combat clues without reading standard input.</param>
public sealed record CaptureTraceOptions(
    string OutputPath,
    int DurationSeconds = 0,
    string? AdapterId = null,
    int MaxLines = CaptureTraceSink.DefaultMaxLines,
    bool AllowMidstream = false,
    Domain.Region? Region = null,
    bool IdentityProbe = false,
    bool DutyPhaseProbe = false);

/// <summary>Everything <see cref="CaptureTraceRunner"/> depends on, so all of it can be substituted.</summary>
public sealed record CaptureTraceServices
{
    /// <summary>Npcap detection.</summary>
    public NpcapDetector Npcap { get; init; } = new();

    /// <summary>Game process discovery.</summary>
    public GameProcessLocator Game { get; init; } = new();

    /// <summary>Adapter enumeration.</summary>
    public AdapterEnumerator Adapters { get; init; } = new();

    /// <summary>Creates the capture source; the Machina/Npcap one when null.</summary>
    public Func<ICaptureSource>? SourceFactory { get; init; }

    /// <summary>
    /// The source of a trace or an evidence round: the substituted one, or the Machina/Npcap one
    /// stamping its messages with <paramref name="mono"/>, the clock the round's markers are
    /// stamped with too (audit 2026-11-20, A2b-1).
    /// </summary>
    /// <param name="oodleTempManifestPath">Manifest of the temp copies the live source owns.</param>
    /// <param name="mono">The round's one clock.</param>
    internal ICaptureSource CreateSource(string? oodleTempManifestPath, Func<TimeSpan> mono) =>
        SourceFactory?.Invoke() ?? new MachinaCaptureSource(
            Logger, oodleTempManifestPath: oodleTempManifestPath, mono: mono);

    /// <summary>Clock used for timestamps.</summary>
    public IClock Clock { get; init; } = SystemClock.Instance;

    /// <summary>Local diagnostic log.</summary>
    public RotatingFileLogger Logger { get; init; } = RotatingFileLogger.Disabled;

    /// <summary>Where markers are read from; standard input when null.</summary>
    public TextReader? Markers { get; init; }

    /// <summary>Where the human-facing report is printed; standard output when null.</summary>
    public TextWriter? Output { get; init; }

    /// <summary>Where the live status line is printed; standard error when null.</summary>
    public TextWriter? Status { get; init; }

    /// <summary>
    /// Opens the trace destination; the exclusive, create-new file writer when null. Tests
    /// replace this to exercise failures that happen after a file has already been opened.
    /// </summary>
    public Func<string, TextWriter>? TraceWriterFactory { get; init; }

    /// <summary>
    /// Key file of the identity probe; the one in the managed data root when null. Tests point it
    /// at a temporary folder so they never create or read the user's key.
    /// </summary>
    public string? IdentityKeyPath { get; init; }

    /// <summary>Version stamped on the header line.</summary>
    public string CollectorVersion { get; init; } = "0.0.0";

    /// <summary>How often the status line is printed and the game is re-checked.</summary>
    public TimeSpan StatusInterval { get; init; } = TimeSpan.FromSeconds(5);

    /// <summary>
    /// How long the end of a trace waits for the queue to drain and again for the marker writes, before the run is
    /// reported as failed with the writer left open. Tests shorten it.
    /// </summary>
    public TimeSpan DrainTimeout { get; init; } = TimeSpan.FromSeconds(2);

    /// <summary>
    /// Counts the game's current TCP connections on the selected adapter address; null means
    /// the operating-system query failed and capture should proceed rather than refuse on a
    /// guess.
    /// </summary>
    public Func<int, IPAddress?, int?> TcpConnectionCounter { get; init; } =
        GameTcpConnectionProbe.TryCount;

    /// <summary>
    /// Counts connections over the complete capture plan. A legacy injected address counter
    /// remains authoritative when this is unset; the production default queries all paths.
    /// </summary>
    public Func<int, CapturePathPlan, int?>? TcpPathConnectionCounter { get; init; }

    /// <summary>
    /// Tables the default count reads; the system tables when null. Tests declare host facts here
    /// to tell a count the tables cannot give from a query that failed.
    /// </summary>
    internal IProcessNetworkConnectionProvider? ConnectionTables { get; init; }

    internal int? CountConnections(int processId, CaptureAdapterView adapter, CapturePathPlan plan) =>
        ProbeConnections(processId, adapter, plan).Count;

    /// <summary>
    /// The game's connections over the plan. An injected counter answers a count or null for
    /// "query failed"; only the default probe can also say that the tables cannot answer at all
    /// (audit 2026-11-03, A2-3).
    /// </summary>
    internal GameConnectionCount ProbeConnections(int processId, CaptureAdapterView adapter, CapturePathPlan plan) =>
        TcpPathConnectionCounter is { } countPaths ? new(countPaths(processId, plan), false) :
        !TcpConnectionCounter.Equals((Func<int, IPAddress?, int?>)GameTcpConnectionProbe.TryCount)
            ? new(TcpConnectionCounter(processId, adapter.BindAddress), false)
            : GameTcpConnectionProbe.ProbePaths(processId, plan,
                ConnectionTables ?? SystemProcessConnectionTable.Instance);

    /// <summary>False leaves Ctrl+C alone, for tests that must not touch the console.</summary>
    public bool InstallCancelHandler { get; init; } = true;
}

/// <summary>
/// The <c>--capture-trace</c> mode: record one live session as opcode-level evidence.
///
/// docs/protocol-profile-format.md §5 refuses a constant that was not observed, so before any
/// protocol profile can exist somebody has to observe, on their own machine, which opcodes
/// appear when a duty pops and when it ends. This is the first step of
/// docs/live-validation-guide.md and produces that observation and nothing more: a sanitized
/// JSON Lines file of opcode, direction, length and payload digest, plus the markers the user
/// typed while playing.
///
/// It stands alone on purpose. No database is opened, no Named Pipe is served, no protocol
/// profile is consulted and no record is written: there is no state to corrupt, so a trace run
/// can never produce a run record out of guessed opcodes. Nothing is parsed either, except by the
/// two opt-in probes: <c>--identity-probe</c> digests with a local key the actor identifiers of
/// messages about this client (<see cref="CaptureIdentityProbe"/>), and <c>--duty-phase-probe</c>
/// reads a fixed set of combat messages of one CN build into per-trace aliases and clues on the
/// message lines (<see cref="CaptureDutyPhaseProbe"/>). The pipeline
/// is otherwise the shipping one -- the same detectors, the same Machina/Npcap source, the
/// same bounded queue -- so what the trace saw is what capture would have seen.
///
/// Everything the mode can produce is bounded: the queue is bounded and drops oldest, the
/// file is bounded by a line cap, and the run is bounded by <c>--duration-seconds</c>, by the
/// game exiting, or by Ctrl+C.
/// </summary>
public static class CaptureTraceRunner
{
    /// <summary>Kind reported by the live source, as opposed to any test double.</summary>
    public const string LiveSourceKind = "machina-npcap";

    /// <summary>Printed when Npcap cannot be used, under the doctor's own explanation.</summary>
    public const string NpcapRefusal =
        "未满足抓包前提，取证未开始。请先按上面的指引安装 Npcap" +
        "（安装时勾选 \"WinPcap API-compatible Mode\"）后重试。";

    /// <summary>
    /// Printed when no game client is running. A trace has to start before the game connects, so
    /// the tester is sent to the title screen, not into the world (audit 2026-12-06, Q4-2).
    /// </summary>
    public const string GameRefusal =
        "未找到正在运行的 FINAL FANTASY XIV 客户端，取证未开始。请先启动游戏，停在标题画面（不要登录）后重试。";

    /// <summary>Printed before opening a live trace if the client's identity is not yet readable.</summary>
    public const string GameIdentityRefusal =
        "客户端路径或版本尚未确认，取证未开始。" +
        "请等待客户端初始化完成并确认安装路径可读后重试；未知版本不能用于选择 Oodle 签名或关联取证。";

    /// <summary>
    /// Printed when the client's install path does not tell its service region, or contradicts the
    /// region given on the command line. Waiting never fixes either, and this command reads no
    /// settings, so the sentence names the one thing that does (audit 2026-11-03, A2-4).
    /// </summary>
    public const string RegionRefusal =
        "无法确定这个客户端所属的区服，取证未开始：安装路径不含可识别的区服标记，或与命令行指定的区服不一致。" +
        "命令行取证不读取设置里的区服；请加上 " + CaptureTraceCli.RegionFlag +
        " CN、TC 或 GLOBAL 指明这个客户端所属的区服后重试。";

    /// <summary>
    /// Where the <c>--adapter</c> id can be read. The doctor block lists adapters by name only: their
    /// identifier is stable across reboots and identifies the machine, so it stays out of a report
    /// that gets shared (docs/privacy-boundary.md section 5).
    /// </summary>
    public const string AdapterIdSource =
        "id 是 Windows 的网卡标识，可在 PowerShell 中运行 Get-NetAdapter | Format-Table Name, InterfaceGuid 查到" +
        "（按上面网卡列表中的名称找到对应行，取 InterfaceGuid 一列）";

    /// <summary>Printed when the adapter carrying the game's traffic cannot be determined.</summary>
    public const string AdapterRefusal =
        "无法确定游戏流量所在的网卡（不做猜测），取证未开始。" +
        "请用 --adapter <id> 指定网卡后重试；" + AdapterIdSource + "。";

    /// <summary>
    /// Prefix of the refusal shown when trace would attach to an already-live TCP session.
    /// </summary>
    public const string MidstreamRefusalPrefix =
        "检测到游戏已经存在活动 TCP 连接，取证未开始。中途接入会让 Oodle 流状态不完整，" +
        "当前 trace 不能把这种结果当作有效证据。";

    /// <summary>Prefix of the warning printed when a midstream trace was explicitly allowed.</summary>
    public const string MidstreamWarningPrefix =
        "注意：游戏已有活动 TCP 连接，本次取证是中途接入。这些既有连接上的报文无法解压，" +
        "只有取证开始之后新建的连接（例如此后登录时建立的游戏连接；国服传送换区不会新建连接）才是完整证据；" +
        "汇总会按连接分别统计。";

    private static string MidstreamWarning(int preexistingConnections) =>
        MidstreamWarningPrefix + " 既有连接数: " +
        preexistingConnections.ToString(System.Globalization.CultureInfo.InvariantCulture) + "。";

    /// <summary>The prompt explaining what to type while the trace runs.</summary>
    public static readonly string MarkerPrompt = string.Join(
        Environment.NewLine,
        "抓包取证已开始。请在游戏里发生下面这些事的**当下**，在本窗口输入一个词并回车：",
        "  queued=开始排队  pop=弹出确认框  entered=进入副本  victory=通关结算  left=离开副本",
        "  阶段取证可输入 trash1 / boss1 / boss1_clear，分别标记小怪阶段、BOSS 开战与击败，编号支持 1 至 3。",
        "只接受固定的标记词（大小写不敏感）；其他输入会被忽略，避免写入自由文本。",
        "文件里不含任何报文内容、地址、角色名——只有 opcode、方向、长度与负载摘要前 12 位。",
        "按 Ctrl+C 结束取证。");

    /// <summary>Ready line for a marker-free duty phase trace.</summary>
    public const string DutyPhaseProbeNotice =
        "抓包取证已开始。已开启副本阶段探针，后台自动记录 NPC 别名及交战、击败线索。打本期间无需输入，离本后按 Ctrl+C 结束取证。";

    /// <summary>Refusal for a region or build whose combat layouts are outside this probe.</summary>
    public const string DutyPhaseProbeRefusal =
        "副本阶段探针目前只支持国服客户端 " + CaptureDutyPhaseProbe.ClientBuild + "，取证未开始。";

    /// <summary>Printed under the marker prompt when the identity probe is on.</summary>
    public static readonly string IdentityProbeNotice = string.Join(
        Environment.NewLine,
        "已开启身份探针：文件另含本机密钥摘要后的角色标识线索（12 位），仍不含角色名、标识原值或报文内容；",
        "密钥只保存在本机，摘要离开本机后无法还原。上面 5 个词这次用不到，请按下面的顺序操作，",
        "每完成一步、进入游戏十秒左右后输入对应的词并回车（在软件的「捕获诊断 › 角色识别采证」里做同样的事不用输入）：",
        "  character_a=已用角色 A 进入游戏  character_b=已换成角色 B 进入游戏  character_a_again=已换回角色 A",
        "  after_teleport=角色 A 传送之后（可选）  after_duty=角色 A 进出一次副本之后（可选）");

    /// <summary>Printed when the identity probe's local key cannot be read or created just now.</summary>
    public const string IdentityKeyRefusal =
        "身份探针的本机密钥暂时无法读取或创建，取证未开始。请稍后重试，不要删除密钥文件；详情见本机诊断日志。";

    /// <summary>Printed when the key file exists but does not hold a key this user can read.</summary>
    public const string IdentityKeyInvalidRefusal =
        "身份探针的密钥文件不是本机当前用户可用的密钥，取证未开始。它不会被自动重建，" +
        "否则以前的取证将在没有提示的情况下无法与新的比对；确认不再需要比对以前的取证后，可手动删除该文件再试。";

    /// <summary>
    /// Runs one trace. Returns 0 when a trace was written, 1 when the machine could not
    /// produce one, so a script can gate on it exactly as it gates on <c>--capture-doctor</c>.
    /// </summary>
    /// <param name="options">What to record and where.</param>
    /// <param name="services">Dependencies; the real machine when null.</param>
    public static int Run(CaptureTraceOptions options, CaptureTraceServices? services = null)
    {
        ArgumentNullException.ThrowIfNull(options);

        var svc = services ?? new CaptureTraceServices();
        // A region named on the command line serves only a path that names none; the doctor block
        // printed with a refusal sees the same answer (audit 2026-11-03, A2-4).
        if (options.Region is { } named)
            svc = svc with { Game = svc.Game.WithRegionOverride(() => (Domain.Region?)named) };
        var output = svc.Output ?? Console.Out;
        var status = svc.Status ?? Console.Error;

        var npcap = svc.Npcap.Detect();
        if (!npcap.Usable)
        {
            return Refuse(svc, output, NpcapRefusal);
        }

        var game = svc.Game.Locate();
        if (!game.Running || game.ProcessId is not int processId)
        {
            return Refuse(svc, output, GameRefusal);
        }

        var adapters = svc.Adapters.List(processId, options.AdapterId);
        var adapter = options.AdapterId is null
            ? adapters.FirstOrDefault(candidate => candidate.Recommended)
            : AdapterEnumerator.Find(adapters, options.AdapterId);
        if (adapter is null)
        {
            return Refuse(svc, output, AdapterRefusal);
        }

        // Registered in the managed root's manifest, which the next Collector start sweeps: a trace
        // stopped by closing its console window leaves no copy behind (audit 2026-10-03, OB-6).
        // One clock for the messages the source stamps and the markers the sink writes, started
        // before either (audit 2026-11-20, A2b-1).
        var traceClock = Stopwatch.StartNew();
        using var source = svc.CreateSource(
            Storage.DatabasePaths.ResolveOodleTempManifest(null), () => traceClock.Elapsed);
        var isLiveSource = string.Equals(source.Kind, LiveSourceKind, StringComparison.Ordinal);
        // A new process can be visible before the kernel's process table answers with its
        // image path (ProcessImagePath, the only source we have). Starting from
        // that partial snapshot would skip the exact-build Oodle profile and permanently
        // stamp UNKNOWN/null onto this evidence file, even when the next query is ready.
        if (isLiveSource &&
            (string.IsNullOrWhiteSpace(game.ExecutablePath) || string.IsNullOrWhiteSpace(game.GameBuild)))
        {
            return Refuse(svc, output, GameIdentityRefusal);
        }

        // A readable path that does not tell the region is permanent: waiting never fixes it, so
        // it has its own sentence (audit 2026-11-03, A2-4).
        if (isLiveSource && game.Region == Domain.Region.Unknown)
        {
            return Refuse(svc, output, RegionRefusal);
        }

        // Judged only once the client's region and build are known: a probe started while the
        // build is still unreadable is told to wait, not that its client is unsupported
        // (audit 2026-12-02, A2b-2).
        if (options.DutyPhaseProbe && !CaptureDutyPhaseProbe.Supports(game.Region, game.GameBuild))
        {
            return Refuse(svc, output, DutyPhaseProbeRefusal);
        }

        if (!CapturePathPlan.IsUsable(adapter))
        {
            return Refuse(svc, output, AdapterRefusal);
        }

        var pathPlan = CapturePathPlan.Create(adapters, adapter, automatic: options.AdapterId is null);

        // An unreadable table does not block capture, but remains unknown in the trace.
        var preexistingConnections = isLiveSource
            ? svc.CountConnections(processId, adapter, pathPlan)
            : 0;
        if (preexistingConnections > 0)
        {
            if (!options.AllowMidstream)
            {
                return Refuse(svc, output, MidstreamRefusal(preexistingConnections.Value));
            }

            // Oodle state of a connection that predates the trace is unknowable, so the
            // messages on it are recorded but flagged: every line carries a connection
            // key and the summary is broken down per connection. A connection that starts
            // after this point is complete evidence; the pre-existing ones are not, and the
            // header says so. On CN that new connection is the game connection opened at
            // login, since a zone change keeps the game connection rather than opening one
            // (docs/live-validation-guide.md sections 6.1 and 6.2). The web connections a
            // client holds at the title screen are not counted (GameTrafficConnections), so a
            // client counted here has logged in, unless a proxy on this computer carries its web
            // traffic, which the count cannot tell from an accelerator.
            output.WriteLine(MidstreamWarning(preexistingConnections.Value));
        }

        return Record(
            options, svc, output, status, npcap, game, adapter, processId, source,
            pathPlan, traceClock, preexistingConnections);
    }

    /// <summary>
    /// Prints the same report <c>--capture-doctor</c> prints, then says why no trace was
    /// taken. The wording is not copied: the doctor's own writer produces it, so the two
    /// commands can never drift apart.
    /// </summary>
    /// <param name="services">Dependencies, reused so both commands look at one machine.</param>
    /// <param name="output">Where to print.</param>
    /// <param name="reason">The refusal line.</param>
    private static int Refuse(CaptureTraceServices services, TextWriter output, string reason)
    {
        CaptureCli.Run(
            new[] { CaptureCli.Flag },
            new CaptureServices
            {
                Npcap = services.Npcap,
                Game = services.Game,
                Adapters = services.Adapters,
                Clock = services.Clock,
                Logger = services.Logger,
                CollectorVersion = services.CollectorVersion,
                EnableFollowTimer = false,
            },
            output);

        output.WriteLine();
        output.WriteLine(reason);
        output.Flush();
        return 1;
    }

    private static int Record(
        CaptureTraceOptions options,
        CaptureTraceServices services,
        TextWriter output,
        TextWriter status,
        NpcapDetection npcap,
        GameProcessDetection game,
        CaptureAdapterView adapter,
        int processId,
        ICaptureSource source,
        CapturePathPlan pathPlan,
        Stopwatch traceClock,
        int? preexistingConnections = 0)
    {
        // Before the trace file exists: a probe that cannot digest must not leave an empty trace.
        CaptureIdentityProbe? identityProbe = null;
        if (options.IdentityProbe)
        {
            try
            {
                identityProbe = new CaptureIdentityProbe(IdentityProbeKey.LoadOrCreate(
                    services.IdentityKeyPath ?? Storage.DatabasePaths.ResolveIdentityProbeKey()));
            }
            catch (Exception ex) when (ex is IOException or InvalidDataException or UnauthorizedAccessException
                                           or ArgumentException or NotSupportedException
                                           or System.Security.Cryptography.CryptographicException
                                           or PlatformNotSupportedException)
            {
                // Only InvalidDataException means "the file is there and is not a key", which is
                // the one case where deleting it is the remedy; anything else may pass on its own.
                services.Logger.WriteError("capture", "trace_identity_key_failed", ex);
                output.WriteLine(ex is InvalidDataException ? IdentityKeyInvalidRefusal : IdentityKeyRefusal);
                output.Flush();
                return 1;
            }
        }

        var path = Path.GetFullPath(options.OutputPath);
        var directory = Path.GetDirectoryName(path);
        if (!string.IsNullOrEmpty(directory))
        {
            Storage.DataRootFile.CreateDirectory(directory);
        }

        var stopwatch = traceClock;
        CaptureTraceSink sink;
        long dropped;
        string? fault;

        var file = services.TraceWriterFactory?.Invoke(path) ?? OpenTraceWriter(path);
        var closeFile = true;
        try
        {
            sink = new CaptureTraceSink(
                file, services.Clock, () => stopwatch.Elapsed, options.MaxLines, identityProbe, options.DutyPhaseProbe);
            sink.WriteHeader(new CaptureTraceHeader(
                UtcTimestamp.Truncate(services.Clock.UtcNow),
                npcap.Version,
                game.GameBuild,
                game.Region,
                SanitizedDiagnosticsReport.Fingerprint(adapter.Id),
                services.CollectorVersion,
                OodleMode.FfxivTcp,
                Synthetic: !string.Equals(source.Kind, LiveSourceKind, StringComparison.Ordinal),
                PreexistingConnections: preexistingConnections));

            (dropped, fault) = Observe(
                options, services, output, status, sink, source, game, adapter, processId, pathPlan);
        }
        catch (TraceDrainTimeoutException ex)
        {
            closeFile = false;
            // The synchronous command can return failure promptly. The outstanding callbacks
            // retain their writer until they actually finish; no summary or digest is claimed.
            _ = Task.Run(async () =>
            {
                await ex.Completion.ConfigureAwait(false);
                try { ex.Queue.Dispose(); file.Dispose(); }
                catch (Exception error) { services.Logger.WriteError("capture", "trace_deferred_close_failed", error); }
            });
            services.Logger.WriteError("capture", "trace_drain_timed_out", ex);
            output.WriteLine("取证写入未能及时停止，文件可能不完整，未生成摘要校验文件。");
            return 1;
        }
        finally { if (closeFile) file.Dispose(); }

        var digest = CaptureTraceDigest.WriteSidecar(path);
        Report(output, path, digest, sink, dropped, fault);

        // A trace that ended in a monitor fault is still written and still hashed -- what was
        // observed before the fault is evidence -- but it is not a successful run, and a
        // script that gates on the exit code must not be told otherwise.
        return fault is null ? 0 : 1;
    }

    private static TextWriter OpenTraceWriter(string path) =>
        new StreamWriter(
            Storage.DataRootFile.Open(path, FileMode.CreateNew, FileAccess.Write, FileShare.Read),
            new UTF8Encoding(encoderShouldEmitUTF8Identifier: false));

    /// <summary>
    /// Starts the source, pumps markers, prints the status line, and waits for whichever of
    /// the five stop conditions arrives first: the duration, Ctrl+C, the game exiting, a
    /// monitor fault, or a trace-writer failure.
    /// </summary>
    private static (long Dropped, string? Fault) Observe(
        CaptureTraceOptions options,
        CaptureTraceServices services,
        TextWriter output,
        TextWriter status,
        CaptureTraceSink sink,
        ICaptureSource source,
        GameProcessDetection game,
        CaptureAdapterView adapter,
        int processId,
        CapturePathPlan pathPlan)
    {
        using var stopping = new ManualResetEventSlim(false);

        // The fault is written on the capture callback thread and read here, so it lives in a
        // holder with a volatile field rather than in a captured local: a local captured by a
        // lambda cannot be declared volatile, and "the event that follows it will publish it"
        // is a guarantee about one of the two ways this loop can end, not both.
        var fault = new FaultBox();

        var observer = new TraceObserver(
            sink,
            reason =>
            {
                fault.Reason = reason;
                try { stopping.Set(); } catch (ObjectDisposedException) { }
            });

        ConsoleCancelEventHandler? cancel = null;
        if (services.InstallCancelHandler)
        {
            cancel = (_, eventArgs) =>
            {
                // A requested stop must still write the summary and the sidecar, so the
                // default kill is refused and the wait loop is released instead.
                eventArgs.Cancel = true;
                stopping.Set();
            };
            Console.CancelKeyPress += cancel;
        }

        var queue = new DecodedMessageQueue(
            sink,
            DecodedMessageQueue.DefaultCapacity,
            StopForWriterFailure);
        observer.Queue = queue;

        void StopForWriterFailure(Exception error)
        {
            fault.Reason = "写入取证文件失败，取证已停止。详情见本机诊断日志。";
            services.Logger.WriteError("capture", "trace_write_failed", error);
            try { stopping.Set(); } catch (ObjectDisposedException) { }
        }

        CaptureTraceMarkerPump? markers = null;
        try
        {
            source.Start(
                new CaptureStartOptions(
                    Guid.NewGuid().ToString("D"),
                    processId,
                    adapter.BindAddress,
                    adapter.Id,
                    OodleMode.FfxivTcp,
                    OodleLibraryPath: null,
                    GameExecutablePath: game.ExecutablePath,
                    Region: game.Region,
                    GameBuild: game.GameBuild,
                    AllowCandidateOodleSignature: true) { PathPlan = pathPlan },
                observer);

            // Do not tell the user capture has started, or accept markers, until the source
            // has actually started. In particular, an Oodle/Npcap startup refusal must not
            // leave buffered marker input looking as though it belonged to a live trace.
            output.WriteLine(options.DutyPhaseProbe ? DutyPhaseProbeNotice : MarkerPrompt);
            if (options.IdentityProbe)
            {
                output.WriteLine(IdentityProbeNotice);
            }

            output.WriteLine();
            output.Flush();

            if (!options.DutyPhaseProbe)
            {
                markers = new CaptureTraceMarkerPump(
                    services.Markers ?? Console.In,
                    sink,
                    error => services.Logger.WriteError("capture", "trace_marker_input_failed", error),
                    StopForWriterFailure);
                markers.Start();
            }
            Wait(options, services, status, sink, queue, stopping, game);
        }
        catch (Contracts.Errors.CollectorException ex)
        {
            // A source that refuses to start is reported the way a source that failed midway
            // is reported: the file still gets its summary line and its digest, because a
            // trace that recorded nothing is itself a result worth being able to cite.
            fault.Reason = ex.Message;
            services.Logger.WriteError("capture", "trace_start_failed", ex);
        }
        finally
        {
            if (cancel is not null)
            {
                Console.CancelKeyPress -= cancel;
            }

            try
            {
                source.Stop();
            }
            catch (Exception ex) when (ExceptionFilter.Recoverable(ex))
            {
                services.Logger.WriteError("capture", "trace_source_stop_failed", ex);
            }
            markers?.Dispose();
            var queueStopped = queue.Complete(services.DrainTimeout);
            var writes = markers?.WritesCompletion ?? Task.CompletedTask;
            if (!queueStopped || !writes.Wait(services.DrainTimeout))
                throw new TraceDrainTimeoutException(queue, Task.WhenAll(queue.Completion, writes));
            queue.Dispose();
        }

        sink.WriteSummary(queue.LostCount);
        return (queue.LostCount, fault.Reason);
    }

    private sealed class TraceDrainTimeoutException(DecodedMessageQueue queue, Task completion)
        : TimeoutException("Trace callbacks have not stopped.")
    {
        internal DecodedMessageQueue Queue { get; } = queue;
        internal Task Completion { get; } = completion;
    }

    private static void Wait(
        CaptureTraceOptions options,
        CaptureTraceServices services,
        TextWriter status,
        CaptureTraceSink sink,
        DecodedMessageQueue queue,
        ManualResetEventSlim stopping,
        GameProcessDetection game)
    {
        // A failed listing cannot tell, so it neither ends the trace nor goes unrecorded: only a
        // listing that answers without this client does the former (audit 2026-10-03, CS1-X1).
        var listingLog = new ProcessListingLog(services.Logger, "capture");
        var locator = services.Game.WithListingObserver(listingLog.Observe);
        var deadline = options.DurationSeconds > 0
            ? TimeSpan.FromSeconds(options.DurationSeconds)
            : (TimeSpan?)null;
        var elapsed = Stopwatch.StartNew();
        var lastStatus = TimeSpan.Zero;

        while (!stopping.IsSet)
        {
            if (deadline is { } limit && elapsed.Elapsed >= limit)
            {
                return;
            }

            var slice = TimeSpan.FromMilliseconds(200);
            if (deadline is { } remaining && remaining - elapsed.Elapsed < slice)
            {
                slice = remaining - elapsed.Elapsed;
            }

            if (slice > TimeSpan.Zero && stopping.Wait(slice))
            {
                return;
            }

            if (elapsed.Elapsed - lastStatus < services.StatusInterval)
            {
                continue;
            }

            lastStatus = elapsed.Elapsed;
            WriteStatus(status, sink, queue, elapsed.Elapsed);
            if (game.ProcessId is int processId && !locator.IsRunning(processId, game.StartedAtUtc))
            {
                status.WriteLine("游戏进程已退出，取证结束。");
                status.Flush();
                return;
            }
        }
    }

    private static void WriteStatus(
        TextWriter status, CaptureTraceSink sink, DecodedMessageQueue queue, TimeSpan elapsed)
    {
        var seconds = Math.Max(elapsed.TotalSeconds, 0.001);
        status.WriteLine(string.Create(
            CultureInfo.InvariantCulture,
            $"[{elapsed.TotalSeconds:F0}s] 消息 {sink.MessageCount}（{sink.MessageCount / seconds:F1}/s） " +
            $"已写入 {sink.WrittenCount} 解码错误 {sink.DecodeErrorCount} 丢弃 {queue.LostCount} " +
            $"标记 {sink.MarkerCount}"));
        status.Flush();
    }

    private static void Report(
        TextWriter output,
        string path,
        string digest,
        CaptureTraceSink sink,
        long dropped,
        string? fault)
    {
        output.WriteLine();
        output.WriteLine("取证已结束。");
        output.WriteLine("  文件:       " + path);
        output.WriteLine("  sha256:     " + digest);
        output.WriteLine("  sha256 文件: " + path + CaptureTraceDigest.SidecarExtension);
        output.WriteLine(string.Create(
            CultureInfo.InvariantCulture,
            $"  消息 {sink.MessageCount}（已写入 {sink.WrittenCount}） 标记 {sink.MarkerCount} " +
            $"解码错误 {sink.DecodeErrorCount} 丢弃 {dropped}"));

        if (sink.Truncated)
        {
            // Raising the cap is advice only while there is room under what --trace-report reads.
            var advice = sink.MaxLines < sink.MaximumLines
                ? string.Create(
                    CultureInfo.InvariantCulture,
                    $"需要更长的取证可将 --max-lines 提高到最多 {sink.MaximumLines}，或分多次记录。")
                : "需要更长的取证请分多次记录。";
            output.WriteLine(string.Create(
                CultureInfo.InvariantCulture,
                $"  ⚠ 已达到行数上限 {sink.MaxLines}，后续消息只计数不写入。{advice}"));
        }

        if (fault is not null)
        {
            output.WriteLine("  ⚠ 抓包中断：" + fault);
        }

        output.WriteLine();
        output.WriteLine("下一步：MentorRecorder.Collector --trace-report \"" + path + "\"");
        output.WriteLine(
            "提醒：本文件里的 opcode 只是**候选**。按 docs/protocol-profile-format.md §5，" +
            "在另一次独立会话复现之前，任何数字都不得写进协议档案。");
        output.Flush();
    }

    /// <summary>
    /// The midstream refusal. The web connections a client holds at the title screen are not
    /// counted, so a refused client has normally logged in already: it is sent back to the title
    /// screen. Only a proxy on this computer that carries the client's web traffic can still be
    /// counted there, and that case keeps <c>--allow-midstream</c> (audit 2026-12-06, A2b-3).
    /// </summary>
    private static string MidstreamRefusal(int connectionCount) =>
        $"{MidstreamRefusalPrefix} 当前连接数: {connectionCount.ToString(CultureInfo.InvariantCulture)}" +
        "（网页连接不计入），通常说明游戏已经登录。" +
        "请先登出到标题画面（不用关闭游戏），再重新运行 --capture-trace，然后登录：登录时建立的游戏连接会从建立起完整记录。" +
        "如果停在标题画面仍被拒绝（例如这台电脑上的代理软件接管了游戏的网页连接），请在标题画面加上 --allow-midstream 重新运行" +
        "（需要指定网卡时再加 --adapter <id>；" + AdapterIdSource + "）。";

    /// <summary>Carries a fault reason across threads.</summary>
    private sealed class FaultBox
    {
        public volatile string? Reason;
    }

    /// <summary>
    /// Feeds decoded messages into the bounded queue and counts what could not be framed.
    ///
    /// Every method runs on the capture callback thread, so none of them may block: the queue
    /// offer is non-blocking by construction and a fault only sets an event.
    /// </summary>
    private sealed class TraceObserver(CaptureTraceSink sink, Action<string> onFault) : ICaptureSourceObserver
    {
        public DecodedMessageQueue? Queue { get; set; }

        public void OnMessage(DecodedMessage message) => Queue?.Offer(message);

        public void OnDecodeError() => sink.CountDecodeError();

        public void OnFault(string reason, Exception? error) => onFault(reason);
    }
}

/// <summary>
/// The game's connections over a capture plan: a count, or none -- with
/// <paramref name="Unanswerable"/> true when the tables cannot give one (an IPv6 connection, a
/// truncated system table) rather than a query that failed.
/// </summary>
/// <param name="Count">Distinct game connections on the plan's paths, or null when unknown.</param>
/// <param name="Unanswerable">True when waiting will not make the count known.</param>
internal readonly record struct GameConnectionCount(int? Count, bool Unanswerable)
{
    internal static GameConnectionCount Failed => new(null, false);
    internal static GameConnectionCount NoAnswer => new(null, true);
}

internal static class GameTcpConnectionProbe
{
    /// <summary>
    /// Counts each complete game tuple once even when several devices observe its address. Web
    /// connections to other hosts and connections a server inside the game accepted are not the
    /// game's and are not counted here
    /// (<see cref="GameTrafficConnections"/>, 2026-12-06): at the title screen they made a capture
    /// that started before login look like one that joined mid-game. The legacy single-address
    /// count (<see cref="TryCount"/>) knows no listening ports, so a connection accepted on a
    /// listener bound to no address still counts there; production always counts over a plan.
    /// IPv6 is not captured yet: when the IPv4 count over the plan is zero, any IPv6 connection,
    /// or an incomplete family query, leaves cold-start eligibility unknown instead of claiming a
    /// safe zero. A positive IPv4 count is exact whatever IPv6 holds (re-review 2026-11-03, RV1-6).
    /// </summary>
    public static int? TryCountPaths(int processId, CapturePathPlan plan) =>
        TryCountPaths(processId, plan, SystemProcessConnectionTable.Instance);

    internal static int? TryCountPaths(int processId, CapturePathPlan plan,
        IProcessNetworkConnectionProvider provider) => ProbePaths(processId, plan, provider).Count;

    /// <summary>
    /// Like <see cref="TryCountPaths(int, CapturePathPlan)"/>, and when there is no count, also
    /// whether the tables simply cannot give one -- the game holds an IPv6 connection, which is
    /// never captured, or a system table is too large to read whole -- rather than a query that
    /// failed and may succeed on the next try (audit 2026-11-03, A2-3).
    /// </summary>
    internal static GameConnectionCount ProbePaths(int processId, CapturePathPlan plan,
        IProcessNetworkConnectionProvider provider)
    {
        ArgumentNullException.ThrowIfNull(plan);
        ArgumentNullException.ThrowIfNull(provider);
        if (processId <= 0 || plan.Bindings.Count == 0) return GameConnectionCount.Failed;
        try
        {
            var tables = provider.Read(processId);
            if (tables.IPv4.Status == NetworkQueryStatus.Truncated) return GameConnectionCount.NoAnswer;
            if (tables.IPv4.Status != NetworkQueryStatus.Success) return GameConnectionCount.Failed;
            var addresses = plan.Bindings.SelectMany(binding => binding.LocalAddresses)
                .Where(CapturePathPlan.IsUsableAddress).ToHashSet();
            var loopback = plan.Bindings.Any(binding => binding.IsLoopback &&
                CapturePathPlan.IsCanonicalLoopback(binding.AdapterId));
            var listening = GameTrafficConnections.ListeningPorts(tables);
            var count = tables.IPv4.Connections.Where(connection =>
                    GameTrafficConnections.IsGameTraffic(connection, listening) &&
                    (addresses.Contains(connection.LocalAddress) ||
                        (loopback && connection.LocalAddress.AddressFamily == AddressFamily.InterNetwork &&
                            IPAddress.IsLoopback(connection.LocalAddress))))
                .Distinct().Count();
            // IPv4 connections on the plan already decide it: the game is connected.
            if (count > 0) return new(count, false);
            if (tables.IPv6.Status == NetworkQueryStatus.Truncated ||
                (tables.IPv6.Status == NetworkQueryStatus.Success &&
                    tables.IPv6.Connections.Any(connection => GameTrafficConnections.IsGameTraffic(connection, listening))))
                return GameConnectionCount.NoAnswer;
            // An IPv6 table that cannot be read leaves the count unknown, as a truncated one does:
            // IPv6 is never captured, so waiting for that table to recover gains nothing, and a
            // machine where it never does would wait out the whole session holding the capture
            // (audit 2026-11-10, A2-1). Only an unreadable IPv4 table is worth waiting for.
            return tables.IPv6.Status == NetworkQueryStatus.Success ? new(0, false) : GameConnectionCount.NoAnswer;
        }
        catch (Exception error) when (ExceptionFilter.Recoverable(error))
        {
            return GameConnectionCount.Failed;
        }
    }

    public static int? TryCount(int processId, IPAddress? localAddress)
    {
        if (processId <= 0 || !IsUsableLocalAddress(localAddress))
        {
            return null;
        }

        try
        {
            var info = new ProcessTCPInfo { ProcessID = (uint)processId };
            var connections = new List<TCPConnection>();
            info.UpdateTCPIPConnections(connections);
            return CountOnLocalAddress(connections, localAddress!);
        }
        catch (Exception ex) when (ExceptionFilter.Recoverable(ex))
        {
            return null;
        }
    }

    internal static int CountOnLocalAddress(
        IEnumerable<TCPConnection> connections,
        IPAddress localAddress)
    {
        ArgumentNullException.ThrowIfNull(connections);
        ArgumentNullException.ThrowIfNull(localAddress);

        return GameTrafficConnections.Only(connections.ToArray(), Array.Empty<ushort>())
            .Count(connection => new IPAddress(connection.LocalIP).Equals(localAddress));
    }

    internal static bool IsUsableLocalAddress(IPAddress? localAddress) =>
        localAddress is { AddressFamily: AddressFamily.InterNetwork } &&
        !localAddress.Equals(IPAddress.Any) &&
        !localAddress.Equals(IPAddress.None);
}

/// <summary>
/// Reads user markers from a reader and hands them to the sink.
///
/// Standard input is read on its own background thread because a console read blocks until
/// the user presses Enter, and the capture must not pause while it waits. The thread is a
/// background thread so a blocked read can never keep the process alive after the trace has
/// finished -- there is no portable way to interrupt a pending console read, and abandoning
/// one is harmless when the writer it feeds has already written its summary.
/// </summary>
public sealed class CaptureTraceMarkerPump : IDisposable
{
    private readonly TextReader _reader;
    private readonly CaptureTraceSink _sink;
    private readonly Action<Exception>? _onInputError;
    private readonly Action<Exception>? _onSinkError;
    private readonly Thread _thread;
    private volatile bool _stopped;
    private readonly object _writeGate = new();
    private readonly TaskCompletionSource _writesComplete = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private int _activeWrites;

    /// <summary>After disposal, completes when the last permitted marker write has returned.</summary>
    public Task WritesCompletion => _writesComplete.Task;

    /// <summary>Creates a pump; nothing is read until <see cref="Start"/> is called.</summary>
    /// <param name="reader">Source of marker lines.</param>
    /// <param name="sink">Sink the markers are written to.</param>
    /// <param name="onError">Optional diagnostic callback when the input reader fails.</param>
    /// <param name="onSinkError">Callback when writing a marker fails; capture should stop.</param>
    public CaptureTraceMarkerPump(
        TextReader reader,
        CaptureTraceSink sink,
        Action<Exception>? onError = null,
        Action<Exception>? onSinkError = null)
    {
        ArgumentNullException.ThrowIfNull(reader);
        ArgumentNullException.ThrowIfNull(sink);

        _reader = reader;
        _sink = sink;
        _onInputError = onError;
        _onSinkError = onSinkError;
        _thread = new Thread(() =>
            PumpAll(_reader, _sink, () => _stopped, _onInputError, _onSinkError, WriteIfActive))
        {
            IsBackground = true,
            Name = "mentor-recorder-trace-markers",
        };
    }

    /// <summary>Starts reading.</summary>
    public void Start() => _thread.Start();

    /// <summary>
    /// Reads every line and writes each allowed marker. Synchronous, so a test can drive it
    /// without a thread.
    /// </summary>
    /// <param name="reader">Source of marker lines.</param>
    /// <param name="sink">Sink the markers are written to.</param>
    /// <param name="stopped">Consulted between lines; true ends the pump.</param>
    /// <param name="onError">Optional callback for input failures; they do not stop capture.</param>
    /// <param name="onSinkError">Callback for output failures; the owner should stop capture.</param>
    public static void PumpAll(
        TextReader reader,
        CaptureTraceSink sink,
        Func<bool>? stopped = null,
        Action<Exception>? onError = null,
        Action<Exception>? onSinkError = null,
        Func<string, bool>? writeMarker = null)
    {
        ArgumentNullException.ThrowIfNull(reader);
        ArgumentNullException.ThrowIfNull(sink);

        while (true)
        {
            string? line;
            try
            {
                if (stopped?.Invoke() == true)
                {
                    return;
                }

                line = reader.ReadLine();
            }
            catch (Exception ex) when (ExceptionFilter.Recoverable(ex))
            {
                Notify(onError, ex);
                return;
            }

            if (line is null)
            {
                return;
            }

            try
            {
                if (stopped?.Invoke() == true) return;
                if (writeMarker is null) sink.WriteMarker(line);
                else if (!writeMarker(line)) return;
            }
            catch (Exception ex) when (ExceptionFilter.Recoverable(ex))
            {
                Notify(onSinkError, ex);
                return;
            }
        }
    }

    private static void Notify(Action<Exception>? callback, Exception error)
    {
        try
        {
            callback?.Invoke(error);
        }
        catch (Exception callbackError)
            when (ExceptionFilter.Recoverable(callbackError))
        {
            // Diagnostics and stop callbacks are best-effort; this background thread must end.
        }
    }

    /// <summary>
    /// Writes one marker unless the pump has been disposed, and completes
    /// <see cref="WritesCompletion"/> when the last permitted write returns.
    /// </summary>
    private bool WriteIfActive(string marker)
    {
        lock (_writeGate)
        {
            if (_stopped) return false;
            _activeWrites++;
        }
        try { _sink.WriteMarker(marker); return true; }
        finally
        {
            lock (_writeGate)
                if (--_activeWrites == 0 && _stopped) _writesComplete.TrySetResult();
        }
    }

    public void Dispose()
    {
        lock (_writeGate)
        {
            _stopped = true;
            if (_activeWrites == 0) _writesComplete.TrySetResult();
        }
    }
}
