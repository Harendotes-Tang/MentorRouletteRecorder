using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The one link-safe file helper of the data directory (docs/privacy-boundary.md section 4.4). Not elevated, or outside
/// the data directory, each call is the System.IO call of the same name. Elevated - here a folder pinned through the
/// test seam (<see cref="PinnedDataRoot"/>) - no operation reaches through a junction on the way, a link in an entry's
/// place or a second name of a file, and what such a link points to is left exactly as it was; plain files and folders
/// behave as System.IO's would.
/// </summary>
public sealed class DataRootFileTests
{
    /// <summary>Every operation of the helper, each aimed at <c>&lt;folder&gt;\a.txt</c> or the folder itself.</summary>
    public static TheoryData<string> Operations() => new()
    {
        "open-read", "open-write", "open-append", "open-create-new", "open-handle", "read-text", "read-lines",
        "read-bytes", "write-text", "write-bytes", "set-time", "delete", "move", "create-directory", "get-files",
        "delete-files", "copy", "replace", "get-directories", "delete-directory",
    };

    [Theory]
    [MemberData(nameof(Operations))]
    public void ElevatedNoOperationReachesThroughAJunctionedFolder(string operation)
    {
        using var root = new PinnedDataRoot("DataRootFile");
        File.WriteAllText(Path.Combine(root.Protected, "a.txt"), "protected");
        var before = root.ProtectedContents();
        var stamp = File.GetLastWriteTimeUtc(Path.Combine(root.Protected, "a.txt"));
        Junction.Create(root.Combine("folder"), root.Protected);

        var refused = Assert.Throws<UnsafeDataPathException>(() => Run(operation, root.Combine("folder")));

        Assert.Equal("startup.elevated_data_dir_unsafe", refused.Text.Key);
        Assert.Equal(before, root.ProtectedContents());
        Assert.Equal(stamp, File.GetLastWriteTimeUtc(Path.Combine(root.Protected, "a.txt")));
        Assert.Empty(Directory.GetDirectories(root.Protected));
    }

    [Theory]
    [MemberData(nameof(Operations))]
    public void ElevatedNoOperationReachesThroughAJunctionFurtherUp(string operation)
    {
        using var root = new PinnedDataRoot("DataRootFile");
        Directory.CreateDirectory(Path.Combine(root.Protected, "inner"));
        File.WriteAllText(Path.Combine(root.Protected, "inner", "a.txt"), "protected");
        var before = root.ProtectedContents();
        Junction.Create(root.Combine("up"), root.Protected);

        Assert.Throws<UnsafeDataPathException>(() => Run(operation, root.Combine("up", "inner")));

        Assert.Equal(before, root.ProtectedContents());
        Assert.Equal(new[] { Path.Combine(root.Protected, "inner") },
            Directory.GetDirectories(root.Protected, "*", SearchOption.AllDirectories));
    }

    [Theory]
    [InlineData("open-read")]
    [InlineData("open-write")]
    [InlineData("open-append")]
    [InlineData("open-handle")]
    [InlineData("read-text")]
    [InlineData("read-lines")]
    [InlineData("read-bytes")]
    [InlineData("write-text")]
    [InlineData("write-bytes")]
    [InlineData("set-time")]
    [InlineData("delete")]
    [InlineData("move")]
    [InlineData("copy")]
    [InlineData("replace")]
    public void ElevatedASecondNameOfAProtectedFileIsRefused(string operation)
    {
        using var root = new PinnedDataRoot("DataRootFile");
        var target = Path.Combine(root.Protected, "a.txt");
        File.WriteAllText(target, "protected");
        Directory.CreateDirectory(root.Combine("folder"));
        HardLink.Create(root.Combine("folder", "a.txt"), target);
        var before = root.ProtectedContents();
        var stamp = File.GetLastWriteTimeUtc(target);

        Assert.Throws<UnsafeDataPathException>(() => Run(operation, root.Combine("folder")));

        Assert.Equal(before, root.ProtectedContents());
        Assert.Equal(stamp, File.GetLastWriteTimeUtc(target));
        Assert.True(File.Exists(root.Combine("folder", "a.txt")));
    }

    [Fact]
    public void ElevatedADestinationThatIsASecondNameIsNotReplaced()
    {
        using var root = new PinnedDataRoot("DataRootFile");
        var target = Path.Combine(root.Protected, "b.txt");
        File.WriteAllText(target, "protected");
        File.WriteAllText(root.Combine("a.txt"), "mine");
        HardLink.Create(root.Combine("b.txt"), target);

        Assert.Throws<UnsafeDataPathException>(() => DataRootFile.Move(root.Combine("a.txt"), root.Combine("b.txt"), overwrite: true));
        Assert.Throws<UnsafeDataPathException>(() => DataRootFile.Copy(root.Combine("a.txt"), root.Combine("b.txt"), overwrite: true));
        Assert.Throws<UnsafeDataPathException>(() =>
            DataRootFile.Replace(root.Combine("a.txt"), root.Combine("b.txt"), root.Combine("b.bak")));

        Assert.Equal("mine", File.ReadAllText(root.Combine("a.txt")));
        Assert.Equal("protected", File.ReadAllText(root.Combine("b.txt")));
    }

    [Fact]
    public void ElevatedNothingMovesOutOfTheDataDirectoryOrIntoIt()
    {
        using var root = new PinnedDataRoot("DataRootFile");
        File.WriteAllText(root.Combine("a.txt"), "mine");
        var outside = Path.Combine(root.Protected, "b.txt");
        File.WriteAllText(outside, "protected");

        Assert.Throws<UnsafeDataPathException>(() => DataRootFile.Move(root.Combine("a.txt"), Path.Combine(root.Protected, "a.txt")));
        Assert.Throws<UnsafeDataPathException>(() => DataRootFile.Move(outside, root.Combine("b.txt")));
        Assert.Throws<UnsafeDataPathException>(() =>
            DataRootFile.Replace(outside, root.Combine("a.txt"), root.Combine("a.bak")));
        Assert.Throws<UnsafeDataPathException>(() =>
            DataRootFile.Replace(root.Combine("a.txt"), outside, Path.Combine(root.Protected, "b.bak")));
        Assert.Throws<UnsafeDataPathException>(() =>
            DataRootFile.Replace(root.Combine("b.new"), root.Combine("a.txt"), Path.Combine(root.Protected, "a.bak")));
        Assert.Equal("mine", File.ReadAllText(root.Combine("a.txt")));
        Assert.Equal("protected", File.ReadAllText(outside));
        Assert.False(File.Exists(root.Combine("a.bak")));
        Assert.False(File.Exists(Path.Combine(root.Protected, "a.bak")));

        Assert.True(File.Exists(root.Combine("a.txt")));
        Assert.True(File.Exists(outside));
        Assert.False(File.Exists(root.Combine("b.txt")));
    }

    [Fact]
    public void ElevatedEntriesThatAreNotPlainFilesAreRefusedBeforeSqliteIsLetNearThem()
    {
        using var root = new PinnedDataRoot("DataRootFile");
        var target = Path.Combine(root.Protected, "a.db");
        File.WriteAllText(target, "protected");
        Junction.Create(root.Combine("junction.db"), root.Protected);
        HardLink.Create(root.Combine("linked.db"), target);
        Directory.CreateDirectory(root.Combine("folder.db"));
        File.WriteAllText(root.Combine("plain.db"), "mine");

        DataRootFile.RequirePlainOrAbsent(root.Combine("plain.db"));
        DataRootFile.RequirePlainOrAbsent(root.Combine("missing.db"));
        Assert.Throws<UnsafeDataPathException>(() => DataRootFile.RequirePlainOrAbsent(root.Combine("junction.db")));
        Assert.Throws<UnsafeDataPathException>(() => DataRootFile.RequirePlainOrAbsent(root.Combine("linked.db")));
        Assert.Throws<UnsafeDataPathException>(() => DataRootFile.RequirePlainOrAbsent(root.Combine("folder.db")));
    }

    [Fact]
    public void ElevatedPlainFilesAndFoldersBehaveAsSystemIoDoes()
    {
        using var root = new PinnedDataRoot("DataRootFile");
        var folder = root.Combine("a", "b", "c");
        DataRootFile.CreateDirectory(folder);
        DataRootFile.CreateDirectory(folder);
        Assert.True(Directory.Exists(folder));

        var file = Path.Combine(folder, "text.txt");
        DataRootFile.WriteAllText(file, "one\r\ntwo");
        Assert.Equal("one\r\ntwo", DataRootFile.ReadAllText(file));
        Assert.Equal(new[] { "one", "two" }, DataRootFile.ReadAllLines(file));
        Assert.Equal(new byte[] { (byte)'o', (byte)'n', (byte)'e' }, DataRootFile.ReadAllBytes(file)[..3]);

        // Create truncates, Append adds at the end, CreateNew refuses an existing file as System.IO does.
        DataRootFile.WriteAllBytes(file, new byte[] { 1, 2, 3, 4 });
        DataRootFile.WriteAllBytes(file, new byte[] { 9 });
        using (var append = DataRootFile.Open(file, FileMode.Append, FileAccess.Write, FileShare.ReadWrite))
        {
            append.WriteByte(8);
        }

        Assert.Equal(new byte[] { 9, 8 }, File.ReadAllBytes(file));
        var exists = Assert.ThrowsAny<IOException>(() =>
            DataRootFile.Open(file, FileMode.CreateNew, FileAccess.Write, FileShare.None).Dispose());
        Assert.IsNotType<UnsafeDataPathException>(exists);
        Assert.Throws<FileNotFoundException>(() =>
            DataRootFile.Open(Path.Combine(folder, "missing"), FileMode.Open, FileAccess.Read, FileShare.Read));
        Assert.Throws<DirectoryNotFoundException>(() =>
            DataRootFile.Open(root.Combine("missing", "x"), FileMode.Open, FileAccess.Read, FileShare.Read));
        Assert.Throws<ArgumentException>(() =>
            DataRootFile.Open(file, FileMode.Append, FileAccess.ReadWrite, FileShare.None));
        using (var handle = DataRootFile.OpenHandle(file, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.ReadWrite))
        {
            Assert.Equal(2, RandomAccess.GetLength(handle));
        }

        var stamp = new DateTime(2026, 1, 2, 3, 4, 5, DateTimeKind.Utc);
        DataRootFile.SetLastWriteTimeUtc(file, stamp);
        Assert.Equal(stamp, File.GetLastWriteTimeUtc(file));

        // Moves within a folder and across folders; overwrite as System.IO has it.
        var other = Path.Combine(folder, "other.txt");
        File.WriteAllText(other, "other");
        Assert.ThrowsAny<IOException>(() => DataRootFile.Move(file, other));
        DataRootFile.Move(file, other, overwrite: true);
        Assert.False(File.Exists(file));
        Assert.Equal(new byte[] { 9, 8 }, File.ReadAllBytes(other));
        var moved = root.Combine("a", "moved.txt");
        DataRootFile.Move(other, moved);
        Assert.True(File.Exists(moved));
        Assert.Throws<FileNotFoundException>(() => DataRootFile.Move(other, file));

        // A probe that deletes itself, as the log folder's is.
        using (var probe = DataRootFile.Open(Path.Combine(folder, "probe"), FileMode.CreateNew, FileAccess.Write,
                   FileShare.None, 1, FileOptions.DeleteOnClose))
        {
            probe.WriteByte(0);
        }

        Assert.False(File.Exists(Path.Combine(folder, "probe")));

        File.WriteAllText(Path.Combine(folder, "keep.log"), "k");
        File.WriteAllText(Path.Combine(folder, "drop.log"), "d");
        Assert.Equal(2, DataRootFile.GetFiles(folder, "*.log").Length);
        var deleted = DataRootFile.DeleteFiles(folder, "*.log", files => files.Where(f => f.Name == "drop.log"));
        Assert.Equal(new[] { Path.Combine(folder, "drop.log") }, deleted);
        DataRootFile.Delete(Path.Combine(folder, "keep.log"));
        DataRootFile.Delete(Path.Combine(folder, "keep.log"));
        Assert.Empty(Directory.GetFiles(folder));
        Assert.Throws<DirectoryNotFoundException>(() => DataRootFile.Delete(root.Combine("missing", "x")));

        // Copies and replacements as System.IO has them: no overwrite unless asked, the replaced file kept aside.
        var source = Path.Combine(folder, "source.txt");
        var copy = Path.Combine(folder, "copy.txt");
        File.WriteAllText(source, "first");
        DataRootFile.Copy(source, copy);
        Assert.Equal("first", File.ReadAllText(copy));
        File.WriteAllText(source, "second");
        Assert.IsNotType<UnsafeDataPathException>(Assert.ThrowsAny<IOException>(() => DataRootFile.Copy(source, copy)));
        DataRootFile.Copy(source, copy, overwrite: true);
        Assert.Equal("second", File.ReadAllText(copy));
        File.WriteAllText(source, "third");
        DataRootFile.Replace(source, copy, Path.Combine(folder, "copy.bak"));
        Assert.False(File.Exists(source));
        Assert.Equal("third", File.ReadAllText(copy));
        Assert.Equal("second", File.ReadAllText(Path.Combine(folder, "copy.bak")));
        Assert.Throws<FileNotFoundException>(() => DataRootFile.Replace(source, copy, Path.Combine(folder, "other.bak")));
        Assert.Equal("third", File.ReadAllText(copy));

        // Folders are listed and deleted as System.IO has it, never the data directory itself.
        Assert.Equal(new[] { root.Combine("a", "b") }, DataRootFile.GetDirectories(root.Combine("a")));
        Assert.IsNotType<UnsafeDataPathException>(Assert.ThrowsAny<IOException>(() => DataRootFile.DeleteDirectory(folder)));
        DataRootFile.DeleteDirectory(root.Combine("a", "b"), recursive: true);
        Assert.False(Directory.Exists(root.Combine("a", "b")));
        Directory.CreateDirectory(root.Combine("a", "empty"));
        DataRootFile.DeleteDirectory(root.Combine("a", "empty"));
        Assert.False(Directory.Exists(root.Combine("a", "empty")));
        Assert.Throws<DirectoryNotFoundException>(() => DataRootFile.DeleteDirectory(root.Combine("a", "missing")));
        Assert.Throws<UnsafeDataPathException>(() => DataRootFile.DeleteDirectory(root.Path, recursive: true));
        Assert.True(Directory.Exists(root.Path));
    }

    /// <summary>
    /// Elevated, a replacement first gives the replaced file the backup name as a second name and then lets the new file
    /// take its name in one rename by handle: the name is never empty - a process ended in between used to leave the
    /// shared calibration's <c>state.json</c> missing, which reads as nothing ever decided - and the caller's backup is the
    /// replaced file, under a name of its own once the rename is done. Across folders too. A rename that fails takes the
    /// backup name away again and leaves both files as they were.
    /// </summary>
    [Fact]
    public void ElevatedAReplacedFileKeepsItsNameUntilTheNewOneTakesIt()
    {
        using var root = new PinnedDataRoot("DataRootFile");
        var folder = Directory.CreateDirectory(root.Combine("state")).FullName;
        var source = Path.Combine(folder, "state.json.tmp");
        var destination = Path.Combine(folder, "state.json");
        var backup = root.Combine("state.json.unreadable");
        File.WriteAllText(source, "new");
        File.WriteAllText(destination, "old");
        string? between = null;
        DataRootFile.BetweenReplaceSteps = () => between = File.Exists(destination) ? File.ReadAllText(destination) : null;
        try
        {
            DataRootFile.Replace(source, destination, backup);
        }
        finally
        {
            DataRootFile.BetweenReplaceSteps = null;
        }

        Assert.Equal("old", between);
        Assert.False(File.Exists(source));
        Assert.Equal("new", DataRootFile.ReadAllText(destination));
        Assert.Equal("old", DataRootFile.ReadAllText(backup));

        File.WriteAllText(source, "newer");
        var refusedBackup = Path.Combine(folder, "state.json.refused");
        FileStream? reader = null;
        DataRootFile.BetweenReplaceSteps = () =>
            reader = new FileStream(destination, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
        try
        {
            var failed = Record.Exception(() => DataRootFile.Replace(source, destination, refusedBackup));
            Assert.True(failed is IOException or UnauthorizedAccessException, failed?.ToString() ?? "replaced");
        }
        finally
        {
            DataRootFile.BetweenReplaceSteps = null;
            reader?.Dispose();
        }

        Assert.False(File.Exists(refusedBackup));
        Assert.Equal("new", DataRootFile.ReadAllText(destination));
        Assert.Equal("newer", DataRootFile.ReadAllText(source));
    }

    /// <summary>
    /// Elevated, a path is in the data directory by where it leads, not only by how it is written (review 2026-12-17, L3):
    /// written with a <c>\\?\</c> or <c>\??\</c> prefix, through a link from elsewhere into the data directory, or with a
    /// short (8.3) name of it - where the volume makes them; E: on the development machine does not, and the link row
    /// resolves the same way - it is refused, never handed to System.IO, which would follow a junction inside the data
    /// directory. A folder that only looks alike is elsewhere, as before.
    /// </summary>
    [Fact]
    public void ElevatedAnotherSpellingOfTheDataDirectoryIsRefusedNotFollowed()
    {
        using var root = new PinnedDataRoot("DataRootFile");
        File.WriteAllText(Path.Combine(root.Protected, "a.txt"), "protected");
        var before = root.ProtectedContents();
        Junction.Create(root.Combine("folder"), root.Protected);
        using var outside = new TempDirectory("DataRootFile");
        Junction.Create(outside.Combine("alias"), root.Path);
        var spellings = new List<string>
        {
            @"\\?\" + root.Combine("folder", "a.txt"),
            @"\??\" + root.Combine("folder", "a.txt"),
            Path.Combine(outside.Combine("alias"), "folder", "a.txt"),
        };
        if (ShortPath(root.Path) is { } shortRoot && !string.Equals(shortRoot, root.Path, StringComparison.OrdinalIgnoreCase))
        {
            spellings.Add(Path.Combine(shortRoot, "folder", "a.txt"));
        }

        foreach (var spelling in spellings)
        {
            Assert.True(DataRootFile.IsGuarded(spelling), spelling);
            Assert.Throws<UnsafeDataPathException>(() => DataRootFile.WriteAllText(spelling, "written"));
            Assert.Throws<UnsafeDataPathException>(() => DataRootFile.ReadAllText(spelling));
            Assert.Throws<UnsafeDataPathException>(() => DataRootFile.Delete(spelling));
        }

        Assert.Equal(before, root.ProtectedContents());
        Assert.False(DataRootFile.IsGuarded(root.Path + "-other"));
        Assert.False(DataRootFile.IsGuarded(outside.Combine("plain.txt")));
    }

    [Fact]
    public void ElevatedAFolderHoldingALinkIsNotDeletedThroughIt()
    {
        using var root = new PinnedDataRoot("DataRootFile");
        File.WriteAllText(Path.Combine(root.Protected, "a.txt"), "protected");
        var before = root.ProtectedContents();
        var folder = root.Combine("session");
        Directory.CreateDirectory(folder);
        File.WriteAllText(Path.Combine(folder, "mine.txt"), "mine");
        Junction.Create(Path.Combine(folder, "linked"), root.Protected);

        Assert.Throws<UnsafeDataPathException>(() => DataRootFile.DeleteDirectory(folder, recursive: true));

        Assert.Equal(before, root.ProtectedContents());
        Assert.True(Directory.Exists(Path.Combine(folder, "linked")));
    }

    [Fact]
    public void NotElevatedOrOutsideTheDataDirectoryEveryCallIsTheSystemIoCall()
    {
        using var temp = new TempDirectory("DataRootFile");
        var target = Directory.CreateDirectory(temp.Combine("target")).FullName;
        Junction.Create(temp.Combine("through"), target);

        // Not elevated: a junction is followed, as it always was.
        Assert.False(DataRootFile.IsGuarded(temp.Combine("through", "a.txt")));
        DataRootFile.WriteAllText(temp.Combine("through", "a.txt"), "followed");
        DataRootFile.CreateDirectory(temp.Combine("through", "made"));
        Assert.Equal("followed", File.ReadAllText(Path.Combine(target, "a.txt")));
        Assert.True(Directory.Exists(Path.Combine(target, "made")));

        // Elevated, outside the pinned folder (an export the user named): the same.
        using var root = new PinnedDataRoot("DataRootFile");
        Assert.True(DataRootFile.IsGuarded(root.Combine("a.txt")));
        Assert.True(DataRootFile.IsGuarded(root.Path));
        Assert.False(DataRootFile.IsGuarded(root.Path + "-other"));
        Assert.False(DataRootFile.IsGuarded(temp.Combine("through", "b.txt")));
        DataRootFile.Move(temp.Combine("through", "a.txt"), temp.Combine("through", "b.txt"));
        DataRootFile.Delete(temp.Combine("through", "b.txt"));
        Assert.Empty(Directory.GetFiles(target));
    }

    /// <summary>The short (8.3) form of a path, as the volume has it; null when it cannot be had.</summary>
    private static string? ShortPath(string path)
    {
        var buffer = new char[1024];
        var length = GetShortPathNameW(path, buffer, (uint)buffer.Length);
        return length is 0 || length >= buffer.Length ? null : new string(buffer, 0, (int)length);
    }

    [System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode,
        ExactSpelling = true, SetLastError = true)]
    private static extern uint GetShortPathNameW(string longPath, char[] shortPath, uint length);

    private static void Run(string operation, string folder)
    {
        var file = Path.Combine(folder, "a.txt");
        switch (operation)
        {
            case "open-read": DataRootFile.Open(file, FileMode.Open, FileAccess.Read, FileShare.Read).Dispose(); break;
            case "open-write": DataRootFile.Open(file, FileMode.Create, FileAccess.Write, FileShare.None).Dispose(); break;
            case "open-append": DataRootFile.Open(file, FileMode.Append, FileAccess.Write, FileShare.ReadWrite).Dispose(); break;
            case "open-create-new": DataRootFile.Open(Path.Combine(folder, "new.txt"), FileMode.CreateNew, FileAccess.Write, FileShare.None).Dispose(); break;
            case "open-handle": DataRootFile.OpenHandle(file, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.ReadWrite).Dispose(); break;
            case "read-text": DataRootFile.ReadAllText(file); break;
            case "read-lines": DataRootFile.ReadAllLines(file); break;
            case "read-bytes": DataRootFile.ReadAllBytes(file); break;
            case "write-text": DataRootFile.WriteAllText(file, "written"); break;
            case "write-bytes": DataRootFile.WriteAllBytes(file, [1, 2, 3]); break;
            case "set-time": DataRootFile.SetLastWriteTimeUtc(file, new DateTime(2000, 1, 1, 0, 0, 0, DateTimeKind.Utc)); break;
            case "delete": DataRootFile.Delete(file); break;
            case "move": DataRootFile.Move(file, Path.Combine(folder, "b.txt"), overwrite: true); break;
            case "create-directory": DataRootFile.CreateDirectory(Path.Combine(folder, "made")); break;
            case "get-files": DataRootFile.GetFiles(folder, "*"); break;
            case "delete-files": DataRootFile.DeleteFiles(folder, "*", files => files); break;
            case "copy": DataRootFile.Copy(file, Path.Combine(folder, "c.txt"), overwrite: true); break;
            case "replace": DataRootFile.Replace(Path.Combine(folder, "new.txt"), file, Path.Combine(folder, "a.bak")); break;
            case "get-directories": DataRootFile.GetDirectories(folder); break;
            case "delete-directory": DataRootFile.DeleteDirectory(folder, recursive: true); break;
            default: throw new ArgumentOutOfRangeException(nameof(operation));
        }
    }
}
