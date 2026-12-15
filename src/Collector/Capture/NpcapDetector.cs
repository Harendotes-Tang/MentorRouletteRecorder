using System.Diagnostics;
using System.Runtime.Versioning;
using System.Security.Principal;
using Microsoft.Win32;
using MentorRecorder.Collector.Contracts.Texts;

namespace MentorRecorder.Collector.Capture;

/// <summary>Outcome of looking for a usable Npcap installation.</summary>
public enum NpcapStatus
{
    /// <summary>Installed, WinPcap-compatible, and usable by this process.</summary>
    Ready,

    /// <summary>Nothing found: no registry key and no library on disk.</summary>
    NotInstalled,

    /// <summary>Installed, but not in WinPcap API-compatible mode, which is the mode we need.</summary>
    NotWinPcapCompatible,

    /// <summary>Installed and restricted to administrators, and this process is not elevated.</summary>
    AdminOnly,

    /// <summary>Registered but its libraries are missing or unreadable.</summary>
    LoadFailed,
}

/// <summary>
/// What <see cref="NpcapDetector"/> found. Nothing here is ever used to download or install
/// anything: this software detects Npcap and explains how to install it, and does no more
/// (docs/privacy-boundary.md section 2, item 14).
/// </summary>
/// <param name="Status">Overall verdict.</param>
/// <param name="Version">Version string, when it could be read.</param>
/// <param name="WinPcapCompatible">True when the WinPcap API-compatible mode is installed.</param>
/// <param name="AdminOnly">True when the driver is restricted to administrators.</param>
/// <param name="Elevated">True when this process runs elevated.</param>
/// <param name="Guidance">User-facing explanation, a catalogue text.</param>
public sealed record NpcapDetection(
    NpcapStatus Status,
    string? Version,
    bool WinPcapCompatible,
    bool AdminOnly,
    bool Elevated,
    UserText Guidance)
{
    /// <summary>True when something recognisable as Npcap is present, usable or not.</summary>
    public bool Installed => Status != NpcapStatus.NotInstalled;

    /// <summary>True when capture may be attempted.</summary>
    public bool Usable => Status == NpcapStatus.Ready;

    /// <summary>
    /// The wire token for <see cref="Status"/>, spelled as docs/capture-diagnostics.md lists
    /// it. Written out rather than derived from the identifier because a mechanical
    /// conversion would render <c>NotWinPcapCompatible</c> as <c>NOT_WIN_PCAP_COMPATIBLE</c>.
    /// </summary>
    public string StatusToken => Status switch
    {
        NpcapStatus.Ready => "READY",
        NpcapStatus.NotInstalled => "NOT_INSTALLED",
        NpcapStatus.NotWinPcapCompatible => "NOT_WINPCAP_COMPATIBLE",
        NpcapStatus.AdminOnly => "NPCAP_ADMIN_ONLY",
        _ => "LOAD_FAILED",
    };
}

/// <summary>
/// The filesystem, registry and token facts <see cref="NpcapDetector"/> needs. Abstracted so
/// every verdict can be reproduced in a unit test on a machine that has no Npcap.
/// </summary>
public interface INpcapEnvironment
{
    /// <summary>Value of <c>%SystemRoot%</c>.</summary>
    string SystemRoot { get; }

    /// <summary>True when the current process runs with an elevated token.</summary>
    bool IsElevated { get; }

    /// <summary>True when a file exists.</summary>
    /// <param name="path">Absolute file path.</param>
    bool FileExists(string path);

    /// <summary>File version of a file, or null when it cannot be read.</summary>
    /// <param name="path">Absolute file path.</param>
    string? FileVersion(string path);

    /// <summary>True when an HKLM subkey exists.</summary>
    /// <param name="subKey">Subkey path below HKEY_LOCAL_MACHINE.</param>
    bool RegistryKeyExists(string subKey);

    /// <summary>Reads an HKLM value, or null when absent or unreadable.</summary>
    /// <param name="subKey">Subkey path below HKEY_LOCAL_MACHINE.</param>
    /// <param name="valueName">Value name.</param>
    object? RegistryValue(string subKey, string valueName);
}

/// <summary>
/// Detects Npcap: is it installed, which version, is the WinPcap-compatible mode present,
/// and is the driver restricted to administrators.
///
/// **Detection only.** This class never downloads, never installs, never starts a service and
/// never touches the driver. When Npcap is absent the answer is guidance naming the download
/// site and the install option to tick; nothing else happens
/// (docs/capture-diagnostics.md section 2).
/// </summary>
public sealed class NpcapDetector
{
    /// <summary>Primary registry key of an Npcap installation.</summary>
    public const string RegistryKey = @"SOFTWARE\Npcap";

    /// <summary>32-bit view of the same key, present on some installations.</summary>
    public const string RegistryKeyWow = @"SOFTWARE\WOW6432Node\Npcap";

    /// <summary>Registry value that records whether the WinPcap-compatible mode was installed.</summary>
    public const string WinPcapCompatibleValue = "WinPcapCompatible";

    /// <summary>Registry value that records whether the driver is restricted to administrators.</summary>
    public const string AdminOnlyValue = "AdminOnly";

    /// <summary>Guidance shown when nothing was found.</summary>
    public static UserText NotInstalledGuidance => CollectorTexts.CaptureNpcapNotInstalled();

    private readonly INpcapEnvironment _environment;

    /// <summary>Creates a detector over an environment.</summary>
    /// <param name="environment">Facts source; the real machine when null.</param>
    public NpcapDetector(INpcapEnvironment? environment = null) =>
        _environment = environment ?? WindowsNpcapEnvironment.Instance;

    /// <summary>Path of <c>wpcap.dll</c> inside the Npcap install folder.</summary>
    public string WpcapPath => Path.Combine(_environment.SystemRoot, "System32", "Npcap", "wpcap.dll");

    /// <summary>Path of <c>Packet.dll</c> inside the Npcap install folder.</summary>
    public string PacketPath => Path.Combine(_environment.SystemRoot, "System32", "Npcap", "Packet.dll");

    /// <summary>Path where the WinPcap-compatible mode places <c>wpcap.dll</c>.</summary>
    public string WinPcapCompatiblePath => Path.Combine(_environment.SystemRoot, "System32", "wpcap.dll");

    /// <summary>Runs the whole detection and returns a verdict with guidance.</summary>
    public NpcapDetection Detect()
    {
        var elevated = SafeElevated();
        var keyPresent = _environment.RegistryKeyExists(RegistryKey)
            || _environment.RegistryKeyExists(RegistryKeyWow);
        var wpcap = _environment.FileExists(WpcapPath);
        var packet = _environment.FileExists(PacketPath);

        if (!keyPresent && !wpcap && !packet)
        {
            return new NpcapDetection(
                NpcapStatus.NotInstalled, null, false, false, elevated, NotInstalledGuidance);
        }

        var version = ReadVersion();
        var adminOnly = ReadFlag(AdminOnlyValue);

        // Registered but the libraries are gone: a partially removed or broken installation.
        // Saying NOT_INSTALLED here would send the user to reinstall without explaining why
        // their existing installation does not work.
        if (!wpcap || !packet)
        {
            return new NpcapDetection(
                NpcapStatus.LoadFailed,
                version,
                false,
                adminOnly,
                elevated,
                CollectorTexts.CaptureNpcapLoadFailed());
        }

        var compatible = DetectWinPcapCompatible();
        if (!compatible)
        {
            return new NpcapDetection(
                NpcapStatus.NotWinPcapCompatible,
                version,
                false,
                adminOnly,
                elevated,
                CollectorTexts.CaptureNpcapNotWinpcapCompatible());
        }

        if (adminOnly && !elevated)
        {
            return new NpcapDetection(
                NpcapStatus.AdminOnly,
                version,
                true,
                true,
                false,
                CollectorTexts.CaptureNpcapAdminOnly());
        }

        return new NpcapDetection(
            NpcapStatus.Ready,
            version,
            true,
            adminOnly,
            elevated,
            CollectorTexts.CaptureNpcapReady());
    }

    /// <summary>
    /// Npcap's own version. <c>Packet.dll</c> is Npcap's library and carries it (product name
    /// "Npcap", 1.88 on a machine checked on 2026-10-03); <c>wpcap.dll</c> is Npcap's build of
    /// libpcap and carries libpcap's (1.10.6 on that same machine), which was reported as Npcap's
    /// (audit 2026-10-03, OB-8). The installer's registry value comes next where one exists, and
    /// libpcap's number last, labelled as what it is.
    /// </summary>
    private string? ReadVersion()
    {
        if (_environment.FileVersion(PacketPath) is { } npcap)
        {
            return npcap;
        }

        if (ReadRegistryString("Version") is { } registered)
        {
            return registered;
        }

        return _environment.FileVersion(WpcapPath) is { } libpcap ? "libpcap " + libpcap : null;
    }

    private bool DetectWinPcapCompatible()
    {
        // The registry flag is the installer's own record of the choice. When it is absent
        // (older builds did not write it) fall back to the observable consequence of the
        // option: the compatibility shim placed directly in System32.
        if (ReadRawFlag(WinPcapCompatibleValue) is { } declared)
        {
            return declared;
        }

        return _environment.FileExists(WinPcapCompatiblePath);
    }

    private bool ReadFlag(string valueName) => ReadRawFlag(valueName) ?? false;

    private bool? ReadRawFlag(string valueName)
    {
        foreach (var key in new[] { RegistryKey, RegistryKeyWow })
        {
            switch (_environment.RegistryValue(key, valueName))
            {
                case int number:
                    return number != 0;
                case long number:
                    return number != 0;
                case bool flag:
                    return flag;
                case string text when int.TryParse(text, out var parsed):
                    return parsed != 0;
            }
        }

        return null;
    }

    private string? ReadRegistryString(string valueName)
    {
        foreach (var key in new[] { RegistryKey, RegistryKeyWow })
        {
            if (_environment.RegistryValue(key, valueName) is string text && !string.IsNullOrWhiteSpace(text))
            {
                return text.Trim();
            }
        }

        return null;
    }

    private bool SafeElevated()
    {
        try
        {
            return _environment.IsElevated;
        }
        catch (Exception ex) when (ex is UnauthorizedAccessException or InvalidOperationException)
        {
            return false;
        }
    }
}

/// <summary>The real machine: file existence, file versions, HKLM values and the process token.</summary>
[SupportedOSPlatform("windows")]
public sealed class WindowsNpcapEnvironment : INpcapEnvironment
{
    /// <summary>Shared instance.</summary>
    public static WindowsNpcapEnvironment Instance { get; } = new();

    /// <inheritdoc />
    public string SystemRoot =>
        Environment.GetEnvironmentVariable("SystemRoot")
        ?? Environment.GetFolderPath(Environment.SpecialFolder.Windows);

    /// <inheritdoc />
    public bool IsElevated
    {
        get
        {
            try
            {
                using var identity = WindowsIdentity.GetCurrent();
                return new WindowsPrincipal(identity).IsInRole(WindowsBuiltInRole.Administrator);
            }
            catch (Exception ex) when (ex is UnauthorizedAccessException or System.Security.SecurityException)
            {
                // A token that cannot be read reads as not elevated. This process reads its own token, which it
                // may always query, so this does not happen in practice; were it to, the cost here is a sentence
                // about Npcap's administrator-only mode that does not apply. The elevated-run gate (ElevatedOodleGate)
                // relies on this too: an elevated process that could not tell would skip that gate, so the answer
                // must stay this direct read of the process's own token and never a guess from anything else.
                return false;
            }
        }
    }

    /// <inheritdoc />
    public bool FileExists(string path)
    {
        try
        {
            return File.Exists(path);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException)
        {
            return false;
        }
    }

    /// <inheritdoc />
    public string? FileVersion(string path)
    {
        try
        {
            if (!File.Exists(path))
            {
                return null;
            }

            var info = FileVersionInfo.GetVersionInfo(path);
            var version = info.FileVersion ?? info.ProductVersion;
            return string.IsNullOrWhiteSpace(version) ? null : version.Trim();
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException)
        {
            return null;
        }
    }

    /// <inheritdoc />
    public bool RegistryKeyExists(string subKey)
    {
        try
        {
            using var key = Registry.LocalMachine.OpenSubKey(subKey);
            return key is not null;
        }
        catch (Exception ex) when (ex is System.Security.SecurityException or UnauthorizedAccessException or IOException)
        {
            return false;
        }
    }

    /// <inheritdoc />
    public object? RegistryValue(string subKey, string valueName)
    {
        try
        {
            using var key = Registry.LocalMachine.OpenSubKey(subKey);
            return key?.GetValue(valueName);
        }
        catch (Exception ex) when (ex is System.Security.SecurityException or UnauthorizedAccessException or IOException)
        {
            return null;
        }
    }
}
