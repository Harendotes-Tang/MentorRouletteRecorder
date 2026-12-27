using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace MentorRecorder.Collector.Storage;

/// <summary>
/// Every file operation the Collector makes in its data directory (docs/privacy-boundary.md, G-1 and section 4.4).
///
/// Not elevated, or for a path outside the data directory - an export or a backup the user named, say - each call is
/// the System.IO call of the same name, unchanged. Elevated (<see cref="ElevatedDataRoot.Current"/>), the data
/// directory is the user's to arrange while this process writes it with administrator rights, so nothing in it is
/// reached by a path an ordinary program of the user could have redirected:
/// <list type="bullet">
///   <item><description>the folder an entry is in is held open, not shared for deletion, and must resolve, links taken
///   out, to exactly its own path: no folder on the way is a link, and none can be swapped for one meanwhile
///   (<see cref="HoldUnlinked"/>);</description></item>
///   <item><description>the entry itself is opened as itself (<c>FILE_FLAG_OPEN_REPARSE_POINT</c>), never through a
///   link, and refused when it is a link of any kind, has a second name (a hard link), or resolves outside the data
///   directory; only then is it truncated, written, read, renamed or deleted, through that handle;</description></item>
///   <item><description>a folder is created one level at a time under a held, verified parent;</description></item>
///   <item><description>a path not written inside the data directory that leads there all the same - a <c>\\?\</c> or
///   <c>\??\</c> prefix, a short (8.3) name, a link or substituted drive from elsewhere - is refused, never handed to
///   System.IO.</description></item>
/// </list>
/// A refusal is an <see cref="UnsafeDataPathException"/>, which is an <see cref="IOException"/>: every caller's own
/// failure handling (log it and carry on) applies, and at startup it refuses the start.
/// </summary>
internal static class DataRootFile
{
    /// <summary>The buffer <see cref="FileStream"/> uses when none is named.</summary>
    internal const int DefaultBufferSize = 4096;

    // CreateFileW access rights, flags and dispositions.
    private const uint ListDirectory = 0x0001;
    private const uint ReadAttributes = 0x0080;
    private const uint WriteAttributes = 0x0100;
    private const uint DeleteAccess = 0x0001_0000;
    private const uint ReadControl = 0x0002_0000;
    private const uint Synchronize = 0x0010_0000;
    private const uint GenericWrite = 0x4000_0000;
    private const uint GenericRead = 0x8000_0000;
    private const uint BackupSemantics = 0x0200_0000;
    private const uint OpenReparsePoint = 0x0020_0000;
    private const uint CreateNewDisposition = 1;
    private const uint OpenExistingDisposition = 3;
    private const uint OpenAlwaysDisposition = 4;
    private const FileShare AnyAccess = FileShare.Read | FileShare.Write | FileShare.Delete;

    // Win32 errors and information classes.
    private const int ErrorFileNotFound = 2;
    private const int ErrorPathNotFound = 3;
    private const int ErrorAccessDenied = 5;
    private const int FileStandardInfoClass = 1;
    private const int FileEndOfFileInfoClass = 6;

    // NtSetInformationFile: the rename, the second name and the deletion through the handle, with no path parsed.
    private const int FileRenameInformationClass = 10;
    private const int FileLinkInformationClass = 11;
    private const int FileDispositionInformationClass = 13;
    private const int FileDispositionInformationExClass = 64;
    private const int FileRenameInformationExClass = 65;
    private const uint DispositionDelete = 0x1;
    private const uint DispositionPosixSemantics = 0x2;
    private const uint RenameReplaceIfExists = 0x1;
    private const uint RenamePosixSemantics = 0x2;

    private static readonly AsyncLocal<Action?> BetweenReplaceStepsSeam = new();

    /// <summary>
    /// Called by an elevated <see cref="Replace"/> between keeping the replaced file under the backup name and giving its
    /// name to the new one. A seam for the test that looks at the names in that instant, for the calling flow only; null
    /// in the shipping Collector.
    /// </summary>
    internal static Action? BetweenReplaceSteps
    {
        get => BetweenReplaceStepsSeam.Value;
        set => BetweenReplaceStepsSeam.Value = value;
    }

    /// <summary>Whether <paramref name="path"/> is reached link-safely: this process is elevated and it is in the data directory.</summary>
    /// <param name="path">A file or folder.</param>
    internal static bool IsGuarded(string path)
    {
        try
        {
            return Guard(path, out _) is not null;
        }
        catch (UnsafeDataPathException)
        {
            // Another spelling of a path in the data directory: every operation on it refuses.
            return true;
        }
    }

    /// <summary><see cref="FileStream(string, FileMode, FileAccess, FileShare, int, FileOptions)"/>.</summary>
    /// <param name="path">The file.</param>
    /// <param name="mode">How to open or create it.</param>
    /// <param name="access">Read, write or both.</param>
    /// <param name="share">What others may do with it meanwhile.</param>
    /// <param name="bufferSize">The stream's buffer.</param>
    /// <param name="options">Further options.</param>
    internal static FileStream Open(
        string path, FileMode mode, FileAccess access, FileShare share,
        int bufferSize = DefaultBufferSize, FileOptions options = FileOptions.None)
    {
        if (Guard(path, out var full) is not { } root)
        {
            return new FileStream(path, mode, access, share, bufferSize, options);
        }

        var handle = OpenGuarded(full, mode, access, share, options, root);
        try
        {
            var stream = new FileStream(handle, access, bufferSize, (options & FileOptions.Asynchronous) != 0);
            if (mode == FileMode.Append)
            {
                stream.Seek(0, SeekOrigin.End);
            }

            return stream;
        }
        catch
        {
            handle.Dispose();
            throw;
        }
    }

    /// <summary><see cref="File.OpenHandle"/>.</summary>
    /// <param name="path">The file.</param>
    /// <param name="mode">How to open or create it; not <see cref="FileMode.Append"/>.</param>
    /// <param name="access">Read, write or both.</param>
    /// <param name="share">What others may do with it meanwhile.</param>
    /// <param name="options">Further options.</param>
    internal static SafeFileHandle OpenHandle(
        string path, FileMode mode, FileAccess access, FileShare share, FileOptions options = FileOptions.None)
    {
        if (Guard(path, out var full) is not { } root)
        {
            return File.OpenHandle(path, mode, access, share, options);
        }

        if (mode == FileMode.Append)
        {
            throw new ArgumentOutOfRangeException(nameof(mode));
        }

        return OpenGuarded(full, mode, access, share, options, root);
    }

    /// <summary><see cref="File.ReadAllBytes"/>.</summary>
    /// <param name="path">The file.</param>
    internal static byte[] ReadAllBytes(string path)
    {
        if (!IsGuarded(path))
        {
            return File.ReadAllBytes(path);
        }

        using var stream = Open(path, FileMode.Open, FileAccess.Read, FileShare.Read, bufferSize: 1);
        using var copy = new MemoryStream();
        stream.CopyTo(copy);
        return copy.ToArray();
    }

    /// <summary><see cref="File.ReadAllText(string)"/>.</summary>
    /// <param name="path">The file.</param>
    internal static string ReadAllText(string path)
    {
        if (!IsGuarded(path))
        {
            return File.ReadAllText(path);
        }

        using var reader = new StreamReader(Open(path, FileMode.Open, FileAccess.Read, FileShare.Read), Encoding.UTF8);
        return reader.ReadToEnd();
    }

    /// <summary><see cref="File.ReadAllLines(string)"/>.</summary>
    /// <param name="path">The file.</param>
    internal static string[] ReadAllLines(string path)
    {
        if (!IsGuarded(path))
        {
            return File.ReadAllLines(path);
        }

        using var reader = new StreamReader(Open(path, FileMode.Open, FileAccess.Read, FileShare.Read), Encoding.UTF8);
        var lines = new List<string>();
        while (reader.ReadLine() is { } line)
        {
            lines.Add(line);
        }

        return lines.ToArray();
    }

    /// <summary><see cref="File.WriteAllBytes"/>.</summary>
    /// <param name="path">The file.</param>
    /// <param name="bytes">Its whole content.</param>
    internal static void WriteAllBytes(string path, byte[] bytes)
    {
        ArgumentNullException.ThrowIfNull(bytes);
        if (!IsGuarded(path))
        {
            File.WriteAllBytes(path, bytes);
            return;
        }

        using var stream = Open(path, FileMode.Create, FileAccess.Write, FileShare.Read, bufferSize: 1);
        stream.Write(bytes);
    }

    /// <summary><see cref="File.WriteAllText(string, string)"/>: UTF-8 without a byte order mark.</summary>
    /// <param name="path">The file.</param>
    /// <param name="contents">Its whole content.</param>
    internal static void WriteAllText(string path, string contents)
    {
        if (!IsGuarded(path))
        {
            File.WriteAllText(path, contents);
            return;
        }

        using var writer = new StreamWriter(
            Open(path, FileMode.Create, FileAccess.Write, FileShare.Read), new UTF8Encoding(false));
        writer.Write(contents);
    }

    /// <summary><see cref="File.SetLastWriteTimeUtc(string, DateTime)"/>.</summary>
    /// <param name="path">The file.</param>
    /// <param name="lastWriteTimeUtc">The time.</param>
    internal static void SetLastWriteTimeUtc(string path, DateTime lastWriteTimeUtc)
    {
        if (Guard(path, out var full) is not { } root)
        {
            File.SetLastWriteTimeUtc(path, lastWriteTimeUtc);
            return;
        }

        // Attributes alone, as File.SetLastWriteTimeUtc opens it: a reader holding the file does not stand in the way.
        using var folder = HoldFolder(Parent(full), root);
        using var handle = OpenVerified(full, ReadAttributes | WriteAttributes | Synchronize, AnyAccess,
            OpenExistingDisposition, 0, root);
        File.SetLastWriteTimeUtc(handle, lastWriteTimeUtc);
    }

    /// <summary><see cref="File.Delete"/>: nothing happens when the file is not there.</summary>
    /// <param name="path">The file.</param>
    internal static void Delete(string path)
    {
        if (Guard(path, out var full) is not { } root)
        {
            File.Delete(path);
            return;
        }

        using var folder = HoldFolder(Parent(full), root);
        var handle = CreateFileW(full, DeleteAccess | ReadAttributes | Synchronize, (uint)AnyAccess, IntPtr.Zero,
            OpenExistingDisposition, OpenReparsePoint, IntPtr.Zero);
        if (handle.IsInvalid)
        {
            var error = Marshal.GetLastPInvokeError();
            handle.Dispose();
            if (error == ErrorFileNotFound)
            {
                return;
            }

            throw Failure(error, full);
        }

        using (handle)
        {
            Verify(handle, full, root);
            MarkForDeletion(handle, full);
        }
    }

    /// <summary>
    /// <see cref="File.Move(string, string, bool)"/>. Elevated, both names must be in the data directory: the file is
    /// opened as itself and checked, the destination, when there and replaced, must be a plain file of one name, and
    /// the rename is made through the handle by the new name alone - within the file's own folder, or under the held
    /// handle of the folder it moves to - so no path is parsed at all.
    /// </summary>
    /// <param name="sourcePath">The file.</param>
    /// <param name="destinationPath">Its new path.</param>
    /// <param name="overwrite">Whether a file already at the destination is replaced.</param>
    internal static void Move(string sourcePath, string destinationPath, bool overwrite = false)
    {
        if ((Guard(sourcePath, out var source) ?? Guard(destinationPath, out var destination)) is not { } root)
        {
            File.Move(sourcePath, destinationPath, overwrite);
            return;
        }

        source = Path.GetFullPath(sourcePath);
        destination = Path.GetFullPath(destinationPath);
        if (!root.Contains(source) || !root.Contains(destination))
        {
            // Out of the data directory or into it: nothing an elevated Collector does.
            throw new UnsafeDataPathException(root.Contains(source) ? destination : source);
        }

        var sameFolder = string.Equals(Parent(source), Parent(destination), StringComparison.OrdinalIgnoreCase);
        using var sourceFolder = HoldFolder(Parent(source), root);
        using var destinationFolder = sameFolder ? null : HoldFolder(Parent(destination), root);
        using var handle = OpenVerified(source, DeleteAccess | ReadAttributes | Synchronize, AnyAccess,
            OpenExistingDisposition, 0, root);
        if (overwrite)
        {
            RefuseUnsafeEntry(destination, root);
        }

        // The folders are held and verified, and the new name is resolved from the destination folder's own handle, not
        // from a path through the drive letters (review 2026-12-17, L2): it lands there and nowhere else.
        Rename(handle, destinationFolder, Path.GetFileName(destination), overwrite, destination);
    }

    /// <summary>
    /// <see cref="File.Copy(string, string, bool)"/>. Elevated, the content alone is copied, from the source opened as
    /// itself to a destination created, or opened as itself and then cut short, as <see cref="Open"/> does.
    /// </summary>
    /// <param name="sourcePath">The file.</param>
    /// <param name="destinationPath">Where the copy goes.</param>
    /// <param name="overwrite">Whether a file already at the destination is replaced.</param>
    internal static void Copy(string sourcePath, string destinationPath, bool overwrite = false)
    {
        if (!IsGuarded(sourcePath) && !IsGuarded(destinationPath))
        {
            File.Copy(sourcePath, destinationPath, overwrite);
            return;
        }

        using var source = Open(sourcePath, FileMode.Open, FileAccess.Read, FileShare.Read);
        using var destination = Open(destinationPath, overwrite ? FileMode.Create : FileMode.CreateNew, FileAccess.Write,
            FileShare.None);
        source.CopyTo(destination);
    }

    /// <summary>
    /// <see cref="File.Replace(string, string, string)"/>. Elevated, all three names must be in the data directory, every
    /// folder held, the new file and the replaced one opened as themselves and checked, and the backup name, when taken,
    /// a plain file of one name. The replaced file first takes the backup name as a second name, through its handle;
    /// then one rename through the new file's handle gives it the replaced file's name, replacing that name in one step
    /// (POSIX semantics where the file system has them), so the replaced file keeps the backup name alone. The name is
    /// never empty: a process ended in between leaves the replaced file there, with the backup name besides - and two
    /// names, which an elevated read refuses until the backup is removed, rather than no file at all, which the shared
    /// calibration's state reads as nothing ever decided. Should the rename fail, the backup name goes again.
    /// </summary>
    /// <param name="sourcePath">The new file.</param>
    /// <param name="destinationPath">The file it replaces, which must be there.</param>
    /// <param name="destinationBackupPath">Where the replaced file is kept.</param>
    internal static void Replace(string sourcePath, string destinationPath, string destinationBackupPath)
    {
        var paths = new[] { sourcePath, destinationPath, destinationBackupPath };
        if (!paths.Any(IsGuarded))
        {
            File.Replace(sourcePath, destinationPath, destinationBackupPath);
            return;
        }

        if (paths.FirstOrDefault(path => !IsGuarded(path)) is { } outside)
        {
            // Into the data directory from elsewhere, or out of it: nothing an elevated Collector does, and nothing moves.
            throw new UnsafeDataPathException(outside);
        }

        var root = Guard(sourcePath, out var source)!;
        var destination = Path.GetFullPath(destinationPath);
        var backup = Path.GetFullPath(destinationBackupPath);
        using var sourceFolder = HoldFolder(Parent(source), root);
        using var destinationFolder = HoldFolder(Parent(destination), root);
        using var backupFolder = HoldFolder(Parent(backup), root);
        // A link or a second name at the replaced file's or the backup's name is refused before anything else.
        RefuseUnsafeEntry(destination, root);
        RefuseUnsafeEntry(backup, root);
        using var replacement = OpenVerified(source, DeleteAccess | ReadAttributes | Synchronize, AnyAccess,
            OpenExistingDisposition, 0, root);
        using (var replaced = OpenVerified(destination, ReadAttributes | WriteAttributes | Synchronize, AnyAccess,
                   OpenExistingDisposition, 0, root))
        {
            Check(SetName(replaced, FileLinkInformationClass, 1, backupFolder, Path.GetFileName(backup)), backup);
        }

        BetweenReplaceSteps?.Invoke();
        try
        {
            ReplaceName(replacement, destinationFolder, Path.GetFileName(destination), destination);
        }
        catch
        {
            Unlink(backup, root);
            throw;
        }
    }

    /// <summary><see cref="Directory.CreateDirectory(string)"/>, without the result.</summary>
    /// <param name="path">The folder.</param>
    internal static void CreateDirectory(string path)
    {
        if (Guard(path, out var full) is not { } root)
        {
            Directory.CreateDirectory(path);
            return;
        }

        full = Path.TrimEndingDirectorySeparator(full);

        var current = root.RootPath;
        foreach (var part in full[root.RootPath.Length..].Split(
                     Path.DirectorySeparatorChar, StringSplitOptions.RemoveEmptyEntries))
        {
            var next = Path.Combine(current, part);
            using (HoldFolder(current, root))
            {
                if (!EntryExists(next))
                {
                    // One level, beside nothing but its held, verified parent.
                    Directory.CreateDirectory(next);
                }
            }

            current = next;
        }

        using (HoldFolder(current, root))
        {
            // The folder itself must be a plain folder at its own path, as every folder above it was.
        }
    }

    /// <summary><see cref="DirectoryInfo.GetFiles(string)"/>; elevated, of the folder while it is held and verified.</summary>
    /// <param name="directory">The folder.</param>
    /// <param name="searchPattern">Which names.</param>
    internal static FileInfo[] GetFiles(string directory, string searchPattern)
    {
        if (Guard(directory, out var full) is not { } root)
        {
            return new DirectoryInfo(directory).GetFiles(searchPattern);
        }

        full = Path.TrimEndingDirectorySeparator(full);
        using var folder = HoldFolder(full, root);
        return new DirectoryInfo(full).GetFiles(searchPattern);
    }

    /// <summary><see cref="Directory.GetDirectories(string)"/>; elevated, of the folder while it is held and verified.</summary>
    /// <param name="directory">The folder.</param>
    internal static string[] GetDirectories(string directory)
    {
        if (Guard(directory, out var full) is not { } root)
        {
            return Directory.GetDirectories(directory);
        }

        full = Path.TrimEndingDirectorySeparator(full);
        using var folder = HoldFolder(full, root);
        return Directory.GetDirectories(full);
    }

    /// <summary>
    /// <see cref="Directory.Delete(string, bool)"/>. Elevated, never the data directory itself, never a folder that is a
    /// link or is reached through one: each file goes through <see cref="Delete"/>, each folder in it the same way as
    /// this one, and an entry that is a link refuses the whole deletion; the folder, empty by then, is deleted through
    /// a handle to itself.
    /// </summary>
    /// <param name="path">The folder.</param>
    /// <param name="recursive">Whether what it holds goes too; otherwise it must be empty.</param>
    internal static void DeleteDirectory(string path, bool recursive = false)
    {
        if (Guard(path, out var full) is not { } root)
        {
            Directory.Delete(path, recursive);
            return;
        }

        full = Path.TrimEndingDirectorySeparator(full);
        if (string.Equals(full, root.RootPath, StringComparison.OrdinalIgnoreCase))
        {
            throw new UnsafeDataPathException(full);
        }

        if (recursive)
        {
            using var folder = HoldFolder(full, root);
            foreach (var entry in new DirectoryInfo(full).EnumerateFileSystemInfos())
            {
                if (entry.Attributes.HasFlag(FileAttributes.ReparsePoint))
                {
                    throw new UnsafeDataPathException(entry.FullName);
                }

                if (entry is DirectoryInfo)
                {
                    DeleteDirectory(entry.FullName, recursive: true);
                }
                else
                {
                    Delete(entry.FullName);
                }
            }
        }

        // Released above: a handle that does not share deletion would stand in the way of this one.
        using var parent = HoldFolder(Parent(full), root);
        var handle = CreateFileW(full, DeleteAccess | ReadAttributes | Synchronize, (uint)AnyAccess, IntPtr.Zero,
            OpenExistingDisposition, BackupSemantics | OpenReparsePoint, IntPtr.Zero);
        if (handle.IsInvalid)
        {
            var error = Marshal.GetLastPInvokeError();
            handle.Dispose();
            throw error is ErrorFileNotFound or ErrorPathNotFound
                ? new DirectoryNotFoundException(new Win32Exception(ErrorPathNotFound).Message)
                : Failure(error, full);
        }

        using (handle)
        {
            var attributes = File.GetAttributes(handle);
            if (!attributes.HasFlag(FileAttributes.Directory) || attributes.HasFlag(FileAttributes.ReparsePoint) ||
                FinalPath(handle) is not { } final || !root.Contains(final))
            {
                throw new UnsafeDataPathException(full);
            }

            // A folder that is not empty refuses this, as RemoveDirectory would.
            MarkForDeletion(handle, full);
        }
    }

    /// <summary>
    /// A retention or clean-up sweep: lists the folder's files matching <paramref name="searchPattern"/>
    /// (<see cref="GetFiles"/>), lets <paramref name="choose"/> pick which to remove and removes each through
    /// <see cref="Delete"/>. A file that cannot be removed - held open elsewhere, or refused because it is a link - is
    /// left for a later sweep; a folder that cannot be listed throws, as listing it would.
    /// </summary>
    /// <param name="directory">The folder.</param>
    /// <param name="searchPattern">Which names to list.</param>
    /// <param name="choose">Which of the listed files to remove.</param>
    /// <returns>The paths removed.</returns>
    internal static IReadOnlyList<string> DeleteFiles(
        string directory, string searchPattern, Func<IReadOnlyList<FileInfo>, IEnumerable<FileInfo>> choose)
    {
        ArgumentNullException.ThrowIfNull(choose);
        var deleted = new List<string>();
        foreach (var file in choose(GetFiles(directory, searchPattern)))
        {
            try
            {
                Delete(file.FullName);
                deleted.Add(file.FullName);
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                // Held open elsewhere, or not a plain file of ours: the next sweep tries again.
            }
        }

        return deleted;
    }

    /// <summary>
    /// Elevated, refuses an entry in the data directory that is there and is not a plain file of one name inside it:
    /// what the database files must be before SQLite, which opens them by name, is let near them. Nothing otherwise.
    /// </summary>
    /// <param name="path">The entry; it may be missing.</param>
    internal static void RequirePlainOrAbsent(string path)
    {
        if (Guard(path, out var full) is { } root)
        {
            RefuseUnsafeEntry(full, root);
        }
    }

    /// <summary>
    /// Holds a folder as <see cref="Hold"/> does, when it is a plain folder that resolves to exactly the path given, so
    /// no link stands anywhere on the way to it either; null otherwise, which includes a path written with short (8.3)
    /// names. While the handle is held neither the folder nor any folder above it can be renamed or replaced, so what
    /// is done by name inside it is done there and nowhere a link points to (review 2026-12-16, H1).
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

    /// <summary>
    /// Opens a folder as the entry itself, shared for reading and writing but not for deleting: while it is open the
    /// folder cannot be renamed, removed or replaced, nor can any folder above it. Null when it is a link or a file.
    /// The access includes listing it, a data access, which is what makes the sharing binding on others.
    /// </summary>
    /// <param name="path">Full path of the folder.</param>
    internal static SafeFileHandle? Hold(string path)
    {
        var handle = CreateFileW(NativeLocalPath(path), ListDirectory | ReadAttributes | ReadControl | Synchronize,
            (uint)(FileShare.Read | FileShare.Write), IntPtr.Zero, OpenExistingDisposition,
            BackupSemantics | OpenReparsePoint, IntPtr.Zero);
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
            // A folder that cannot be looked at through its own handle is not one to use.
        }

        handle.Dispose();
        return null;
    }

    /// <summary>The DOS path a handle resolves to, every link taken out; null when it has none (a share, say).</summary>
    /// <param name="handle">An open file or folder.</param>
    internal static string? FinalPath(SafeFileHandle handle)
    {
        var buffer = new char[1024];
        var length = GetFinalPathNameByHandleW(handle, buffer, (uint)buffer.Length, 0);
        if (length >= buffer.Length)
        {
            // Too long for the first buffer: the answer is the length it needs, terminator included.
            buffer = new char[length];
            length = GetFinalPathNameByHandleW(handle, buffer, (uint)buffer.Length, 0);
        }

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

    /// <summary>
    /// The pinned data directory when <paramref name="path"/> lies in it, with the path made full; null - before the
    /// path is so much as looked at, when this process is not elevated - otherwise. A path not written inside the data
    /// directory that still leads there - written with a <c>\\?\</c> or <c>\??\</c> prefix, with a short (8.3) name, or
    /// through a link or a substituted drive - is refused (review 2026-12-17, L3): handed to System.IO, it would follow a
    /// link inside the data directory.
    /// </summary>
    private static ElevatedDataRoot? Guard(string path, out string full)
    {
        full = path;
        if (ElevatedDataRoot.Current is not { } root)
        {
            return null;
        }

        full = Path.GetFullPath(path);
        if (root.Contains(full))
        {
            return root;
        }

        return LeadsInto(full, root) ? throw new UnsafeDataPathException(path) : null;
    }

    /// <summary>
    /// Whether the path, or any folder on the way to it, resolves - its links, short names and prefixes taken out - into
    /// the data directory. Every step is asked, not only the nearest one that is there: a link inside the data directory
    /// may lead out of it again, and the path still goes through it. A step that is not there, or cannot be opened to
    /// tell, says nothing either way.
    /// </summary>
    private static bool LeadsInto(string full, ElevatedDataRoot root)
    {
        for (var candidate = full; !string.IsNullOrEmpty(candidate); candidate = Path.GetDirectoryName(candidate))
        {
            using var handle = CreateFileW(candidate, ReadAttributes | Synchronize, (uint)AnyAccess, IntPtr.Zero,
                OpenExistingDisposition, BackupSemantics, IntPtr.Zero);
            if (!handle.IsInvalid && FinalPath(handle) is { } final && root.Contains(final))
            {
                return true;
            }
        }

        return false;
    }

    private static string Parent(string fullPath) =>
        Path.GetDirectoryName(fullPath) ?? throw new UnsafeDataPathException(fullPath);

    /// <summary>The verified hold of a folder in the data directory; a missing one throws as System.IO would.</summary>
    private static SafeFileHandle HoldFolder(string directory, ElevatedDataRoot root)
    {
        if (!root.Contains(directory))
        {
            throw new UnsafeDataPathException(directory);
        }

        return HoldUnlinked(directory) ?? throw (EntryExists(directory)
            ? new UnsafeDataPathException(directory)
            : new DirectoryNotFoundException(new Win32Exception(ErrorPathNotFound).Message));
    }

    /// <summary>Whether there is an entry of that name, a link included, without following it.</summary>
    /// <param name="path">The entry.</param>
    internal static bool EntryExists(string path)
    {
        try
        {
            _ = File.GetAttributes(path);
            return true;
        }
        catch (Exception ex) when (ex is FileNotFoundException or DirectoryNotFoundException)
        {
            return false;
        }
    }

    private static SafeFileHandle OpenGuarded(
        string full, FileMode mode, FileAccess access, FileShare share, FileOptions options, ElevatedDataRoot root)
    {
        if ((access & FileAccess.Write) == 0 && mode is FileMode.Truncate or FileMode.CreateNew or FileMode.Create or
                FileMode.Append ||
            (access & FileAccess.Read) != 0 && mode == FileMode.Append)
        {
            throw new ArgumentException("the file mode does not go with the access asked for", nameof(mode));
        }

        var desired = ReadAttributes | Synchronize |
                      ((access & FileAccess.Read) != 0 ? GenericRead : 0) |
                      ((access & FileAccess.Write) != 0 ? GenericWrite : 0) |
                      ((options & FileOptions.DeleteOnClose) != 0 ? DeleteAccess : 0);

        // Never CREATE_ALWAYS or TRUNCATE_EXISTING: nothing is cut short before the checks.
        var disposition = mode switch
        {
            FileMode.CreateNew => CreateNewDisposition,
            FileMode.Open or FileMode.Truncate => OpenExistingDisposition,
            FileMode.Create or FileMode.OpenOrCreate or FileMode.Append => OpenAlwaysDisposition,
            _ => throw new ArgumentOutOfRangeException(nameof(mode)),
        };

        // A file is created only beside its held, verified folder, so it cannot appear anywhere a link points to.
        using var folder = HoldFolder(Parent(full), root);
        var handle = OpenVerified(full, desired, share & ~FileShare.Inheritable, disposition, (uint)options, root);
        try
        {
            if (mode is FileMode.Create or FileMode.Truncate)
            {
                Truncate(handle, full);
            }

            return handle;
        }
        catch
        {
            handle.Dispose();
            throw;
        }
    }

    /// <summary>
    /// Opens one existing local file as itself, even outside an elevated data root. The caller holds
    /// its unlinked parent. A second name, redirect or different final path refuses the read.
    /// </summary>
    internal static SafeFileHandle OpenUnlinkedReadHandle(string full) =>
        OpenVerified(full, GenericRead | ReadAttributes | Synchronize, FileShare.Read,
            OpenExistingDisposition, 0, root: null);

    // The OCR inventory includes deep frozen-library and license paths. Keep
    // canonical comparisons on the original drive path, extending only the
    // native open, just as System.IO does for long local paths.
    private static string NativeLocalPath(string path) =>
        path.Length >= 248 && path[1] == ':' && Path.IsPathFullyQualified(path)
            ? @"\\?\" + path : path;

    /// <summary>Opens an entry as itself and verifies its one name against the given root or exact path.</summary>
    private static SafeFileHandle OpenVerified(
        string full, uint desiredAccess, FileShare share, uint disposition, uint flags, ElevatedDataRoot? root)
    {
        var handle = CreateFileW(root is null ? NativeLocalPath(full) : full, desiredAccess, (uint)share,
            IntPtr.Zero, disposition, flags | OpenReparsePoint, IntPtr.Zero);
        if (handle.IsInvalid)
        {
            var error = Marshal.GetLastPInvokeError();
            handle.Dispose();
            throw Failure(error, full);
        }

        try
        {
            Verify(handle, full, root);
            return handle;
        }
        catch
        {
            handle.Dispose();
            throw;
        }
    }

    /// <summary>When something is there, it must be a plain file of one name in the data directory.</summary>
    private static void RefuseUnsafeEntry(string full, ElevatedDataRoot root)
    {
        // Attributes alone: no sharing check, so a file held open elsewhere is still looked at.
        var handle = CreateFileW(full, ReadAttributes | Synchronize, (uint)AnyAccess, IntPtr.Zero,
            OpenExistingDisposition, BackupSemantics | OpenReparsePoint, IntPtr.Zero);
        if (handle.IsInvalid)
        {
            var error = Marshal.GetLastPInvokeError();
            handle.Dispose();
            if (error is ErrorFileNotFound or ErrorPathNotFound)
            {
                return;
            }

            throw Failure(error, full);
        }

        using (handle)
        {
            if (File.GetAttributes(handle).HasFlag(FileAttributes.Directory))
            {
                throw new UnsafeDataPathException(full);
            }

            Verify(handle, full, root);
        }
    }

    /// <summary>One name only, inside the pinned root or exactly at the caller's held local path.</summary>
    private static void Verify(SafeFileHandle handle, string full, ElevatedDataRoot? root)
    {
        if (File.GetAttributes(handle).HasFlag(FileAttributes.ReparsePoint) || LinkCount(handle, full) > 1 ||
            FinalPath(handle) is not { } final ||
            !(root?.Contains(final) ?? string.Equals(full, final, StringComparison.OrdinalIgnoreCase)))
        {
            throw new UnsafeDataPathException(full);
        }
    }

    private static uint LinkCount(SafeFileHandle handle, string full)
    {
        // FILE_STANDARD_INFO: AllocationSize, EndOfFile, NumberOfLinks, DeletePending, Directory.
        var information = new byte[24];
        if (!GetFileInformationByHandleEx(handle, FileStandardInfoClass, information, (uint)information.Length))
        {
            throw Failure(Marshal.GetLastPInvokeError(), full);
        }

        return BitConverter.ToUInt32(information, 16);
    }

    private static void Truncate(SafeFileHandle handle, string full)
    {
        var endOfFile = new byte[sizeof(long)];
        if (!SetFileInformationByHandle(handle, FileEndOfFileInfoClass, endOfFile, (uint)endOfFile.Length))
        {
            throw Failure(Marshal.GetLastPInvokeError(), full);
        }
    }

    /// <summary>Deletes through the handle: the name goes at once (POSIX semantics) where the file system allows it.</summary>
    private static void MarkForDeletion(SafeFileHandle handle, string full)
    {
        var status = NtSetInformationFile(handle, out _, BitConverter.GetBytes(DispositionDelete | DispositionPosixSemantics),
            sizeof(uint), FileDispositionInformationExClass);
        if (status < 0 && RtlNtStatusToDosError(status) is 1 or 50 or 87 or 124)
        {
            // An older system or a file system without the extended form: the classic one.
            status = NtSetInformationFile(handle, out _, [1], 1, FileDispositionInformationClass);
        }

        if (status < 0)
        {
            throw Failure(RtlNtStatusToDosError(status), full);
        }
    }

    /// <summary>Renames through the handle to a bare name: in the file's own folder, or in <paramref name="folder"/>.</summary>
    private static void Rename(SafeFileHandle handle, SafeFileHandle? folder, string name, bool replace, string full) =>
        Check(SetName(handle, FileRenameInformationClass, replace ? 1u : 0u, folder, name), full);

    /// <summary>
    /// Renames through the handle to a bare name, replacing what has that name in one step: with POSIX semantics where
    /// the file system has the extended form, so a reader holding the replaced file open with deletion shared does not
    /// stand in the way; with the classic form otherwise.
    /// </summary>
    private static void ReplaceName(SafeFileHandle handle, SafeFileHandle? folder, string name, string full)
    {
        var status = SetName(handle, FileRenameInformationExClass, RenameReplaceIfExists | RenamePosixSemantics, folder,
            name);
        if (status < 0 && RtlNtStatusToDosError(status) is 1 or 50 or 87 or 124)
        {
            status = SetName(handle, FileRenameInformationClass, 1, folder, name);
        }

        Check(status, full);
    }

    /// <summary>
    /// Removes one name of a file, a file with more than one included, when it is a plain file in the data directory;
    /// best effort. What a failed <see cref="Replace"/> uses to take the backup name it gave away again.
    /// </summary>
    private static void Unlink(string full, ElevatedDataRoot root)
    {
        using var handle = CreateFileW(full, DeleteAccess | ReadAttributes | Synchronize, (uint)AnyAccess, IntPtr.Zero,
            OpenExistingDisposition, OpenReparsePoint, IntPtr.Zero);
        try
        {
            var attributes = handle.IsInvalid ? FileAttributes.ReparsePoint : File.GetAttributes(handle);
            if ((attributes & (FileAttributes.ReparsePoint | FileAttributes.Directory)) == 0 &&
                FinalPath(handle) is { } final && root.Contains(final))
            {
                MarkForDeletion(handle, full);
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            // The replaced file then keeps a second name, which a later elevated read refuses: never a wrong deletion.
        }
    }

    /// <summary>
    /// NtSetInformationFile with FILE_RENAME_INFORMATION(_EX) or FILE_LINK_INFORMATION, which share one layout:
    /// ReplaceIfExists or the flags, RootDirectory, FileNameLength, FileName. The name is bare: in the file's own folder
    /// when <paramref name="folder"/> is null, otherwise resolved from that folder's handle, never from a path.
    /// </summary>
    private static int SetName(SafeFileHandle handle, int informationClass, uint flags, SafeFileHandle? folder, string name)
    {
        var bytes = Encoding.Unicode.GetBytes(name);
        var lengthOffset = 2 * IntPtr.Size;
        var nameOffset = lengthOffset + sizeof(uint);
        var structure = (nameOffset + sizeof(char) + IntPtr.Size - 1) / IntPtr.Size * IntPtr.Size;
        var information = new byte[structure + bytes.Length];
        BitConverter.TryWriteBytes(information.AsSpan(0), flags);
        BitConverter.TryWriteBytes(information.AsSpan(lengthOffset), (uint)bytes.Length);
        bytes.CopyTo(information, nameOffset);
        var added = false;
        try
        {
            if (folder is not null)
            {
                folder.DangerousAddRef(ref added);
                var value = folder.DangerousGetHandle();
                _ = IntPtr.Size == sizeof(long)
                    ? BitConverter.TryWriteBytes(information.AsSpan(IntPtr.Size), value.ToInt64())
                    : BitConverter.TryWriteBytes(information.AsSpan(IntPtr.Size), value.ToInt32());
            }

            return NtSetInformationFile(handle, out _, information, (uint)information.Length, informationClass);
        }
        finally
        {
            if (added)
            {
                folder!.DangerousRelease();
            }
        }
    }

    private static void Check(int status, string full)
    {
        if (status < 0)
        {
            throw Failure(RtlNtStatusToDosError(status), full);
        }
    }

    /// <summary>The exception System.IO raises for the same error, with the error in its HResult.</summary>
    private static Exception Failure(int error, string full)
    {
        var message = new Win32Exception(error).Message;
        return error switch
        {
            ErrorFileNotFound => new FileNotFoundException(message, full),
            ErrorPathNotFound => new DirectoryNotFoundException(message),
            ErrorAccessDenied => new UnauthorizedAccessException(message),
            _ => new IOException(message, unchecked((int)0x8007_0000 | error)),
        };
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct IoStatusBlock
    {
        public IntPtr Status;
        public UIntPtr Information;
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
    private static extern SafeFileHandle CreateFileW(
        string fileName,
        uint desiredAccess,
        uint shareMode,
        IntPtr securityAttributes,
        uint creationDisposition,
        uint flagsAndAttributes,
        IntPtr templateFile);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
    private static extern uint GetFinalPathNameByHandleW(SafeFileHandle file, char[] path, uint length, uint flags);

    [DllImport("kernel32.dll", ExactSpelling = true, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetFileInformationByHandleEx(
        SafeFileHandle file, int informationClass, [Out] byte[] information, uint length);

    [DllImport("kernel32.dll", ExactSpelling = true, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetFileInformationByHandle(
        SafeFileHandle file, int informationClass, byte[] information, uint length);

    [DllImport("ntdll.dll", ExactSpelling = true)]
    private static extern int NtSetInformationFile(
        SafeFileHandle file, out IoStatusBlock status, byte[] information, uint length, int informationClass);

    [DllImport("ntdll.dll", ExactSpelling = true)]
    private static extern int RtlNtStatusToDosError(int status);
}
