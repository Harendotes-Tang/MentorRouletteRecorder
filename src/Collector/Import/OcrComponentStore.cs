using System.Buffers.Binary;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text.Json;
using MentorRecorder.Collector.Export;
using MentorRecorder.Collector.Storage;
using MentorRecorder.Collector.Update;
using Microsoft.Win32.SafeHandles;

namespace MentorRecorder.Collector.Import;

/// <summary>
/// The same embedded inventory controls offline imports, downloads and legacy installation reuse.
/// Roots returned to Desktop contain an ocr directory. A cache hit is verified for each batch.
/// </summary>
internal sealed class OcrComponentStore
{
    private const string CacheFolder = "ocr-runtime";
    private const string ManifestName = "OCR-DEPENDENCIES.json";
    private static readonly Inventory Pinned = Inventory.Load();
    private readonly string _applicationRoot;
    private readonly string _cacheRoot;
    private readonly Inventory _inventory;

    internal OcrComponentStore(string applicationRoot, string dataRoot)
        : this(applicationRoot, dataRoot, Pinned)
    {
    }

    // Tests supply a small trusted inventory instead of redistributing the runtime.
    internal OcrComponentStore(string applicationRoot, string dataRoot, ReadOnlyMemory<byte> testManifest)
        : this(applicationRoot, dataRoot, new Inventory(testManifest))
    {
    }

    private OcrComponentStore(string applicationRoot, string dataRoot, Inventory inventory)
    {
        _applicationRoot = Path.TrimEndingDirectorySeparator(applicationRoot);
        _cacheRoot = Path.Combine(dataRoot, CacheFolder, inventory.Key);
        _inventory = inventory;
    }

    internal static string PrepareCache(string dataRoot)
    {
        var path = Path.Combine(dataRoot, CacheFolder);
        using var held = HoldLocalDirectory(path, create: true);
        return Path.GetFullPath(path);
    }

    internal static bool VerifyDirectory(string ocrDirectory, CancellationToken token) =>
        Pinned.Verify(ocrDirectory, token);

    internal string? Probe(CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        try
        {
            using var cache = HoldLocalDirectory(_cacheRoot);
            if (Directory.EnumerateDirectories(_cacheRoot, ".install-*").Any())
            {
                using var lease = AcquireLease();
                SweepInterruptedInstalls(token);
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidDataException or ArgumentException)
        {
            // A missing, busy or read-only cache must not prevent offline verification.
        }
        foreach (var root in new[] { _applicationRoot, _cacheRoot })
        {
            if (_inventory.Verify(Path.Combine(root, "ocr"), token))
            {
                return Path.GetFullPath(root);
            }
        }
        return null;
    }

    internal string Install(string zipPath, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        var path = LocalPath(zipPath);
        using var parent = HoldLocalDirectory(Path.GetDirectoryName(path) ?? throw new InvalidDataException());
        using var fileHandle = DataRootFile.OpenUnlinkedReadHandle(path);
        using var file = new FileStream(fileHandle, FileAccess.Read);
        CheckDirectoryBounds(file, _inventory.Files.Count);
        using var zip = new ZipArchive(file, ZipArchiveMode.Read);
        using var cache = HoldLocalDirectory(_cacheRoot, create: true);
        using var lease = AcquireLease();
        SweepInterruptedInstalls(token);
        var staging = Path.Combine(_cacheRoot, ".install-" + Guid.NewGuid().ToString("N"));
        var target = Path.Combine(_cacheRoot, "ocr");
        try
        {
            Extract(zip, staging, token);
            if (!_inventory.Verify(staging, token))
            {
                throw new InvalidDataException("OCR component verification failed.");
            }
            if (!_inventory.Verify(target, token))
            {
                token.ThrowIfCancellationRequested();
                Promote(staging, target);
            }
            return Path.GetFullPath(_cacheRoot);
        }
        finally
        {
            RemoveTemporaryDirectory(staging);
        }
    }

    private FileStream AcquireLease() => new(Path.Combine(_cacheRoot, ".install.lock"), FileMode.CreateNew,
        FileAccess.Write, FileShare.None, 1, FileOptions.DeleteOnClose);

    // Both the containing folder and its installation lease are held. Never sweep another
    // manifest's version, a live writer's staging folder, or an arbitrary user directory.
    private void SweepInterruptedInstalls(CancellationToken token)
    {
        const string prefix = ".install-";
        var target = Path.Combine(_cacheRoot, "ocr");
        foreach (var entry in new DirectoryInfo(_cacheRoot).EnumerateDirectories(prefix + "*"))
        {
            token.ThrowIfCancellationRequested();
            var old = entry.Name.EndsWith(".old", StringComparison.Ordinal);
            var name = old ? entry.Name[..^4] : entry.Name;
            if (!name.StartsWith(prefix, StringComparison.Ordinal) || name.Length != prefix.Length + 32 ||
                !Guid.TryParseExact(name.AsSpan(prefix.Length), "N", out _) ||
                (entry.Attributes & FileAttributes.ReparsePoint) != 0)
            {
                continue;
            }
            // A crash between the two renames can leave the only intact
            // inventory in staging, especially when replacing a damaged copy.
            // Recheck either candidate before recovery, regardless of enumeration order.
            if (!DataRootFile.EntryExists(target) && _inventory.Verify(entry.FullName, token))
            {
                Directory.Move(entry.FullName, target);
                continue;
            }
            if (old && _inventory.Verify(entry.FullName, token) && !_inventory.Verify(target, token))
            {
                // Do not overwrite a present target during a read-only probe.
                continue;
            }
            RemoveTemporaryDirectory(entry.FullName);
        }
    }

    // The producer emits a classic single-volume ZIP without a comment. Bound its central
    // directory before ZipArchive materializes the entry collection, even for a bogus count.
    private static void CheckDirectoryBounds(FileStream file, int count)
    {
        Span<byte> end = stackalloc byte[22];
        if (file.Length < end.Length || file.Length > OcrComponentDownload.MaxBytes)
        {
            throw new InvalidDataException();
        }
        file.Seek(-end.Length, SeekOrigin.End);
        file.ReadExactly(end);
        var size = BinaryPrimitives.ReadUInt32LittleEndian(end[12..]);
        var offset = BinaryPrimitives.ReadUInt32LittleEndian(end[16..]);
        if (BinaryPrimitives.ReadUInt32LittleEndian(end) != 0x06054b50 ||
            BinaryPrimitives.ReadUInt32LittleEndian(end[4..]) != 0 ||
            BinaryPrimitives.ReadUInt16LittleEndian(end[8..]) != count ||
            BinaryPrimitives.ReadUInt16LittleEndian(end[10..]) != count ||
            BinaryPrimitives.ReadUInt16LittleEndian(end[20..]) != 0 ||
            size > 1024 * 1024 || (long)offset + size != file.Length - end.Length)
        {
            throw new InvalidDataException();
        }
        file.Position = 0;
    }

    private void Extract(ZipArchive zip, string staging, CancellationToken token)
    {
        using var held = HoldLocalDirectory(staging, create: true);
        var remaining = new Dictionary<string, ExpectedFile>(_inventory.Files, StringComparer.Ordinal);
        var buffer = new byte[65536];
        foreach (var entry in zip.Entries)
        {
            token.ThrowIfCancellationRequested();
            var unixType = (entry.ExternalAttributes >> 16) & 0xf000;
            if (unixType is not (0 or 0x8000) ||
                (entry.ExternalAttributes & (int)(FileAttributes.Directory | FileAttributes.ReparsePoint)) != 0 ||
                !entry.FullName.StartsWith("ocr/", StringComparison.Ordinal) ||
                !remaining.Remove(entry.FullName[4..], out var expected) || entry.Length != expected.Bytes)
            {
                throw new InvalidDataException("Unexpected OCR archive entry.");
            }

            // Only the embedded manifest supplies destination paths and decompressed byte limits.
            var output = Path.Combine(staging, expected.Path);
            using var directory = HoldLocalDirectory(Path.GetDirectoryName(output)!, create: true);
            using var input = entry.Open();
            using var destination = DataRootFile.Open(output, FileMode.CreateNew, FileAccess.Write, FileShare.None);
            for (long copied = 0; copied < expected.Bytes;)
            {
                token.ThrowIfCancellationRequested();
                var length = (int)Math.Min(expected.Bytes - copied, buffer.Length);
                input.ReadExactly(buffer, 0, length);
                destination.Write(buffer, 0, length);
                copied += length;
            }
            if (input.ReadByte() != -1)
            {
                throw new InvalidDataException("Oversized OCR archive entry.");
            }
        }
        if (remaining.Count != 0)
        {
            throw new InvalidDataException("Incomplete OCR archive.");
        }
    }

    private static void Promote(string staging, string target)
    {
        string? old = null;
        if (DataRootFile.EntryExists(target))
        {
            if ((File.GetAttributes(target) & (FileAttributes.Directory | FileAttributes.ReparsePoint)) != FileAttributes.Directory)
            {
                throw new IOException("Unsafe OCR repair target.");
            }
            old = staging + ".old";
            Directory.Move(target, old);
        }
        try
        {
            Directory.Move(staging, target);
        }
        catch
        {
            if (old is not null)
            {
                Directory.Move(old, target);
            }
            throw;
        }
        if (old is not null)
        {
            RemoveTemporaryDirectory(old);
        }
    }

    private static void RemoveTemporaryDirectory(string path)
    {
        try
        {
            if (Directory.Exists(path))
            {
                DataRootFile.DeleteDirectory(path, recursive: true);
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            // A locked scratch directory is never considered by Probe.
        }
    }

    private static string LocalPath(string path)
    {
        if (!Path.IsPathFullyQualified(path) || !ExportPaths.IsLocalFilePath(path))
        {
            throw new InvalidDataException("Expected a local OCR component path.");
        }
        return Path.GetFullPath(path);
    }

    // Check ancestors from the volume down. Following a junction before checking the final
    // directory could otherwise contact a network share even during an offline probe.
    private static SafeFileHandle HoldLocalDirectory(string directory, bool create = false)
    {
        var path = LocalPath(directory);
        var current = Path.GetPathRoot(path)!;
        SafeFileHandle? held = null;
        try
        {
            foreach (var part in path[current.Length..].Split(Path.DirectorySeparatorChar, StringSplitOptions.RemoveEmptyEntries))
            {
                current = Path.Combine(current, part);
                if (create && !DataRootFile.EntryExists(current))
                {
                    Directory.CreateDirectory(current);
                }
                var next = DataRootFile.HoldUnlinked(current) ?? throw new IOException("Unsafe or missing OCR folder.");
                held?.Dispose();
                held = next;
            }
            return held ?? DataRootFile.HoldUnlinked(current) ?? throw new IOException("Missing local volume.");
        }
        catch
        {
            held?.Dispose();
            throw;
        }
    }

    private sealed record ExpectedFile(string Path, long Bytes, byte[] Sha256);

    private sealed class Inventory
    {
        internal readonly Dictionary<string, ExpectedFile> Files = new(StringComparer.Ordinal);
        private readonly HashSet<string> _directories = new(StringComparer.Ordinal);
        internal string Key { get; }

        internal static Inventory Load()
        {
            using var stream = typeof(OcrComponentStore).Assembly
                .GetManifestResourceStream("MentorRecorder.Collector.OcrManifest.json") ?? throw new InvalidDataException();
            var bytes = new byte[stream.Length];
            stream.ReadExactly(bytes);
            return new Inventory(bytes);
        }

        internal Inventory(ReadOnlyMemory<byte> manifest)
        {
            var hash = SHA256.HashData(manifest.Span);
            Key = Convert.ToHexString(hash)[..24];
            Files.Add(ManifestName, new ExpectedFile(ManifestName, manifest.Length, hash));
            using var json = JsonDocument.Parse(manifest);
            foreach (var file in json.RootElement.GetProperty("files").EnumerateArray())
            {
                var name = file.GetProperty("path").GetString()!;
                var bytes = file.GetProperty("bytes").GetInt64();
                var digest = Convert.FromHexString(file.GetProperty("sha256").GetString()!);
                if (name.Contains('\\') || name.Contains(':') || name.Split('/').Any(part => part is "" or "." or "..") ||
                    bytes < 0 || digest.Length != SHA256.HashSizeInBytes)
                {
                    throw new InvalidDataException("Invalid OCR inventory.");
                }
                Files.Add(name, new ExpectedFile(name, bytes, digest));
                for (var slash = name.IndexOf('/'); slash >= 0; slash = name.IndexOf('/', slash + 1))
                {
                    _directories.Add(name[..slash]);
                }
            }
        }

        internal bool Verify(string directory, CancellationToken token)
        {
            token.ThrowIfCancellationRequested();
            try
            {
                var remaining = new Dictionary<string, ExpectedFile>(Files, StringComparer.Ordinal);
                var folders = new Stack<DirectoryInfo>();
                folders.Push(new DirectoryInfo(LocalPath(directory)));
                while (folders.TryPop(out var folder))
                {
                    using var handle = HoldLocalDirectory(folder.FullName);
                    foreach (var entry in folder.EnumerateFileSystemInfos())
                    {
                        token.ThrowIfCancellationRequested();
                        var name = Path.GetRelativePath(directory, entry.FullName).Replace('\\', '/');
                        if ((entry.Attributes & FileAttributes.ReparsePoint) != 0)
                        {
                            return false;
                        }
                        if (entry is DirectoryInfo nested)
                        {
                            if (!_directories.Contains(name))
                            {
                                return false;
                            }
                            folders.Push(nested);
                            continue;
                        }
                        if (!remaining.Remove(name, out var expected))
                        {
                            return false;
                        }
                        using var fileHandle = DataRootFile.OpenUnlinkedReadHandle(entry.FullName);
                        using var input = new FileStream(fileHandle, FileAccess.Read);
                        if (input.Length != expected.Bytes || !SHA256.HashData(input).AsSpan().SequenceEqual(expected.Sha256))
                        {
                            return false;
                        }
                    }
                }
                token.ThrowIfCancellationRequested();
                return remaining.Count == 0;
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidDataException or ArgumentException)
            {
                return false;
            }
        }
    }
}
