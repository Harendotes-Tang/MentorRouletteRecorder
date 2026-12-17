using System.Diagnostics;
using System.Reflection;
using Machina.FFXIV.Memory;
using Machina.FFXIV.Oodle;
using MentorRecorder.Collector.Capture;

namespace MentorRecorder.Collector.UnitTests;

public sealed class OodleTempOwnershipTests : IDisposable
{
    private readonly TempDirectory _directory = new(strict: true);
    private static readonly FieldInfo TempPath = typeof(OodleNative_Ffxiv).GetField("_libraryTempPath", BindingFlags.Instance | BindingFlags.NonPublic)!;

    public OodleTempOwnershipTests() => Directory.CreateDirectory(_directory.Combine("Machina.FFXIV"));

    [Fact]
    public void EqualLengthExecutableFilesDoNotEstablishOwnership()
    {
        var cleaner = new OodleTempCopyCleaner(_directory.Path);
        var game = Write("game.exe");
        cleaner.Arm(game);
        var unrelated = Write("unrelated.exe");
        var another = Write(Path.Combine("Machina.FFXIV", "another.exe"));
        Assert.Equal(0, cleaner.Sweep());
        Assert.True(File.Exists(unrelated));
        Assert.True(File.Exists(another));
    }

    [Fact]
    public void OnlyTheExactRegisteredNativePathIsRemoved()
    {
        var cleaner = new OodleTempCopyCleaner(_directory.Path);
        cleaner.Arm(Write("game.exe"));
        var native = new OodleNative_Ffxiv(new SigScan());
        var owned = Write(Path.Combine("Machina.FFXIV", "owned.exe"));
        var stranger = Write(Path.Combine("Machina.FFXIV", "stranger.exe"));
        TempPath.SetValue(native, owned);
        cleaner.RememberNative(native);
        Assert.Equal(1, cleaner.Sweep());
        Assert.False(File.Exists(owned));
        Assert.True(File.Exists(stranger));
    }

    [Fact]
    public void InitializationRollbackMayClearTheFieldWithoutLosingTheOwnedPath()
    {
        var cleaner = new OodleTempCopyCleaner(_directory.Path);
        cleaner.Arm(Write("game.exe"));
        var native = new OodleNative_Ffxiv(new SigScan());
        var owned = Write(Path.Combine("Machina.FFXIV", "failed-initialization.exe"));
        Assert.Throws<IOException>(() => cleaner.TrackInitialization(native, () =>
        {
            TempPath.SetValue(native, owned);
            Trace.WriteLine("OodleNative_Ffxiv: simulated initialization failure");
            TempPath.SetValue(native, string.Empty);
            throw new IOException("initialization failed after copy");
        }));
        Assert.Equal(1, cleaner.Sweep());
        Assert.False(File.Exists(owned));
    }

    [Fact]
    public void MissingDependencyFieldOrOutsidePathNeverFallsBackToDirectoryScanning()
    {
        var cleaner = new OodleTempCopyCleaner(_directory.Path);
        cleaner.Arm(Write("game.exe"));
        var native = new OodleNative_Ffxiv(new SigScan());
        var outside = Write("outside.exe");
        TempPath.SetValue(native, outside);
        cleaner.RememberNative(native);
        cleaner.RememberPathField(native, null);
        Assert.Equal(0, cleaner.Sweep());
        Assert.True(File.Exists(outside));
    }

    /// <summary>
    /// Review finding R-14. Emptying the manifest must remove the file on the running path as
    /// well as on the startup sweep: writing an empty array instead would make "no manifest"
    /// and "this software owns nothing" two different observable states.
    /// </summary>
    [Fact]
    public void EmptyingTheManifestRemovesTheFileOnTheRunningPathToo()
    {
        var manifest = _directory.Combine("oodle-temp.json");
        var cleaner = new OodleTempCopyCleaner(_directory.Path, manifestPath: manifest, elevated: NotElevated);
        cleaner.Arm(Write("game.exe"));
        var native = new OodleNative_Ffxiv(new SigScan());
        var owned = Write(Path.Combine("Machina.FFXIV", "owned.exe"));
        TempPath.SetValue(native, owned);
        cleaner.RememberNative(native);

        Assert.True(File.Exists(manifest));
        Assert.Equal(new[] { owned }, OodleTempCopyCleaner.ReadManifest(manifest));

        Assert.Equal(1, cleaner.Sweep());

        Assert.False(File.Exists(owned));
        Assert.False(File.Exists(manifest));
        Assert.Equal(OodleTempManifestReading.Empty, OodleTempCopyCleaner.InspectManifest(manifest));
    }

    private string Write(string name)
    {
        var path = _directory.Combine(name);
        var bytes = new byte[4096]; bytes[0] = (byte)'M'; bytes[1] = (byte)'Z';
        File.WriteAllBytes(path, bytes);
        return path;
    }

    public void Dispose() => _directory.Dispose();

    /// <summary>
    /// Audit 2026-10-03 OB-6. Stopping a capture used to delete every unlocked GUID-named copy in
    /// Machina's temp folder, registered or not: a copy another Machina-based program (ACT, for one)
    /// had just written and not yet loaded was deleted under it, and docs/privacy-boundary.md §4.2
    /// says ownership is never guessed from file names. A copy nobody registered is left alone.
    /// </summary>
    [Fact]
    public void StoppingACaptureLeavesACopyThisSoftwareNeverRegistered()
    {
        var folder = _directory.Combine(OodleTempCopyCleaner.MachinaTempFolderName);
        var foreign = Path.Combine(folder, Guid.NewGuid().ToString("D") + ".exe");
        File.WriteAllBytes(foreign, new byte[2048]);
        using var source = new MachinaCaptureSource(cleaner: new OodleTempCopyCleaner(_directory.Path));

        source.Stop();

        Assert.True(File.Exists(foreign), "a copy nobody registered is not this software's to delete");
    }

    /// <summary>
    /// The manifest is what lets a later start remove a copy a killed process could not, which only
    /// works if every copy stays in it until it is gone. Each capture start has its own cleaner, and
    /// a cleaner used to rewrite the shared manifest from its own set alone, erasing the entries of
    /// the one before - typically the copy that could not be deleted because it was still loaded.
    /// Entries are now added and removed, never replaced.
    /// </summary>
    [Fact]
    public void ACleanerNeverErasesAnotherCleanersEntriesFromTheManifest()
    {
        var manifest = _directory.Combine("oodle-temp.json");
        var earlier = new OodleTempCopyCleaner(_directory.Path, manifestPath: manifest, elevated: NotElevated);
        var later = new OodleTempCopyCleaner(_directory.Path, manifestPath: manifest, elevated: NotElevated);
        earlier.Arm(Write("game.exe"));
        later.Arm(_directory.Combine("game.exe"));
        var kept = Write(Path.Combine("Machina.FFXIV", "still-loaded.exe"));
        var removed = Write(Path.Combine("Machina.FFXIV", "released.exe"));

        var first = new OodleNative_Ffxiv(new SigScan());
        TempPath.SetValue(first, kept);
        earlier.RememberNative(first);
        var second = new OodleNative_Ffxiv(new SigScan());
        TempPath.SetValue(second, removed);
        later.RememberNative(second);

        Assert.Equal(new[] { removed, kept }.Order(StringComparer.OrdinalIgnoreCase),
            OodleTempCopyCleaner.ReadManifest(manifest).Order(StringComparer.OrdinalIgnoreCase));

        Assert.Equal(1, later.Sweep());

        Assert.False(File.Exists(removed));
        Assert.Equal(new[] { kept }, OodleTempCopyCleaner.ReadManifest(manifest));
    }

    /// <summary>
    /// A registered temp copy must survive this process's death, since being killed is the
    /// ordinary way it ends. The manifest lets the next Collector finish the deletion
    /// (review finding H-2).
    /// </summary>
    [Fact]
    public void RegisteredTempCopiesArePersistedAndReclaimedByTheNextStart()
    {
        var manifest = _directory.Combine("oodle-temp.json");
        var temp = _directory.Combine("temp");
        var machinaTemp = Path.Combine(temp, OodleTempCopyCleaner.MachinaTempFolderName);
        Directory.CreateDirectory(machinaTemp);
        var copy = Path.Combine(machinaTemp, Guid.NewGuid().ToString("N") + ".exe");
        File.WriteAllBytes(copy, new byte[2048]);

        var cleaner = new OodleTempCopyCleaner(temp, manifestPath: manifest, elevated: NotElevated);
        cleaner.Arm(@"D:\SdoA\FFXIV\game\ffxiv_dx11.exe");
        cleaner.RememberPathField(new PathHolder(copy), typeof(PathHolder).GetField("Path"));

        // Written the moment the path is known, not at shutdown: shutdown is the step that
        // cannot be relied on.
        Assert.Equal(new[] { copy }, OodleTempCopyCleaner.ReadManifest(manifest));

        var reading = OodleTempCopyCleaner.InspectManifest(manifest);
        Assert.Equal(1, reading.Present);
        Assert.Equal(2048, reading.Bytes);
        Assert.Equal(0, reading.Missing);

        // A new process with no memory of the first: the manifest is its only evidence, and
        // it is sufficient.
        Assert.Equal(1, OodleTempCopyCleaner.SweepManifest(manifest, temp, elevated: false));
        Assert.False(File.Exists(copy));
        Assert.Empty(OodleTempCopyCleaner.ReadManifest(manifest));
        Assert.Equal(OodleTempManifestReading.Empty, OodleTempCopyCleaner.InspectManifest(manifest));
    }

    /// <summary>
    /// A manifest entry outside Machina's own temp subdirectory is never deleted, whatever the
    /// manifest says. The manifest establishes what this software created; it does not license
    /// deleting an arbitrary path (docs/privacy-boundary.md section 4.2).
    /// </summary>
    [Fact]
    public void SweepRefusesAnyRegisteredPathOutsideMachinasOwnTempFolder()
    {
        var manifest = _directory.Combine("oodle-temp.json");
        var elsewhere = _directory.Combine("important.exe");
        File.WriteAllBytes(elsewhere, new byte[16]);
        File.WriteAllText(
            manifest,
            "{\"version\":1,\"paths\":[" +
            System.Text.Json.JsonSerializer.Serialize(elsewhere) + "]}");

        Assert.Equal(0, OodleTempCopyCleaner.SweepManifest(manifest, _directory.Combine("temp")));
        Assert.True(File.Exists(elsewhere));
    }

    /// <summary>
    /// Review 2026-12-16, H1. The manifest and the temp folder are the user's to write and to point anywhere: an
    /// ordinary program can list a name and make <c>Machina.FFXIV</c> a junction into a folder only administrators may
    /// change. Elevated (split token) the startup sweep deletes nothing and leaves the manifest as it is; an elevated
    /// start has nothing of its own there anyway, since its copies land in the protected folder (ElevatedOodleArea),
    /// which removes its own leftovers. Not elevated, the sweep reaches only what the user could delete anyway.
    /// </summary>
    [Fact]
    public void AnElevatedStartupSweepDeletesNothingEvenThroughAJunction()
    {
        var temp = _directory.Combine("temp");
        Directory.CreateDirectory(temp);
        var protectedFolder = Directory.CreateDirectory(_directory.Combine("protected")).FullName;
        var victim = Path.Combine(protectedFolder, "victim.exe");
        File.WriteAllBytes(victim, new byte[16]);
        var link = Path.Combine(temp, OodleTempCopyCleaner.MachinaTempFolderName);
        Junction.Create(link, protectedFolder);
        var manifest = _directory.Combine("oodle-temp.json");
        File.WriteAllText(manifest, "{\"version\":1,\"paths\":[" +
            System.Text.Json.JsonSerializer.Serialize(Path.Combine(link, "victim.exe")) + "]}");
        try
        {
            Assert.Equal(0, OodleTempCopyCleaner.SweepManifest(manifest, temp, elevated: true));
            Assert.True(File.Exists(victim));
            Assert.Single(OodleTempCopyCleaner.ReadManifest(manifest));

            // The same sweep not elevated goes through the junction: the arrangement above is a real one.
            Assert.Equal(1, OodleTempCopyCleaner.SweepManifest(manifest, temp, elevated: false));
            Assert.False(File.Exists(victim));
        }
        finally
        {
            Directory.Delete(link);
        }
    }

    /// <summary>
    /// Review 2026-12-16, CR S1. The startup sweep leaves the manifest alone when elevated, and so does a capture's own
    /// cleaner: the manifest sits in the user's data directory, which an ordinary program can make a junction into a
    /// folder only administrators may change, and writing or removing it there with an administrator's rights would
    /// overwrite or delete what that folder holds under the manifest's name. Nothing is lost: an elevated start's copy
    /// lands in the protected folder, which removes its own leftovers, and is still deleted when its capture stops.
    /// </summary>
    [Fact]
    public void AnElevatedCaptureNeitherWritesNorRemovesTheManifest()
    {
        var protectedFolder = Directory.CreateDirectory(_directory.Combine("protected")).FullName;
        var data = _directory.Combine("data");
        Junction.Create(data, protectedFolder);
        var manifest = Path.Combine(data, "oodle-temp.json");
        var guarded = Path.Combine(protectedFolder, "oodle-temp.json");
        var elevatedTemp = _directory.Combine("elevated-temp");
        Directory.CreateDirectory(Path.Combine(elevatedTemp, OodleTempCopyCleaner.MachinaTempFolderName));
        try
        {
            var elevated = new OodleTempCopyCleaner(_directory.Path, manifestPath: manifest, elevated: () => true);
            elevated.Arm(Write("game.exe"), elevatedTemp);
            var first = Copy(elevatedTemp, "first.exe");
            elevated.RememberPathField(new PathHolder(first), typeof(PathHolder).GetField("Path"));
            Assert.False(File.Exists(guarded), "an elevated registration must not create the manifest");

            File.WriteAllText(guarded, "administrators' file");
            var second = Copy(elevatedTemp, "second.exe");
            elevated.RememberPathField(new PathHolder(second), typeof(PathHolder).GetField("Path"));
            Assert.Equal(2, elevated.Sweep());
            Assert.False(File.Exists(first));
            Assert.False(File.Exists(second));
            Assert.Equal("administrators' file", File.ReadAllText(guarded));

            // The same steps not elevated write the manifest through the junction: the arrangement above is a real one.
            var ordinary = new OodleTempCopyCleaner(_directory.Path, manifestPath: manifest, elevated: NotElevated);
            ordinary.Arm(_directory.Combine("game.exe"));
            var owned = Write(Path.Combine(OodleTempCopyCleaner.MachinaTempFolderName, "owned.exe"));
            ordinary.RememberPathField(new PathHolder(owned), typeof(PathHolder).GetField("Path"));
            Assert.Equal(new[] { owned }, OodleTempCopyCleaner.ReadManifest(guarded));
        }
        finally
        {
            Directory.Delete(data);
        }
    }

    /// <summary>
    /// docs/privacy-boundary.md section 4.4. The one read of the manifest an elevated Collector still makes is the
    /// capture doctor's: in the data directory it reads only a plain file of one name, never a second name of a file
    /// kept elsewhere.
    /// </summary>
    [Fact]
    public void AnElevatedReadOfTheManifestNeverGoesThroughASecondName()
    {
        using var root = new PinnedDataRoot("OodleTemp");
        var kept = Path.Combine(root.Protected, "oodle-temp.json");
        File.WriteAllText(kept, "{\"version\":1,\"paths\":[" + System.Text.Json.JsonSerializer.Serialize(kept) + "]}");
        Assert.Single(OodleTempCopyCleaner.ReadManifest(kept));
        var manifest = root.Combine("oodle-temp.json");
        HardLink.Create(manifest, kept);

        Assert.Empty(OodleTempCopyCleaner.ReadManifest(manifest));
        Assert.Equal(OodleTempManifestReading.Empty, OodleTempCopyCleaner.InspectManifest(manifest));
    }

    private static string Copy(string temp, string name)
    {
        var path = Path.Combine(temp, OodleTempCopyCleaner.MachinaTempFolderName, name);
        File.WriteAllBytes(path, new byte[16]);
        return path;
    }

    /// <summary>
    /// The startup reclaim leaves the manifest alone when elevated (above), and says so once in the local log: a copy an
    /// ordinary run left behind waits for the next ordinary run, and the log shows why it is still there.
    /// </summary>
    [Fact]
    public void AnElevatedStartupReclaimIsSkippedAndSaysSoOnce()
    {
        var database = _directory.Combine("mentor_recorder.db");
        var manifest = Storage.DatabasePaths.ResolveOodleTempManifest(database);
        var registered = Copy(_directory.Path, "registered.exe");
        File.WriteAllText(manifest, "{\"version\":1,\"paths\":[" + System.Text.Json.JsonSerializer.Serialize(registered) + "]}");
        var before = File.ReadAllText(manifest);
        var logs = _directory.Combine("logs");

        using (var logger = new Diagnostics.RotatingFileLogger(logs, new TestClock(DateTimeOffset.UnixEpoch)))
        {
            Ipc.CollectorHost.ReclaimOodleTempCopies(database, logger, elevated: true);
        }

        Assert.Equal(before, File.ReadAllText(manifest));
        Assert.Single(Directory.EnumerateFiles(logs).SelectMany(File.ReadAllLines),
            line => line.Contains("\"event\":\"oodle_temp_reclaim_skipped_elevated\"", StringComparison.Ordinal));

        // The same reclaim not elevated rewrites the manifest (the copy is not in this machine's Machina temp folder, so
        // it is dropped, not deleted): the arrangement above is one it acts on.
        Ipc.CollectorHost.ReclaimOodleTempCopies(database, logger: null, elevated: false);
        Assert.NotEqual(before, File.Exists(manifest) ? File.ReadAllText(manifest) : null);
        Assert.True(File.Exists(registered));
    }

    private static bool NotElevated() => false;

    /// <summary>A missing or malformed manifest reads as nothing, and deletes nothing.</summary>
    [Fact]
    public void AnUnreadableManifestIsSilentlyEmpty()
    {
        var missing = _directory.Combine("absent.json");
        Assert.Empty(OodleTempCopyCleaner.ReadManifest(missing));
        Assert.Equal(0, OodleTempCopyCleaner.SweepManifest(missing));
        Assert.Equal(OodleTempManifestReading.Empty, OodleTempCopyCleaner.InspectManifest(missing));

        var garbage = _directory.Combine("garbage.json");
        File.WriteAllText(garbage, "not json at all");
        Assert.Empty(OodleTempCopyCleaner.ReadManifest(garbage));
        Assert.Equal(0, OodleTempCopyCleaner.SweepManifest(garbage));
    }

    /// <summary>Field holder used to hand the cleaner one exact path, as Machina's native object does.</summary>
    private sealed class PathHolder(string path)
    {
        public string Path = path;
    }
}
