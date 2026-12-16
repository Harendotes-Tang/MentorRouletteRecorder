using System.Runtime.InteropServices;
using System.Security.AccessControl;
using System.Security.Principal;
using Microsoft.Win32.SafeHandles;

namespace MentorRecorder.Collector.Capture;

/// <summary>
/// The folder an elevated Collector maps the game executable from (docs/privacy-boundary.md section 4.3): the
/// verified copy <see cref="ElevatedOodleGate"/> makes, and, through the temp folder this process points Machina at
/// while it initializes, the copy Machina makes of that and loads. Only administrators and the system may write it,
/// so no ordinary program of the same user can swap either file between its check and its load.
///
/// The folder lies in the installation folder, which the installer makes writable to administrators only. It is
/// created with its own protected access list - its owner and every writer an administrator or the system - and a
/// folder already there is used only when it still says exactly that; one that is a link, or that anybody else may
/// write or owns, is refused, never repaired, since a writer that opened it before a repair would keep writing. It is
/// held open, not shared for deletion, for as long as it is used, so neither it nor any folder above it can be renamed
/// or replaced meanwhile, and the path every later step uses is the one that handle resolves to, links taken out.
///
/// A development build runs from a folder its user can write. The protections above still hold for this folder while
/// it is in use, but between runs that user can delete it and leave something else in its place, which is then
/// refused: an elevated development build may fail to start where an installed one would not, and is not covered by
/// the installer's guarantee.
/// </summary>
internal sealed class ElevatedOodleArea : IDisposable
{
    /// <summary>Folder under the installation folder.</summary>
    internal const string DirectoryName = "oodle-elevated";

    /// <summary>Folder inside it that this process's temp folder points at while Machina initializes.</summary>
    internal const string TempDirectoryName = "temp";

    // CreateFileW, for a folder as the entry itself (UpdateDownloadFiles does the same for its own folder).
    private const uint ListDirectory = 0x0001;
    private const uint ReadAttributes = 0x0080;
    private const uint ReadControl = 0x0002_0000;
    private const uint Synchronize = 0x0010_0000;
    private const uint BackupSemantics = 0x0200_0000;
    private const uint OpenReparsePoint = 0x0020_0000;

    /// <summary>Rights that let a holder change what the folder holds or who may.</summary>
    private const FileSystemRights WriteRights =
        FileSystemRights.WriteData | FileSystemRights.AppendData | FileSystemRights.WriteExtendedAttributes |
        FileSystemRights.WriteAttributes | FileSystemRights.Delete | FileSystemRights.DeleteSubdirectoriesAndFiles |
        FileSystemRights.ChangePermissions | FileSystemRights.TakeOwnership;

    /// <summary>Where the folder is, and who may own and write it.</summary>
    /// <param name="BaseDirectory">The folder it is made in: the installation folder in production.</param>
    /// <param name="Trusted">Accounts that may own and write it.</param>
    /// <param name="Owner">The owner it is created with; one of <paramref name="Trusted"/>.</param>
    internal sealed record Policy(string BaseDirectory, IReadOnlyList<SecurityIdentifier> Trusted, SecurityIdentifier Owner)
    {
        /// <summary>The installed one: the system, administrators and the Windows installer service; owned by administrators.</summary>
        internal static Policy Installed { get; } = new(
            AppContext.BaseDirectory,
            new[]
            {
                new SecurityIdentifier(WellKnownSidType.LocalSystemSid, null),
                new SecurityIdentifier(WellKnownSidType.BuiltinAdministratorsSid, null),
                new SecurityIdentifier("S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464"),
            },
            new SecurityIdentifier(WellKnownSidType.BuiltinAdministratorsSid, null));
    }

    private SafeFileHandle? _root;
    private SafeFileHandle? _temp;

    private ElevatedOodleArea(SafeFileHandle root, SafeFileHandle temp, string rootPath, string tempPath)
    {
        _root = root;
        _temp = temp;
        RootPath = rootPath;
        TempPath = tempPath;
    }

    /// <summary>The folder, as its held handle resolves it: no link anywhere in it.</summary>
    internal string RootPath { get; }

    /// <summary>The temp folder inside it, resolved the same way.</summary>
    internal string TempPath { get; }

    /// <summary>
    /// Opens the folder, creating it when it is missing, and removes what an earlier round left in it; null, with a
    /// non-sensitive reason token, when it cannot be trusted.
    /// </summary>
    /// <param name="policy">Where it is and who may write it.</param>
    /// <param name="problem">Why it was refused.</param>
    internal static ElevatedOodleArea? TryOpen(Policy policy, out string problem)
    {
        ArgumentNullException.ThrowIfNull(policy);
        SafeFileHandle? root = null;
        SafeFileHandle? temp = null;
        try
        {
            var rootPath = Path.Combine(Path.GetFullPath(policy.BaseDirectory), DirectoryName);
            if (!Trusted(rootPath, policy, out root, out var resolvedRoot, out problem))
            {
                return null;
            }

            if (!Trusted(Path.Combine(resolvedRoot!, TempDirectoryName), policy, out temp, out var resolvedTemp, out problem))
            {
                return null;
            }

            RemoveLeftovers(resolvedRoot!);
            RemoveLeftovers(Path.Combine(resolvedTemp!, OodleTempCopyCleaner.MachinaTempFolderName));
            var area = new ElevatedOodleArea(root!, temp!, resolvedRoot!, resolvedTemp!);
            root = temp = null;
            return area;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException or
                                       NotSupportedException or InvalidOperationException)
        {
            problem = "unusable:" + ex.GetType().Name;
            return null;
        }
        finally
        {
            root?.Dispose();
            temp?.Dispose();
        }
    }

    /// <summary>
    /// Holds a folder of the user's as <see cref="Hold"/> does, when it is a plain folder that resolves to exactly the
    /// path given, so no link stands anywhere on the way to it either; null otherwise, which includes a path written
    /// with short (8.3) names. While the handle is held neither the folder nor any folder above it can be renamed or
    /// replaced, so a file deleted by its name inside it is deleted there and nowhere a link points to: what an
    /// elevated process may delete in a folder an ordinary program of the user can arrange (review 2026-12-16, H1).
    /// </summary>
    /// <param name="directory">The folder.</param>
    internal static SafeFileHandle? HoldUnlinked(string directory)
    {
        var path = Path.TrimEndingDirectorySeparator(Path.GetFullPath(directory));
        var handle = Hold(path);
        if (handle is not null && string.Equals(FinalPath(handle), path, StringComparison.OrdinalIgnoreCase))
        {
            return handle;
        }

        handle?.Dispose();
        return null;
    }

    /// <summary>Releases the folder; it stays on disk for the next round.</summary>
    public void Dispose()
    {
        _temp?.Dispose();
        _root?.Dispose();
        _temp = _root = null;
    }

    /// <summary>
    /// Creates <paramref name="path"/> with the protected list when it is missing, holds it, and checks what it holds:
    /// a folder, not a link, owned and writable only by trusted accounts.
    /// </summary>
    private static bool Trusted(string path, Policy policy, out SafeFileHandle? handle, out string? resolved, out string problem)
    {
        handle = null;
        resolved = null;
        if (!Directory.Exists(path) && !File.Exists(path))
        {
            var security = new DirectorySecurity();
            security.SetOwner(policy.Owner);
            security.SetAccessRuleProtection(isProtected: true, preserveInheritance: false);
            foreach (var account in policy.Trusted)
            {
                security.AddAccessRule(new FileSystemAccessRule(account, FileSystemRights.FullControl,
                    InheritanceFlags.ContainerInherit | InheritanceFlags.ObjectInherit, PropagationFlags.None,
                    AccessControlType.Allow));
            }

            new DirectoryInfo(path).Create(security);
        }

        handle = Hold(path);
        if (handle is null)
        {
            problem = "not_a_plain_folder";
            return false;
        }

        // The handle pins the entry, so the path now names what it holds.
        var access = new DirectoryInfo(path).GetAccessControl(AccessControlSections.Owner | AccessControlSections.Access);
        if (access.GetOwner(typeof(SecurityIdentifier)) is not SecurityIdentifier owner || !policy.Trusted.Contains(owner))
        {
            problem = "owner_not_trusted";
            return false;
        }

        foreach (FileSystemAccessRule rule in access.GetAccessRules(true, true, typeof(SecurityIdentifier)))
        {
            if (rule.AccessControlType == AccessControlType.Allow && (rule.FileSystemRights & WriteRights) != 0 &&
                !(rule.IdentityReference is SecurityIdentifier account && policy.Trusted.Contains(account)))
            {
                problem = "writable_by_others";
                return false;
            }
        }

        resolved = FinalPath(handle);
        if (resolved is null)
        {
            problem = "path_unresolvable";
            return false;
        }

        problem = string.Empty;
        return true;
    }

    /// <summary>Deletes the files an earlier round left in a folder of this area; anything else stays.</summary>
    private static void RemoveLeftovers(string directory)
    {
        if (!Directory.Exists(directory))
        {
            return;
        }

        foreach (var file in new DirectoryInfo(directory).EnumerateFiles("*.exe"))
        {
            try
            {
                if ((file.Attributes & FileAttributes.ReparsePoint) == 0) file.Delete();
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                // Still loaded by a round that has not let go of it: the next round tries again.
            }
        }
    }

    /// <summary>
    /// Opens a folder as the entry itself, shared for reading and writing but not for deleting: while it is open the
    /// folder cannot be renamed, removed or replaced, nor can any folder above it. Null when it is a link or a file.
    /// </summary>
    private static SafeFileHandle? Hold(string path)
    {
        var handle = CreateFileW(path, ListDirectory | ReadAttributes | ReadControl | Synchronize,
            FileShare.Read | FileShare.Write, IntPtr.Zero, FileMode.Open, BackupSemantics | OpenReparsePoint, IntPtr.Zero);
        try
        {
            if (!handle.IsInvalid && File.GetAttributes(handle) is var held &&
                held.HasFlag(FileAttributes.Directory) && !held.HasFlag(FileAttributes.ReparsePoint))
            {
                return handle;
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            // A folder that cannot be looked at through its own handle is not one to load from.
        }

        handle.Dispose();
        return null;
    }

    /// <summary>The DOS path a held folder resolves to, every link taken out; null when it has none (a share, say).</summary>
    private static string? FinalPath(SafeFileHandle handle)
    {
        var buffer = new char[1024];
        var length = GetFinalPathNameByHandleW(handle, buffer, (uint)buffer.Length, 0);
        if (length == 0 || length >= buffer.Length)
        {
            return null;
        }

        var path = new string(buffer, 0, (int)length);
        if (path.StartsWith(@"\\?\UNC\", StringComparison.OrdinalIgnoreCase))
        {
            return null;
        }

        return path.StartsWith(@"\\?\", StringComparison.Ordinal) ? path[4..] : path;
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
    private static extern SafeFileHandle CreateFileW(
        string fileName,
        uint desiredAccess,
        FileShare shareMode,
        IntPtr securityAttributes,
        FileMode creationDisposition,
        uint flagsAndAttributes,
        IntPtr templateFile);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
    private static extern uint GetFinalPathNameByHandleW(SafeFileHandle file, char[] path, uint length, uint flags);
}
