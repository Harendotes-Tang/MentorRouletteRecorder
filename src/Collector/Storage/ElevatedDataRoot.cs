using System.Runtime.InteropServices;
using System.Security.AccessControl;
using System.Security.Principal;
using MentorRecorder.Collector.Capture;
using Microsoft.Win32.SafeHandles;

namespace MentorRecorder.Collector.Storage;

/// <summary>
/// The data directory of an elevated Collector, pinned at startup (docs/privacy-boundary.md, G-1 and section 4.4).
///
/// Where the data directory is comes from the user: <c>MR_DATA_DIR</c> in the user's environment, the user's own
/// LocalAppData shell folder, and every folder inside it, which an ordinary program of that user may swap for a link.
/// Elevated (<see cref="WindowsNpcapEnvironment.SplitTokenElevated"/>), the Collector therefore starts only when the
/// data directory, an explicit <c>--db</c>'s folder and an explicit <c>--log-dir</c> are exactly one of the folders
/// this user's profile directory gives - read through this process's token from the system's profile list, which only
/// administrators may change, never from the environment or the user's registry - namely
/// <c>&lt;profile&gt;\AppData\Local\MentorRecorder</c>, or <c>MentorRecorder-dev</c> for a development build. That folder is
/// created when missing; neither it nor any folder above it may be a link, its owner must be this user, the
/// administrators or the system, and it is held open, not shared for deletion, for the whole run: it cannot be renamed
/// or replaced meanwhile, nor, never being empty, become a link. <see cref="DataRootFile"/> does every file operation
/// inside it.
///
/// Not elevated, nothing here is used: the data directory is wherever it was, a link included.
/// </summary>
internal sealed class ElevatedDataRoot : IDisposable
{
    /// <summary>
    /// The folder a development build keeps its data in under LocalAppData (src/Desktop/cpp/transport/BuildFlavour.h),
    /// handed to the Collector through <c>MR_DATA_DIR</c>.
    /// </summary>
    internal const string DevelopmentFolderName = DatabasePaths.FolderName + "-dev";

    private static readonly AsyncLocal<ElevatedDataRoot?> Scoped = new();
    private static ElevatedDataRoot? s_process;

    private readonly SafeFileHandle _handle;

    private ElevatedDataRoot(SafeFileHandle handle, string rootPath)
    {
        _handle = handle;
        RootPath = rootPath;
    }

    /// <summary>
    /// The pinned data directory of this run, or null when this process is not elevated (and in a test, the one
    /// <see cref="Activate"/> put in force for the calling flow).
    /// </summary>
    internal static ElevatedDataRoot? Current => Scoped.Value ?? Volatile.Read(ref s_process);

    /// <summary>The folder, as its held handle resolves it: no link anywhere in it.</summary>
    internal string RootPath { get; }

    /// <summary>What an elevated start names: the data directory as resolved today, and the explicit options.</summary>
    /// <param name="Root"><c>MR_DATA_DIR</c>, or the managed folder under LocalAppData.</param>
    /// <param name="DatabasePath">An explicit <c>--db</c>, or null.</param>
    /// <param name="LogDirectory">An explicit <c>--log-dir</c>, or null.</param>
    internal sealed record Request(string Root, string? DatabasePath, string? LogDirectory);

    /// <summary>Whether a full path is the folder itself or lies inside it.</summary>
    /// <param name="fullPath">An absolute, normalised path.</param>
    internal bool Contains(string fullPath)
    {
        var path = System.IO.Path.TrimEndingDirectorySeparator(fullPath);
        return path.Length >= RootPath.Length &&
               path.StartsWith(RootPath, StringComparison.OrdinalIgnoreCase) &&
               (path.Length == RootPath.Length || path[RootPath.Length] == System.IO.Path.DirectorySeparatorChar);
    }

    /// <summary>
    /// The startup gate: pins the data directory when this process is elevated and refuses the start, with an
    /// <see cref="UnsafeDataPathException"/>, when it cannot be. A non-elevated start does nothing.
    /// The process owns the pin until Windows closes its handles at exit. Main may return before the database
    /// closes and the serve lease removes its pid file, so disposing the pin on return would leave that work unguarded.
    /// </summary>
    /// <param name="databasePath">An explicit <c>--db</c>, or null.</param>
    /// <param name="logDirectory">An explicit <c>--log-dir</c>, or null.</param>
    internal static void Enter(string? databasePath, string? logDirectory)
    {
        if (!WindowsNpcapEnvironment.SplitTokenElevated)
        {
            return;
        }

        var variable = Environment.GetEnvironmentVariable(DatabasePaths.DataDirectoryVariable);
        string root;
        try
        {
            root = DatabasePaths.ResolveRoot(variable);
        }
        catch (Exception ex) when (ex is ArgumentException or NotSupportedException or PathTooLongException)
        {
            // A variable that is not a path at all names no allowed folder either.
            throw UnsafeDataPathException.Elsewhere(variable ?? string.Empty);
        }

        var request = new Request(root, databasePath, logDirectory);
        var profile = ProfileDirectory() ?? throw UnsafeDataPathException.Elsewhere(request.Root);
        using var identity = WindowsIdentity.GetCurrent();
        var pinned = Pin(request, AllowedRoots(profile), new[]
        {
            identity.User!,
            new SecurityIdentifier(WellKnownSidType.BuiltinAdministratorsSid, null),
            new SecurityIdentifier(WellKnownSidType.LocalSystemSid, null),
        });
        Volatile.Write(ref s_process, pinned);
    }

    /// <summary>The folders an elevated start may use for a profile directory.</summary>
    /// <param name="profileDirectory">The user's profile directory, from the token.</param>
    internal static IReadOnlyList<string> AllowedRoots(string profileDirectory)
    {
        var local = System.IO.Path.Combine(profileDirectory, "AppData", "Local");
        return new[]
        {
            System.IO.Path.Combine(local, DatabasePaths.FolderName),
            System.IO.Path.Combine(local, DevelopmentFolderName),
        };
    }

    /// <summary>
    /// The allowed folder a request names, or null with <paramref name="offending"/> set to what does not fit: the
    /// data directory must be one of <paramref name="allowedRoots"/>, an explicit database must lie directly in it and
    /// an explicit log folder must be its <c>logs</c>, each compared as a full path, ignoring case.
    /// </summary>
    /// <param name="request">What the start names.</param>
    /// <param name="allowedRoots">The folders an elevated start may use.</param>
    /// <param name="offending">The path that does not fit; empty when every one does.</param>
    internal static string? AllowedRootOf(Request request, IReadOnlyList<string> allowedRoots, out string offending)
    {
        ArgumentNullException.ThrowIfNull(request);
        ArgumentNullException.ThrowIfNull(allowedRoots);
        offending = request.Root;
        var root = Normalise(request.Root);
        var allowed = root is null ? null : allowedRoots.FirstOrDefault(candidate => Same(Normalise(candidate), root));
        if (allowed is null)
        {
            return null;
        }

        allowed = Normalise(allowed)!;
        if (!string.IsNullOrWhiteSpace(request.DatabasePath))
        {
            offending = request.DatabasePath;
            var database = Normalise(request.DatabasePath);
            if (database is null || !Same(System.IO.Path.GetDirectoryName(database), allowed))
            {
                return null;
            }
        }

        if (!string.IsNullOrWhiteSpace(request.LogDirectory))
        {
            offending = request.LogDirectory;
            if (!Same(Normalise(request.LogDirectory), System.IO.Path.Combine(allowed, DatabasePaths.LogFolderName)))
            {
                return null;
            }
        }

        offending = string.Empty;
        return allowed;
    }

    /// <summary>
    /// Checks a request, creates the folder when it is missing, holds it and checks it is a plain folder with no link
    /// above it, owned by one of <paramref name="owners"/>. The core of <see cref="Enter"/>, and how a test that is not
    /// elevated gets a pinned folder of its own (<see cref="Activate"/>).
    /// </summary>
    /// <param name="request">What the start names.</param>
    /// <param name="allowedRoots">The folders an elevated start may use.</param>
    /// <param name="owners">Accounts that may own the folder.</param>
    internal static ElevatedDataRoot Pin(
        Request request, IReadOnlyList<string> allowedRoots, IReadOnlyCollection<SecurityIdentifier> owners)
    {
        ArgumentNullException.ThrowIfNull(owners);
        var root = AllowedRootOf(request, allowedRoots, out var offending)
                   ?? throw UnsafeDataPathException.Elsewhere(offending);
        if (!DataRootFile.EntryExists(root))
        {
            // Made beside nothing but its held parent, so it cannot be made where a link above it points.
            var parent = System.IO.Path.GetDirectoryName(root) ?? throw new UnsafeDataPathException(root);
            using var held = DataRootFile.HoldUnlinked(parent) ?? throw new UnsafeDataPathException(parent);
            Directory.CreateDirectory(root);
        }

        var handle = DataRootFile.HoldUnlinked(root) ?? throw new UnsafeDataPathException(root);
        try
        {
            // The handle pins the entry, so the path now names what it holds.
            var owner = new DirectoryInfo(root).GetAccessControl(AccessControlSections.Owner)
                .GetOwner(typeof(SecurityIdentifier));
            if (owner is not SecurityIdentifier account || !owners.Contains(account) ||
                DataRootFile.FinalPath(handle) is not { } resolved)
            {
                throw new UnsafeDataPathException(root);
            }

            return new ElevatedDataRoot(handle, resolved);
        }
        catch
        {
            handle.Dispose();
            throw;
        }
    }

    /// <summary>
    /// Puts <paramref name="root"/> in force for the calling flow until the result is disposed, as an elevated start
    /// would for the whole process: the seam a test that is not elevated uses.
    /// </summary>
    /// <param name="root">A pinned folder (<see cref="Pin"/>).</param>
    internal static IDisposable Activate(ElevatedDataRoot root)
    {
        ArgumentNullException.ThrowIfNull(root);
        var previous = Scoped.Value;
        Scoped.Value = root;
        return new Restore(previous);
    }

    /// <summary>Releases a caller-owned pin created with <see cref="Pin"/>.</summary>
    public void Dispose() => _handle.Dispose();

    /// <summary>
    /// The user's profile directory from this process's token (GetUserProfileDirectoryW), when the system's profile list
    /// agrees with it read without this process's environment (<see cref="ProfileDirectoryFrom"/>); null otherwise or
    /// when either cannot be read.
    /// </summary>
    internal static string? ProfileDirectory()
    {
        try
        {
            using var identity = WindowsIdentity.GetCurrent();
            return ProfileDirectoryFrom(
                TokenProfileDirectory(identity), ListedProfileImagePath(identity.User), SystemWindowsDirectory());
        }
        catch (Exception ex) when (ex is UnauthorizedAccessException or System.Security.SecurityException or IOException)
        {
            return null;
        }
    }

    /// <summary>
    /// The token's profile directory when it is the one the profile list records for the account, null otherwise. The
    /// list's <c>ProfileImagePath</c> is a REG_EXPAND_SZ, and the token's answer may expand it from this process's
    /// environment, which the user sets (review 2026-12-17, L5): the raw value is expanded here instead, with
    /// <c>%SystemDrive%</c> and <c>%SystemRoot%</c> alone, both taken from the system's own Windows folder; any other
    /// variable, or a stray <c>%</c>, refuses it. The two must then name the same folder.
    /// </summary>
    /// <param name="fromToken">What GetUserProfileDirectoryW answered, or null.</param>
    /// <param name="listed">The profile list's raw, unexpanded <c>ProfileImagePath</c> for the token's account, or null.</param>
    /// <param name="windowsDirectory">The system's Windows folder (GetSystemWindowsDirectoryW), or null.</param>
    internal static string? ProfileDirectoryFrom(string? fromToken, string? listed, string? windowsDirectory)
    {
        var expanded = listed is null ? null : ExpandSystemVariables(listed, windowsDirectory);
        return Same(Normalise(fromToken), Normalise(expanded)) ? fromToken : null;
    }

    /// <summary><paramref name="value"/> with <c>%SystemDrive%</c> and <c>%SystemRoot%</c> expanded; null for anything else.</summary>
    private static string? ExpandSystemVariables(string value, string? windowsDirectory)
    {
        var expanded = new System.Text.StringBuilder(value.Length);
        var index = 0;
        while (value.IndexOf('%', index) is var open and >= 0)
        {
            var close = value.IndexOf('%', open + 1);
            if (close < 0 || SystemVariable(value[(open + 1)..close], windowsDirectory) is not { } replacement)
            {
                return null;
            }

            expanded.Append(value, index, open - index).Append(replacement);
            index = close + 1;
        }

        return expanded.Append(value, index, value.Length - index).ToString();
    }

    private static string? SystemVariable(string name, string? windowsDirectory)
    {
        if (string.IsNullOrEmpty(windowsDirectory) || !System.IO.Path.IsPathFullyQualified(windowsDirectory) ||
            System.IO.Path.GetPathRoot(windowsDirectory) is not { Length: 3 } drive || drive[1] != ':')
        {
            return null;
        }

        return name.ToUpperInvariant() switch
        {
            "SYSTEMROOT" => System.IO.Path.TrimEndingDirectorySeparator(windowsDirectory),
            "SYSTEMDRIVE" => drive[..2],
            _ => null,
        };
    }

    private static string? TokenProfileDirectory(WindowsIdentity identity)
    {
        uint length = 0;
        GetUserProfileDirectoryW(identity.AccessToken, null, ref length);
        if (length is 0 or > 32_768)
        {
            return null;
        }

        var buffer = new char[length];
        if (!GetUserProfileDirectoryW(identity.AccessToken, buffer, ref length))
        {
            return null;
        }

        var end = Array.IndexOf(buffer, '\0');
        return end > 0 ? new string(buffer, 0, end) : null;
    }

    /// <summary>The account's raw <c>ProfileImagePath</c> in the profile list, which only administrators may change.</summary>
    private static string? ListedProfileImagePath(SecurityIdentifier? account)
    {
        if (account is null)
        {
            return null;
        }

        using var key = Microsoft.Win32.Registry.LocalMachine.OpenSubKey(
            @"SOFTWARE\Microsoft\Windows NT\CurrentVersion\ProfileList\" + account.Value);
        return key?.GetValue("ProfileImagePath", null, Microsoft.Win32.RegistryValueOptions.DoNotExpandEnvironmentNames)
            as string;
    }

    /// <summary>The system's Windows folder, from the system itself rather than the environment.</summary>
    private static string? SystemWindowsDirectory()
    {
        var buffer = new char[261];
        var length = GetSystemWindowsDirectoryW(buffer, (uint)buffer.Length);
        if (length >= buffer.Length)
        {
            buffer = new char[length];
            length = GetSystemWindowsDirectoryW(buffer, (uint)buffer.Length);
        }

        return length == 0 || length >= buffer.Length ? null : new string(buffer, 0, (int)length);
    }

    private static string? Normalise(string? path)
    {
        if (string.IsNullOrWhiteSpace(path))
        {
            return null;
        }

        try
        {
            return System.IO.Path.TrimEndingDirectorySeparator(System.IO.Path.GetFullPath(path));
        }
        catch (Exception ex) when (ex is ArgumentException or NotSupportedException or PathTooLongException)
        {
            return null;
        }
    }

    private static bool Same(string? left, string? right) =>
        left is not null && right is not null && string.Equals(left, right, StringComparison.OrdinalIgnoreCase);

    private sealed class Restore(ElevatedDataRoot? previous) : IDisposable
    {
        public void Dispose() => Scoped.Value = previous;
    }

    [DllImport("userenv.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetUserProfileDirectoryW(SafeAccessTokenHandle token, char[]? profileDirectory, ref uint size);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
    private static extern uint GetSystemWindowsDirectoryW(char[] buffer, uint size);
}
