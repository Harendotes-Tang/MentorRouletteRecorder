using System.Security.AccessControl;
using System.Security.Principal;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The data directory of an elevated Collector (docs/privacy-boundary.md section 4.4, G-1). An elevated start uses only
/// the account's own default data folder - read from the token's profile directory, never from <c>MR_DATA_DIR</c> or
/// the user's shell folders - with <c>--db</c> in it and <c>--log-dir</c> its <c>logs</c>; that folder must have no link
/// in it or above it and the expected owner, and is held for the whole run. Anything else refuses the start in its own
/// sentence. The tests are not elevated: they pin a folder of their own through the seam the gate's core offers.
/// </summary>
[Collection(ConsoleOutputCollection.Name)]
public sealed class ElevatedDataRootTests
{
    private const string Profile = @"C:\Users\someone";
    private const string Root = @"C:\Users\someone\AppData\Local\MentorRecorder";
    private const string DevelopmentRoot = @"C:\Users\someone\AppData\Local\MentorRecorder-dev";

    [Fact]
    public void TheAllowedFoldersComeFromTheProfileDirectory()
    {
        Assert.Equal(new[] { Root, DevelopmentRoot }, ElevatedDataRoot.AllowedRoots(Profile));
    }

    /// <summary>
    /// The profile directory is the token's, and only when the profile list - read raw, which only administrators may
    /// change - names the same folder with <c>%SystemDrive%</c> and <c>%SystemRoot%</c> expanded from the system's own
    /// Windows folder, never from this process's environment, which the user sets (review 2026-12-17, L5). Any other
    /// variable, a stray <c>%</c>, or a disagreement refuses it.
    /// </summary>
    public static TheoryData<string?, string?, string?, string?> ProfileListings() => new()
    {
        { Profile, Profile, @"C:\Windows", Profile },
        { @"D:\Users\someone", @"%SystemDrive%\Users\someone", @"D:\Windows", @"D:\Users\someone" },
        { Profile, @"%SYSTEMROOT%\..\Users\someone", @"C:\Windows\", Profile },
        { @"c:\users\SOMEONE", Profile, @"C:\Windows", @"c:\users\SOMEONE" },
        // The token's answer expanded %SystemDrive% from an environment the user changed.
        { @"E:\Users\someone", @"%SystemDrive%\Users\someone", @"C:\Windows", null },
        { Profile, @"%USERPROFILE%", @"C:\Windows", null },
        { Profile, @"%SystemDrive%\Users\%USERNAME%", @"C:\Windows", null },
        { Profile, @"%SystemDrive\Users\someone", @"C:\Windows", null },
        { @"C:\Users\some%one", @"C:\Users\some%one", @"C:\Windows", null },
        { Profile, @"%SystemDrive%\Users\someone", @"\\server\share\Windows", null },
        { Profile, @"%SystemDrive%\Users\someone", null, null },
        { Profile, null, @"C:\Windows", null },
        { null, Profile, @"C:\Windows", null },
        { Profile, @"C:\Users\other", @"C:\Windows", null },
    };

    [Theory]
    [MemberData(nameof(ProfileListings))]
    public void TheProfileDirectoryIsTheTokensOnlyWhenTheProfileListAgreesWithoutTheEnvironment(
        string? fromToken, string? listed, string? windowsDirectory, string? expected)
    {
        Assert.Equal(expected, ElevatedDataRoot.ProfileDirectoryFrom(fromToken, listed, windowsDirectory));
    }

    [Fact]
    public void ThisAccountsProfileDirectoryIsReadFromItsTokenAndTheProfileList()
    {
        Assert.Equal(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ElevatedDataRoot.ProfileDirectory(),
            ignoreCase: true);
    }

    public static TheoryData<string, string?, string?, string?, string> Requests() => new()
    {
        // The managed folder, the development build's, and the options that stay inside them.
        { Root, null, null, Root, "" },
        { Root + @"\", Root + @"\mentor_recorder.db", Root + @"\logs\", Root, "" },
        { DevelopmentRoot, DevelopmentRoot + @"\dev.db", DevelopmentRoot + @"\logs", DevelopmentRoot, "" },
        { @"c:\users\SOMEONE\appdata\local\mentorrecorder", null, null, Root, "" },
        // MR_DATA_DIR, or a moved LocalAppData, somewhere else.
        { @"D:\Data\MentorRecorder", null, null, null, @"D:\Data\MentorRecorder" },
        { Root + @"\inner", null, null, null, Root + @"\inner" },
        { @"C:\Users\other\AppData\Local\MentorRecorder", null, null, null, @"C:\Users\other\AppData\Local\MentorRecorder" },
        // --db or --log-dir outside the folder, or not where the folder keeps them.
        { Root, @"D:\elsewhere\mentor_recorder.db", null, null, @"D:\elsewhere\mentor_recorder.db" },
        { Root, Root + @"\backups\mentor_recorder.db", null, null, Root + @"\backups\mentor_recorder.db" },
        { Root, null, @"D:\logs", null, @"D:\logs" },
        { Root, null, Root, null, Root },
        { Root, null, Root + @"\logs\inner", null, Root + @"\logs\inner" },
    };

    [Theory]
    [MemberData(nameof(Requests))]
    public void OnlyTheAccountsOwnDataFolderPassesTheGate(
        string root, string? database, string? logs, string? expected, string expectedOffending)
    {
        var allowed = ElevatedDataRoot.AllowedRootOf(
            new ElevatedDataRoot.Request(root, database, logs), ElevatedDataRoot.AllowedRoots(Profile), out var offending);

        Assert.Equal(expected, allowed);
        Assert.Equal(expectedOffending, offending);
    }

    [Fact]
    public void AStartNamingAnotherFolderIsRefusedInItsOwnSentence()
    {
        using var temp = new TempDirectory("ElevatedDataRoot");
        var allowed = temp.Combine(DatabasePaths.FolderName);
        var elsewhere = temp.Combine("elsewhere");

        var refused = Assert.Throws<UnsafeDataPathException>(() => ElevatedDataRoot.Pin(
            new ElevatedDataRoot.Request(elsewhere, null, null), new[] { allowed }, PinnedDataRoot.Owners));

        Assert.Equal("startup.elevated_data_dir_elsewhere", refused.Text.Key);
        Assert.Contains(elsewhere, refused.Message, StringComparison.Ordinal);
        Assert.False(Directory.Exists(allowed));
        Assert.False(Directory.Exists(elsewhere));
    }

    [Fact]
    public void ThePinnedFolderIsCreatedHeldAndNamedAsItsHandleResolvesIt()
    {
        using var temp = new TempDirectory("ElevatedDataRoot");
        var path = temp.Combine(DatabasePaths.FolderName);

        using (var root = ElevatedDataRoot.Pin(
                   new ElevatedDataRoot.Request(path.ToUpperInvariant(), path + @"\mentor_recorder.db", null),
                   new[] { path }, PinnedDataRoot.Owners))
        {
            Assert.True(Directory.Exists(path));
            Assert.Equal(path, root.RootPath, ignoreCase: true);
            Assert.True(root.Contains(Path.Combine(path, "logs", "x.log")));
            Assert.True(root.Contains(path + @"\"));
            Assert.False(root.Contains(path + "-dev"));
            Assert.False(root.Contains(temp.Path));

            // Held, not shared for deletion: neither it nor the folder above it can be renamed or removed.
            File.WriteAllText(Path.Combine(path, "keep.txt"), "x");
            Assert.ThrowsAny<IOException>(() => Directory.Move(path, temp.Combine("moved")));
            Assert.ThrowsAny<IOException>(() => Directory.Move(temp.Path, temp.Path + "-moved"));
            File.Delete(Path.Combine(path, "keep.txt"));
            Assert.ThrowsAny<IOException>(() => Directory.Delete(path));
        }

        Directory.Move(path, temp.Combine("moved"));
    }

    [Fact]
    public void AJunctionAboveTheFolderIsRefused()
    {
        using var temp = new TempDirectory("ElevatedDataRoot");
        var real = Directory.CreateDirectory(temp.Combine("real", DatabasePaths.FolderName)).Parent!.FullName;
        Junction.Create(temp.Combine("link"), real);
        var throughLink = temp.Combine("link", DatabasePaths.FolderName);

        var refused = Assert.Throws<UnsafeDataPathException>(() => ElevatedDataRoot.Pin(
            new ElevatedDataRoot.Request(throughLink, null, null), new[] { throughLink }, PinnedDataRoot.Owners));

        Assert.Equal("startup.elevated_data_dir_unsafe", refused.Text.Key);
    }

    [Fact]
    public void AFolderThatIsItselfAJunctionIsRefusedAndWhatItPointsAtLeftAlone()
    {
        using var temp = new TempDirectory("ElevatedDataRoot");
        var protectedFolder = Directory.CreateDirectory(temp.Combine("protected")).FullName;
        var path = temp.Combine(DatabasePaths.FolderName);
        Junction.Create(path, protectedFolder);

        Assert.Throws<UnsafeDataPathException>(() => ElevatedDataRoot.Pin(
            new ElevatedDataRoot.Request(path, null, null), new[] { path }, PinnedDataRoot.Owners));

        Assert.Empty(Directory.EnumerateFileSystemEntries(protectedFolder));
    }

    [Fact]
    public void AFolderOwnedByAnUnexpectedAccountIsRefused()
    {
        using var temp = new TempDirectory("ElevatedDataRoot");
        var path = Directory.CreateDirectory(temp.Combine(DatabasePaths.FolderName)).FullName;
        // A hosted runner can create the directory as BUILTIN\Administrators instead of the user.
        var owner = Assert.IsType<SecurityIdentifier>(new DirectoryInfo(path)
            .GetAccessControl(AccessControlSections.Owner).GetOwner(typeof(SecurityIdentifier)));
        var others = PinnedDataRoot.Owners.Where(account => !account.Equals(owner)).ToArray();
        Assert.NotEmpty(others);

        var refused = Assert.Throws<UnsafeDataPathException>(() => ElevatedDataRoot.Pin(
            new ElevatedDataRoot.Request(path, null, null), new[] { path }, others));

        Assert.Equal("startup.elevated_data_dir_unsafe", refused.Text.Key);
        Assert.Equal(path, refused.Location);
    }

    [Fact]
    public void NotElevatedTheGateTouchesNothing()
    {
        // The tests run at medium integrity; were they elevated, the scratch MR_DATA_DIR would be refused instead.
        if (WindowsNpcapEnvironment.SplitTokenElevated)
        {
            Assert.Throws<UnsafeDataPathException>(() => ElevatedDataRoot.Enter(null, null));
            return;
        }

        ElevatedDataRoot.Enter(null, null);
        Assert.Null(ElevatedDataRoot.Current);
        Assert.Equal(DatabasePaths.ResolveRoot(Environment.GetEnvironmentVariable(DatabasePaths.DataDirectoryVariable)),
            DatabasePaths.RootDirectory);
    }

    [Fact]
    public void WhilePinnedTheDataRootIsThePinnedFolderWhateverTheEnvironmentSays()
    {
        using (var root = new PinnedDataRoot("ElevatedDataRoot"))
        using (new DataDirectoryOverride(root.Protected))
        {
            Assert.Equal(root.Path, DatabasePaths.RootDirectory);
            Assert.Equal(Path.Combine(root.Path, DatabasePaths.DatabaseFileName), DatabasePaths.DefaultDatabasePath);
        }

        Assert.Null(ElevatedDataRoot.Current);
    }

    [Theory]
    [InlineData(CollectorMode.Serve, true)]
    [InlineData(CollectorMode.CaptureTrace, true)]
    [InlineData(CollectorMode.CaptureDoctor, true)]
    [InlineData(CollectorMode.ListProfiles, true)]
    [InlineData(CollectorMode.Replay, true)]
    [InlineData(CollectorMode.ReplayDecoded, true)]
    [InlineData(CollectorMode.Version, false)]
    [InlineData(CollectorMode.PipeNameOnly, false)]
    [InlineData(CollectorMode.ValidateProfile, false)]
    [InlineData(CollectorMode.TraceReport, false)]
    public void EveryModeThatMayOpenAFileInTheDataDirectoryIsGated(CollectorMode mode, bool gated)
    {
        Assert.Equal(gated, Program.TouchesDataDirectory(mode));
    }

    /// <summary>
    /// End to end in this process: a serving start whose log folder, or a file SQLite keeps beside the database, is a
    /// junction exits with code 3 and the refusal sentence on standard error, as the Desktop reads it, and writes
    /// nothing where the junction points.
    /// </summary>
    [Theory]
    [InlineData("logs")]
    [InlineData(DatabasePaths.DatabaseFileName + "-wal")]
    [InlineData(DatabasePaths.DatabaseFileName + "-journal")]
    public void AServingStartRefusesALinkInTheDataDirectoryInItsOwnSentence(string linked)
    {
        using var root = new PinnedDataRoot("ElevatedDataRoot");
        Junction.Create(root.Combine(linked), root.Protected);
        var database = root.Combine(DatabasePaths.DatabaseFileName);

        var (exitCode, error) = RunProgram(
            "--serve", "--db", database, "--pipe", "MentorRecorder.ElevatedDataRootTests." + Guid.NewGuid().ToString("N"));

        Assert.Equal(3, exitCode);
        var lines = error.Split(Environment.NewLine, StringSplitOptions.RemoveEmptyEntries);
        Assert.StartsWith(Program.StartupTextPrefix + "{\"key\":\"startup.elevated_data_dir_unsafe\"", lines[^2],
            StringComparison.Ordinal);
        Assert.StartsWith("failed: ", lines[^1], StringComparison.Ordinal);
        Assert.Empty(Directory.EnumerateFileSystemEntries(root.Protected));
        Assert.False(File.Exists(database));
    }

    /// <summary>
    /// Elevated, SQLite opens the <c>-wal</c> and <c>-shm</c> beside the database by name, so a check that they are plain
    /// files leaves an instant before SQLite's own open in which an ordinary program could put a second name of another
    /// file there (review 2026-12-17, M2). They are made and held before SQLite is let near them - shared for reading and
    /// writing, not for deleting - so nothing can be removed or put in their place; SQLite uses them as its own (writes,
    /// a checkpoint, a read-only connection beside it), the holds are let go just before the last close so SQLite's own
    /// deletion of them is not refused (and retried), and the database opens again as it was.
    /// </summary>
    [Fact]
    public void ElevatedTheFilesSqliteKeepsBesideTheDatabaseAreHeldBeforeItOpensThem()
    {
        using var root = new PinnedDataRoot("ElevatedDataRoot");
        var path = root.Combine(DatabasePaths.DatabaseFileName);
        var clock = new TestClock(new DateTimeOffset(2026, 12, 17, 1, 2, 3, TimeSpan.Zero));
        SqliteDatabase.Open(path, clock).Dispose();
        var target = Path.Combine(root.Protected, "target.bin");
        File.WriteAllText(target, "protected");
        var before = root.ProtectedContents();

        using (var database = SqliteDatabase.Open(path, clock, openReadOnly: null, beforeSqliteOpens: () =>
               {
                   // Direct opens, including replay, have no serve lease to hold the main file.
                   Assert.Throws<IOException>(() => File.Move(path, path + ".moved"));
                   foreach (var suffix in new[] { "-wal", "-shm" })
                   {
                       try
                       {
                           File.Delete(path + suffix);
                       }
                       catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
                       {
                           // Held: it stays the plain file it was made.
                       }

                       if (!File.Exists(path + suffix))
                       {
                           HardLink.Create(path + suffix, target);
                       }
                   }
               }))
        {
            using (var command = database.CreateCommand())
            {
                command.CommandText = "CREATE TABLE elevated_probe(x INTEGER); INSERT INTO elevated_probe VALUES (1), (2);" +
                                      "PRAGMA wal_checkpoint(TRUNCATE); INSERT INTO elevated_probe VALUES (3);";
                command.ExecuteNonQuery();
            }

            Assert.True(database.CheckIntegrity().Passed);
        }

        Assert.Equal(before, root.ProtectedContents());
        Assert.False(File.Exists(path + "-wal"), "the last close deletes the -wal once it is let go");
        Assert.False(File.Exists(path + "-shm"), "the last close deletes the -shm once it is let go");
        using var reopened = SqliteDatabase.Open(path, clock);
        using var count = reopened.CreateCommand();
        count.CommandText = "SELECT count(*) FROM elevated_probe;";
        Assert.Equal(3L, count.ExecuteScalar());
    }

    /// <summary>Runs the Collector's entry point with its standard error captured and its output discarded.</summary>
    private static (int Code, string Error) RunProgram(params string[] args)
    {
        var originalOut = Console.Out;
        var originalError = Console.Error;
        using var discarded = new StringWriter();
        using var error = new StringWriter();
        Console.SetOut(discarded);
        Console.SetError(error);
        try
        {
            return (Program.Main(args), error.ToString());
        }
        finally
        {
            Console.SetOut(originalOut);
            Console.SetError(originalError);
        }
    }
}
