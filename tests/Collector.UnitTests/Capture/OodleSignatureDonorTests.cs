using System.Buffers.Binary;
using System.Reflection;
using Machina.FFXIV.Oodle;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Decoded;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Review 2026-12-14, items 3 and 50, and the second round's item 2: a donor's patterns run Machina on an executable
/// they were never verified on, so a donor is guarded like a set found on this machine - its marker written before
/// Machina gets it, removed once it has decoded the game stream or the round stops cleanly - and a marker left behind holds
/// it back only after a second leftover in a row, for a day or until another version. Its fit to an executable is read
/// once per executable. Serialized with the other tests that touch Machina's process-wide Oodle factory.
/// </summary>
[Collection(MachinaOodleRuntimeCollection.Name)]
public sealed class OodleSignatureDonorTests : IDisposable
{
    private const string DonorBuild = "2026.08.05.0000.0000";
    private const string NewBuild = "2026.09.01.0000.0000";
    private const BindingFlags PrivateStatic = BindingFlags.Static | BindingFlags.NonPublic;

    private static readonly FieldInfo NativeField = typeof(OodleFactory).GetField("_oodleNative", PrivateStatic)!;
    private static readonly FieldInfo ImplementationField = typeof(OodleFactory).GetField("_oodleImplementation", PrivateStatic)!;
    private static readonly object FactoryLock = typeof(OodleFactory).GetField("_lock", PrivateStatic)!.GetValue(null)!;

    private readonly TempDirectory _root = new("OodleDonor");

    public void Dispose()
    {
        lock (FactoryLock) NativeField.SetValue(null, null);
        _root.Dispose();
    }

    private string Data => _root.Combine("data");

    /// <summary>Item 50: a restart, a fault retry or a path replacement does not read the whole file again.</summary>
    [Fact]
    public void ADonorsFitIsReadOncePerExecutable()
    {
        var (image, executable) = OodleSignatureTestFiles.NativeFixtureAsExecutable(_root.Path);
        OodleSignatureTestFiles.WriteDonor(_root.Path, image, DonorBuild, OodleSignatureProfile.VerifiedStatus);
        var options = Options(executable) with { GameBuild = "2026.09.10.0000.0000" };
        using (var first = OodleSignatureRuntime.TryCreate(options, _root.Path))
        {
            Assert.True(first!.IsPatternFallback);
        }

        // The file can no longer be read at all; the conclusion about it still stands.
        using (new FileStream(executable, FileMode.Open, FileAccess.Read, FileShare.None))
        {
            using var again = OodleSignatureRuntime.TryCreate(options, _root.Path);
            Assert.True(again!.IsPatternFallback);
        }
    }

    /// <summary>
    /// Through a start: the donor's marker is on disk by the time Machina's native slot is first touched, and an
    /// install that is refused removes it again and leaves the built-in table in force. The slot holds a probe whose
    /// release fails, so the install stops there (a successful install needs a real client).
    /// </summary>
    [Fact]
    public void ADonorsMarkerIsWrittenBeforeMachinaGetsItAndARefusedInstallRemovesIt()
    {
        var (image, executable) = OodleSignatureTestFiles.NativeFixtureAsExecutable(_root.Path);
        OodleSignatureTestFiles.WriteDonor(_root.Path, image, DonorBuild, OodleSignatureProfile.VerifiedStatus);
        var marker = OodleSignatureRuntime.CrashSentinelPath(Data, GameExecutableHash.Compute(executable)!)!;
        var native = DispatchProxy.Create<IOodleNative, OodleSignatureRuntimeTests.FailingNative>();
        var probe = (OodleSignatureRuntimeTests.FailingNative)native;
        probe.MarkerPath = marker;
        probe.FailOnlyFirst = true;
        var implementation = ReadImplementation();
        lock (FactoryLock) NativeField.SetValue(null, native);
        WriteImplementation(OodleImplementation.FfxivTcp);
        var source = Source();
        try
        {
            source.Start(Options(executable), new NullCaptureObserver());

            Assert.True(probe.Attempts > 0, "the install must have reached Machina's native slot");
            Assert.True(probe.MarkerPresentAtFirstAttempt, "the marker must be written before Machina gets the donor");
            Assert.False(File.Exists(marker), "a refused install leaves no marker behind");
            Assert.Equal(OodleSignatureUse.Builtin, source.SignatureUse);
            source.Stop();
        }
        finally
        {
            probe.Fail = false;
            source.Dispose();
            WriteImplementation(implementation);
        }
    }

    /// <summary>
    /// A donor in force is reported as CANDIDATE, never as its own VERIFIED, and its marker goes once the round has read
    /// as many game messages as only the decompressed game stream delivers. A keep-alive proves nothing about the set,
    /// and neither do the first IPC segments (review 2026-12-16, M25): Machina hands on a bundle that is not compressed
    /// without calling Oodle at all, and at the title screen the lobby connection delivers its few IPC segments before
    /// the zone connection begins - ten in the cn.2026.08.05 evidence trace.
    /// </summary>
    [Fact]
    public void ADonorsMarkerGoesOnlyOnceTheRoundHasReadTheGameStream()
    {
        var (image, executable) = OodleSignatureTestFiles.NativeFixtureAsExecutable(_root.Path);
        OodleSignatureTestFiles.WriteDonor(_root.Path, image, DonorBuild, OodleSignatureProfile.VerifiedStatus);
        var marker = OodleSignatureRuntime.CrashSentinelPath(Data, GameExecutableHash.Compute(executable)!)!;
        using var donor = OodleSignatureRuntime.TryCreate(Options(executable), _root.Path, dataDirectory: Data)!;
        Assert.True(donor.IsPatternFallback);
        Assert.Null(donor.ExpectedRvas);
        using var source = new MachinaCaptureSource(_ => new MachinaCleanupTests.NativeMonitor());
        source.Start(new CaptureStartOptions("synthetic", 42, null, null, OodleMode.LibraryTcp, null, null),
            new NullCaptureObserver());
        donor.ArmCrashSentinel();
        source.KeepSignatureRuntimeForTest(donor);
        Assert.True(File.Exists(marker));
        Assert.Equal(new OodleSignatureUse(OodleSignatureRuntime.PatternFallbackSource, donor.Profile.Id,
            OodleSignatureProfile.CandidateStatus), source.SignatureUse);

        var stream = new DecodedTcpStream("stream", "tuple");
        source.OnMessage(stream, 0L, Segment(segmentType: 7, length: 16), MessageDirection.Inbound);
        Assert.True(File.Exists(marker), "a keep-alive proves nothing about the set");
        for (var read = 1; read < MachinaCaptureSource.DecodedStreamIpcSegments; read++)
        {
            source.OnMessage(stream, 0L, Segment(FfxivFraming.SegmentTypeIpc, 32), MessageDirection.Inbound);
        }

        Assert.True(File.Exists(marker), "the lobby's few IPC segments may never have passed through Oodle");
        source.OnMessage(stream, 0L, Segment(FfxivFraming.SegmentTypeIpc, 32), MessageDirection.Inbound);
        Assert.False(File.Exists(marker), "the game stream decoded with the set proves it");
    }

    /// <summary>
    /// Second round, item 2. One marker left behind - a crash, or only a Collector ended at the title screen - costs the
    /// next round nothing: the donor is tried once more. A second leftover in a row holds it back, says so in the
    /// diagnostics, and keeps the marker.
    /// </summary>
    [Fact]
    public void ALeftoverMarkerHoldsTheDonorBackOnlyTheSecondTimeInARow()
    {
        var (image, executable) = OodleSignatureTestFiles.NativeFixtureAsExecutable(_root.Path);
        OodleSignatureTestFiles.WriteDonor(_root.Path, image, DonorBuild, OodleSignatureProfile.VerifiedStatus);
        var marker = OodleSignatureRuntime.CrashSentinelPath(Data, GameExecutableHash.Compute(executable)!)!;
        using var logger = new RotatingFileLogger(_root.Combine("logs"), new TestClock(DateTimeOffset.UnixEpoch.AddYears(56)));
        UserText? notice = null;

        using (var first = OodleSignatureRuntime.TryCreate(Options(executable), _root.Path, logger, dataDirectory: Data))
        {
            first!.ArmCrashSentinel();
        }

        Assert.Equal(1, OodleCrashMarker.Read(marker)!.Attempts);
        using (var retried = OodleSignatureRuntime.TryCreate(Options(executable), _root.Path, logger, dataDirectory: Data,
                   notice: text => notice = text))
        {
            Assert.True(retried!.IsPatternFallback);
            Assert.Null(notice);
            retried.ArmCrashSentinel();
        }

        var second = OodleCrashMarker.Read(marker)!;
        Assert.Equal(2, second.Attempts);
        Assert.Equal(OodleCrashMarker.CurrentVersion, second.CollectorVersion);
        Assert.Equal(GameExecutableHash.Compute(executable), second.ExeSha256);

        var before = File.ReadAllLines(logger.CurrentPath).Length;
        Assert.Null(OodleSignatureRuntime.TryCreate(Options(executable), _root.Path, logger, dataDirectory: Data,
            notice: text => notice = text));

        Assert.Equal(CollectorTexts.CaptureOodleTemporarySignaturePaused(), notice);
        var lines = File.ReadAllLines(logger.CurrentPath)[before..];
        Assert.Contains(lines, line => line.Contains("\"source\":\"builtin\"", StringComparison.Ordinal) &&
            line.Contains("not searched again", StringComparison.Ordinal));
        // Ordinary recording never writes code excerpts, held back or not.
        Assert.DoesNotContain(lines, line => line.Contains("oodle_signature_sections", StringComparison.Ordinal));
        Assert.True(File.Exists(marker));
    }

    /// <summary>Second round, item 2: what a leftover marker holds back, and for how long.</summary>
    [Fact]
    public void AMarkerHoldsOnlyARepeatedLeftoverOfThisVersionForADay()
    {
        var now = new DateTimeOffset(2026, 12, 14, 12, 0, 0, TimeSpan.Zero);
        var once = OodleCrashMarker.Next("ab", null, now);
        var twice = OodleCrashMarker.Next("ab", once, now);

        Assert.Equal(1, once.Attempts);
        Assert.False(once.Holds(now));
        Assert.Equal(2, twice.Attempts);
        Assert.True(twice.Holds(now.AddHours(23)));
        Assert.False(twice.Holds(now + OodleCrashMarker.HoldFor));
        Assert.False((twice with { CollectorVersion = "0.0.0-older" }).Holds(now));
        Assert.False(twice.Holds(now.AddMinutes(-1)), "a stamp in the future holds nothing");
        Assert.Equal(1, OodleCrashMarker.Next("ab", twice with { CollectorVersion = "0.0.0-older" }, now).Attempts);

        var path = _root.Combine("marker");
        File.WriteAllText(path, twice.Format());
        Assert.Equal(twice, OodleCrashMarker.Read(path));
        // The older form held the hash alone: one leftover of an unknown version, which holds nothing back.
        File.WriteAllText(path, new string('a', 64) + Environment.NewLine);
        var legacy = OodleCrashMarker.Read(path)!;
        Assert.Equal(1, legacy.Attempts);
        Assert.False(legacy.Holds(now));
    }

    private MachinaCaptureSource Source() => new(
        _ => new MachinaCleanupTests.NativeMonitor(), connectionCounter: (_, _) => 0,
        oodleTempManifestPath: Path.Combine(Data, "oodle-temp-copies.json"), profileRoot: _root.Path);

    private static CaptureStartOptions Options(string executable) => new(
        "test", 1, null, null, OodleMode.FfxivTcp, null, executable, Region.Cn, NewBuild);

    private static byte[] Segment(ushort segmentType, int length)
    {
        var bytes = new byte[length];
        BinaryPrimitives.WriteUInt32LittleEndian(bytes.AsSpan(0, 4), (uint)length);
        BinaryPrimitives.WriteUInt16LittleEndian(bytes.AsSpan(12, 2), segmentType);
        return bytes;
    }

    private static OodleImplementation ReadImplementation()
    {
        lock (FactoryLock) return (OodleImplementation)ImplementationField.GetValue(null)!;
    }

    private static void WriteImplementation(OodleImplementation implementation)
    {
        lock (FactoryLock) ImplementationField.SetValue(null, implementation);
    }
}
