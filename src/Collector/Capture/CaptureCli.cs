using System.Globalization;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Time;

namespace MentorRecorder.Collector.Capture;

/// <summary>
/// The <c>--capture-doctor</c> mode: report what this machine offers the capture layer, and
/// change nothing. The live-validation guide has testers run it before any capture is
/// attempted. Detection only: it never starts a capture, opens a device, touches the game
/// process or writes to the database.
/// </summary>
public static class CaptureCli
{
    /// <summary>Command-line flag that selects this mode.</summary>
    public const string Flag = "--capture-doctor";

    /// <summary>Flag that switches the output to the sanitized JSON report.</summary>
    public const string JsonFlag = "--json";

    /// <summary>
    /// What the doctor - and the doctor report <c>--capture-trace</c> prints when it refuses - says under
    /// 协议档案. Neither command loads a protocol profile: both only detect. The no-profile default
    /// (<see cref="NoProfileStatusProvider"/>) says nothing will be recorded, which on a machine whose
    /// installed software records normally is false and alarming; a service with no usable profile
    /// reports its own status, and that wording is not changed here.
    /// </summary>
    public const string ProfileNotLoadedMessage =
        "命令行的 --capture-doctor 与 --capture-trace 不加载协议档案，所以这里显示 NONE，并不表示本软件没有可用的档案；" +
        "本软件实际使用的协议档案及其状态见软件的“捕获诊断”页。";

    /// <summary>True when the arguments select this mode.</summary>
    /// <param name="args">Raw command line.</param>
    public static bool Matches(string[] args) =>
        args is not null && Array.Exists(args, arg => string.Equals(arg, Flag, StringComparison.Ordinal));

    /// <summary>
    /// Runs the diagnostics and prints them. Returns 0 when capture could start on this
    /// machine, and 1 when it could not, so a script can gate on it.
    /// </summary>
    /// <param name="args">Raw command line; <c>--json</c> selects the sanitized report.</param>
    /// <param name="services">Dependencies; the real machine when null.</param>
    /// <param name="output">Where to print; standard output when null.</param>
    public static int Run(string[] args, CaptureServices? services = null, TextWriter? output = null)
    {
        ArgumentNullException.ThrowIfNull(args);

        var writer = output ?? Console.Out;
        var json = Array.Exists(args, arg => string.Equals(arg, JsonFlag, StringComparison.Ordinal));

        var effective = (services ?? new CaptureServices()) with { EnableFollowTimer = false };
        if (effective.Profile is NoProfileStatusProvider)
        {
            // Only the default is replaced: a provider the caller supplied is reported as it stands.
            effective = effective with { Profile = NotLoadedProfileStatus.Instance };
        }

        using var controller = new CaptureController(effective);

        var snapshot = controller.Snapshot();
        var adapters = controller.RescanAdapters();
        var temporary = InspectTempCopies(services);

        if (json)
        {
            var report = SanitizedDiagnosticsReport.Build(
                snapshot, Program.Version, SystemClock.Instance.UtcNow);
            report["adapter_count"] = adapters.Count;
            report["oodle_temp_copies"] = new JsonObject
            {
                ["registered_present"] = temporary.Present,
                ["registered_bytes"] = temporary.Bytes,
                ["registered_missing"] = temporary.Missing,
            };
            writer.WriteLine(report.ToJsonString(Ipc.Wire.JsonOptions));
        }
        else
        {
            // The command's own sentence, which is not one the service ever sends (ProfileNotLoadedMessage).
            var profileMessage = effective.Profile is NotLoadedProfileStatus
                ? ProfileNotLoadedMessage
                : snapshot.Profile.Message?.Chinese;
            WriteHuman(writer, snapshot, adapters, temporary, profileMessage);
        }

        return snapshot.Npcap.Usable && snapshot.Game.Running ? 0 : 1;
    }

    /// <summary>
    /// Reads the manifest of temporary game-executable copies this software owns.
    ///
    /// docs/privacy-boundary.md invites the user to check that the temp directory is clean. The
    /// manifest holds only what this software created, and it is read instead of enumerating the
    /// directory: a doctor that listed TEMP would inspect files that are none of its business
    /// (review finding H-2).
    /// </summary>
    /// <param name="services">Capture dependencies; the manifest path may be overridden here.</param>
    private static OodleTempManifestReading InspectTempCopies(CaptureServices? services)
    {
        var manifest = services?.OodleTempManifestPath
            ?? Storage.DatabasePaths.ResolveOodleTempManifest(null);
        try
        {
            return OodleTempCopyCleaner.InspectManifest(manifest);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            return OodleTempManifestReading.Empty;
        }
    }

    private static void WriteHuman(
        TextWriter writer,
        CaptureDiagnosticsSnapshot snapshot,
        IReadOnlyList<CaptureAdapterView> adapters,
        OodleTempManifestReading temporary,
        string? profileMessage)
    {
        writer.WriteLine("抓包自检 / capture doctor");
        writer.WriteLine("  LIVE_CAPTURE_STATUS: " + CaptureDiagnosticsSnapshot.LiveCaptureStatus);
        writer.WriteLine("  monitor_type:        " + CaptureDiagnosticsSnapshot.MonitorType);
        writer.WriteLine("  injected_hook:       " + CaptureDiagnosticsSnapshot.InjectedHookEnabled);
        writer.WriteLine("  oodle_mode:          " + snapshot.Oodle);
        writer.WriteLine("  读取游戏可执行文件:  " + (snapshot.ReadsGameExecutable ? "是" : "否"));
        writer.WriteLine();

        writer.WriteLine("Npcap");
        writer.WriteLine("  status:              " + snapshot.Npcap.StatusToken);
        writer.WriteLine("  version:             " + (snapshot.Npcap.Version ?? "<未知>"));
        writer.WriteLine("  winpcap_compatible:  " + snapshot.Npcap.WinPcapCompatible);
        writer.WriteLine("  admin_only:          " + snapshot.Npcap.AdminOnly);
        writer.WriteLine("  已提权:              " + snapshot.Npcap.Elevated);
        if (!snapshot.Npcap.Usable)
        {
            writer.WriteLine("  → " + snapshot.Npcap.Guidance.Chinese);
        }

        writer.WriteLine();
        writer.WriteLine("游戏进程");
        writer.WriteLine("  running:             " + snapshot.Game.Running);
        writer.WriteLine("  process_id:          " + Text(snapshot.Game.ProcessId));
        writer.WriteLine("  region:              " + EnumWire<Region>.Format(snapshot.Game.Region));
        writer.WriteLine("  game_build:          " + (snapshot.Game.GameBuild ?? "<未知>"));
        writer.WriteLine("  实例数:              " + snapshot.Game.InstanceCount);
        foreach (var warning in snapshot.Game.Warnings)
        {
            writer.WriteLine("  → " + warning.Chinese);
        }

        writer.WriteLine();
        writer.WriteLine($"网卡（{adapters.Count}）");
        foreach (var adapter in adapters)
        {
            // Addresses are already masked to a /24; the doctor never prints a full address.
            // 游戏流量 is CarriesGameTraffic: any connection of the game process, the web connections
            // it holds at the title screen included, so True there is normal. Whether a trace is
            // refused as joining mid-game is decided on game traffic alone (GameTrafficConnections).
            var addresses = adapter.MaskedIPv4.Count == 0
                ? "<无 IPv4>"
                : string.Join(", ", adapter.MaskedIPv4);
            writer.WriteLine(
                $"  [{(adapter.Recommended ? "*" : " ")}] {adapter.FriendlyName} " +
                $"up={adapter.IsUp} loopback={adapter.IsLoopback} 游戏流量={adapter.CarriesGameTraffic} {addresses}");
        }

        writer.WriteLine();
        writer.WriteLine("协议档案");
        writer.WriteLine("  status:              " + EnumWire<ProfileStatus>.Format(snapshot.Profile.Status));
        if (profileMessage is { } message)
        {
            writer.WriteLine("  → " + message);
        }

        writer.WriteLine();
        writer.WriteLine("游戏程序临时副本（本软件登记过的文件）");
        writer.WriteLine("  尚未删除:            " + temporary.Present.ToString(CultureInfo.InvariantCulture));
        writer.WriteLine("  占用字节:            " + temporary.Bytes.ToString(CultureInfo.InvariantCulture));
        writer.WriteLine("  登记但已不存在:      " + temporary.Missing.ToString(CultureInfo.InvariantCulture));
        if (temporary.Present > 0)
        {
            writer.WriteLine("  → 这些副本会在下次启动采集服务时自动删除。");
        }
    }

    private static string Text(int? value) =>
        value?.ToString(CultureInfo.InvariantCulture) ?? "<无>";

    /// <summary>The profile status of a command that loads none (<see cref="ProfileNotLoadedMessage"/>).</summary>
    private sealed class NotLoadedProfileStatus : IProfileStatusProvider
    {
        public static NotLoadedProfileStatus Instance { get; } = new();

        public ProfileStatusSnapshot Current { get; } = new(
            ProfileStatus.None, null, Region.Unknown, null, null, null, null);
    }
}
