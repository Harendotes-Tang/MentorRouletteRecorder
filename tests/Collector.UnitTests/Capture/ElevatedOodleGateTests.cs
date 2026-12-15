using System.Security.AccessControl;
using System.Security.Principal;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Review 2026-12-14, item 2 (docs/privacy-boundary.md section 4.3). Elevated, the Collector maps a game executable
/// into itself only when a VERIFIED signature profile shipped with this version records its exact SHA-256 and size,
/// and then only a copy of it in a folder ordinary programs cannot write, with Machina's own copy landing there too; it
/// never loads a user-supplied Oodle library. Not elevated, nothing is read, copied or refused.
///
/// The tests are not elevated themselves: the protected folder's trusted owners are this test user here, where the
/// installation trusts administrators and the system.
/// </summary>
public sealed class ElevatedOodleGateTests : IDisposable
{
    private const string Build = "2026.08.05.0000.0000";
    private static readonly byte[] Game = [1, 2, 3, 4, 5, 6, 7, 8];
    private readonly TempDirectory _root = new("ElevatedOodleGate");

    public void Dispose() => _root.Dispose();

    private string Install => _root.Combine("install");

    private string Protected => Path.Combine(Install, ElevatedOodleArea.DirectoryName);

    private ElevatedOodleArea.Policy Area()
    {
        Directory.CreateDirectory(Install);
        var user = WindowsIdentity.GetCurrent().User!;
        return new ElevatedOodleArea.Policy(Install,
            new[] { user, new SecurityIdentifier(WellKnownSidType.LocalSystemSid, null),
                new SecurityIdentifier(WellKnownSidType.BuiltinAdministratorsSid, null) }, user);
    }

    [Fact]
    public void NotElevatedLetsEveryStartThroughWithoutReadingAnything()
    {
        var missing = _root.Combine("missing", "ffxiv_dx11.exe");

        using (var gate = ElevatedOodleGate.Enter(Options(missing), elevated: false, _root.Path, RotatingFileLogger.Disabled, Area()))
        {
            Assert.Equal(missing, gate.Effective(Options(missing)).GameExecutablePath);
            Assert.Null(gate.TempRoot);
        }

        using (ElevatedOodleGate.Enter(
                   Options(null) with { Oodle = OodleMode.LibraryTcp, OodleLibraryPath = _root.Combine("oo2net.dll") },
                   elevated: false, _root.Path, RotatingFileLogger.Disabled, Area()))
        {
        }

        Assert.False(Directory.Exists(Protected));
    }

    [Fact]
    public void ElevatedAcceptsOnlyAnExecutableAShippedVerifiedProfileRecordsAndHandsOnAProtectedCopy()
    {
        var executable = Executable(Game);
        var signatures = _root.Combine(OodleSignatureProfile.DirectoryName);
        using var logger = NewLogger();

        var unknown = Assert.Throws<CollectorException>(() => Enter(executable, logger));
        Assert.Equal(ErrorCodes.Internal, unknown.Code);
        Assert.Equal(CollectorTexts.CaptureOodleElevatedExecutableUnrecognised(), unknown.Text);
        Assert.True(ElevatedOodleGate.RefusedExecutable(unknown));
        Assert.Contains(File.ReadAllLines(logger.CurrentPath), line =>
            line.Contains("oodle_elevated_refused", StringComparison.Ordinal) &&
            line.Contains(ElevatedOodleGate.UnrecognisedExecutable, StringComparison.Ordinal));

        // A CANDIDATE profile for this very file is not evidence enough.
        OodleSignatureTestFiles.WriteFor(signatures, "cn.candidate", Build, executable);
        Assert.True(ElevatedOodleGate.RefusedExecutable(Assert.Throws<CollectorException>(() => Enter(executable, logger))));

        OodleSignatureTestFiles.WriteFor(signatures, "cn.verified", Build, executable,
            status: OodleSignatureProfile.VerifiedStatus);
        string copy;
        using (var gate = Enter(executable, logger))
        {
            copy = gate.Effective(Options(executable)).GameExecutablePath!;
            Assert.StartsWith(Protected, copy, StringComparison.OrdinalIgnoreCase);
            Assert.Equal(Game, File.ReadAllBytes(copy));
            // Both are pinned: no writer and no deletion can swap either file meanwhile.
            Assert.Throws<IOException>(() => File.OpenWrite(executable).Dispose());
            Assert.Throws<IOException>(() => File.OpenWrite(copy).Dispose());
            Assert.Throws<IOException>(() => File.Delete(executable));
        }

        File.OpenWrite(executable).Dispose();
        Assert.False(File.Exists(copy));
    }

    [Fact]
    public void ElevatedHashesTheFileAgainRatherThanTrustingTheCachedDigest()
    {
        var executable = Executable(Game);
        WriteVerified(executable, Build);
        Assert.NotNull(GameExecutableHash.Compute(executable));
        var written = File.GetLastWriteTimeUtc(executable);

        // Same length, same write time: the cache would still answer with the old digest.
        File.WriteAllBytes(executable, [8, 7, 6, 5, 4, 3, 2, 1]);
        File.SetLastWriteTimeUtc(executable, written);

        Assert.True(ElevatedOodleGate.RefusedExecutable(
            Assert.Throws<CollectorException>(() => Enter(executable, RotatingFileLogger.Disabled))));
    }

    [Fact]
    public void ElevatedNeverLoadsAUserSuppliedOodleLibrary()
    {
        var library = Executable([1, 2, 3, 4]);
        var options = Options(null) with { Oodle = OodleMode.LibraryTcp, OodleLibraryPath = library };
        var created = 0;
        using var source = new MachinaCaptureSource(
            _ => { created++; return new MachinaCleanupTests.NativeMonitor(); },
            connectionCounter: (_, _) => 0, elevated: () => true, profileRoot: _root.Path, protectedArea: Area());

        var error = Assert.Throws<CollectorException>(() => source.Start(options, new NullCaptureObserver()));

        Assert.Equal(CollectorTexts.CaptureOodleElevatedLibraryRefused(), error.Text);
        Assert.False(ElevatedOodleGate.RefusedExecutable(error));
        Assert.Equal(0, created);
    }

    [Fact]
    public void AnElevatedSourceRefusesBeforeAMonitorExistsAndTheRoundNamesTheReason()
    {
        var executable = Executable(Game);
        var created = 0;
        using var source = new MachinaCaptureSource(
            _ => { created++; return new MachinaCleanupTests.NativeMonitor(); },
            connectionCounter: (_, _) => 0, elevated: () => true, profileRoot: _root.Path, protectedArea: Area());

        var error = Assert.Throws<CollectorException>(() =>
            source.Start(Options(executable), new NullCaptureObserver()));

        Assert.True(ElevatedOodleGate.RefusedExecutable(error));
        Assert.Equal(0, created);
        Assert.False(source.IsRunning);
        Assert.False(source.ReadsGameExecutable);
        Assert.Equal(
            CollectorTexts.CaptureOodleElevatedExecutableUnrecognised(),
            new CaptureValidationFailure(CaptureFailureCategory.ElevatedExecutableUnrecognised,
                CaptureValidationStage.Starting, DateTimeOffset.UnixEpoch).Advice);
    }

    /// <summary>
    /// Review 2026-12-14, second round: the whole way through a start. Machina is given the protected copy, not the
    /// game's file; while it initializes both files are pinned and the temp folder it copies into is the protected one;
    /// once the start has returned the game's file is free, the copy gone and the temp folder back.
    /// </summary>
    [Fact]
    public void AnAcceptedStartGivesMachinaThePinnedProtectedCopyAndItsTempFolder()
    {
        var executable = Executable(Game);
        // Another build than the start's: the gate takes it, the signature selection finds no profile of its own.
        WriteVerified(executable, "2026.01.01.0000.0000");
        var temp = Environment.GetEnvironmentVariable("TMP");
        var seen = new List<string>();
        string? given = null;
        var monitor = new ProbeMonitor(stage =>
        {
            seen.Add(stage + ":source_pinned=" + Pinned(executable));
            seen.Add(stage + ":copy_pinned=" + Pinned(given!));
            seen.Add(stage + ":copy_is_game=" + File.ReadAllBytes(given!).SequenceEqual(Game));
            seen.Add(stage + ":temp_protected=" + Path.GetTempPath().StartsWith(Protected, StringComparison.OrdinalIgnoreCase));
        });
        using var source = new MachinaCaptureSource(
            options => { given = options.GameExecutablePath; return monitor; },
            connectionCounter: (_, _) => 0, elevated: () => true, profileRoot: _root.Path, protectedArea: Area());

        source.Start(Options(executable), new NullCaptureObserver());

        Assert.StartsWith(Protected, given, StringComparison.OrdinalIgnoreCase);
        Assert.Equal(new[]
        {
            "prepare:source_pinned=True", "prepare:copy_pinned=True", "prepare:copy_is_game=True", "prepare:temp_protected=False",
            "start:source_pinned=True", "start:copy_pinned=True", "start:copy_is_game=True", "start:temp_protected=True",
        }, seen);
        Assert.False(Pinned(executable));
        Assert.False(File.Exists(given));
        Assert.Equal(temp, Environment.GetEnvironmentVariable("TMP"));
        source.Stop();
    }

    [Fact]
    public void AProtectedFolderThatIsALinkIsRefused()
    {
        var executable = Executable(Game);
        WriteVerified(executable, Build);
        var area = Area();
        var elsewhere = Directory.CreateDirectory(_root.Combine("elsewhere")).FullName;
        Junction.Create(Protected, elsewhere);

        var error = Assert.Throws<CollectorException>(() =>
            ElevatedOodleGate.Enter(Options(executable), elevated: true, _root.Path, RotatingFileLogger.Disabled, area));

        Assert.True(ElevatedOodleGate.RefusedFolder(error));
        Assert.Equal(CollectorTexts.CaptureOodleElevatedFolderUnsafe(), error.Text);
        Assert.Empty(Directory.EnumerateFileSystemEntries(elsewhere));
        Directory.Delete(Protected);
    }

    [Fact]
    public void AProtectedFolderOthersMayWriteIsRefusedNotRepaired()
    {
        var executable = Executable(Game);
        WriteVerified(executable, Build);
        var area = Area();
        var folder = Directory.CreateDirectory(Protected);
        var security = folder.GetAccessControl();
        security.AddAccessRule(new FileSystemAccessRule(new SecurityIdentifier(WellKnownSidType.BuiltinUsersSid, null),
            FileSystemRights.Modify, AccessControlType.Allow));
        folder.SetAccessControl(security);

        var error = Assert.Throws<CollectorException>(() =>
            ElevatedOodleGate.Enter(Options(executable), elevated: true, _root.Path, RotatingFileLogger.Disabled, area));

        Assert.True(ElevatedOodleGate.RefusedFolder(error));
        Assert.Empty(Directory.EnumerateFileSystemEntries(Protected));
    }

    private ElevatedOodleGate Enter(string executable, RotatingFileLogger logger) =>
        ElevatedOodleGate.Enter(Options(executable), elevated: true, _root.Path, logger, Area());

    private static CaptureStartOptions Options(string? executable) => new(
        "test", 1, null, null, OodleMode.FfxivTcp, null, executable, Region.Cn, Build);

    private void WriteVerified(string executable, string build) => OodleSignatureTestFiles.WriteFor(
        _root.Combine(OodleSignatureProfile.DirectoryName), "cn.verified", build, executable,
        status: OodleSignatureProfile.VerifiedStatus);

    private string Executable(byte[] bytes)
    {
        var path = _root.Combine("game", Guid.NewGuid().ToString("N") + ".exe");
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        File.WriteAllBytes(path, bytes);
        return path;
    }

    private static bool Pinned(string path)
    {
        try
        {
            File.OpenWrite(path).Dispose();
            return false;
        }
        catch (IOException)
        {
            return true;
        }
    }

    private RotatingFileLogger NewLogger() =>
        new(_root.Combine("logs"), new TestClock(DateTimeOffset.UnixEpoch.AddYears(56)));

    /// <summary>A monitor that reports what it can see at each stage of a start.</summary>
    private sealed class ProbeMonitor(Action<string> look) : IMachinaMonitor
    {
        public void Prepare() => look("prepare");

        public void Start() => look("start");

        public void Stop()
        {
        }

        public void Dispose()
        {
        }

        public void DetachCallbacks()
        {
        }
    }
}
