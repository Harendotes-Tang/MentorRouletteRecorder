using System.Buffers.Binary;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Machina.FFXIV.Memory;
using Machina.FFXIV.Oodle;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Profiles;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Exercises the unmanaged-image and Machina-static-state failure boundaries without reading
/// a real game executable. These tests do not run in parallel because OodleFactory owns one
/// process-wide native instance.
/// </summary>
[Collection(MachinaOodleRuntimeCollection.Name)]
public sealed class OodleSignatureRuntimeTests : IDisposable
{
    private const string Build = "2026.08.05.0000.0000";
    private const BindingFlags PrivateStatic = BindingFlags.Static | BindingFlags.NonPublic;

    private static readonly FieldInfo NativeField =
        typeof(OodleFactory).GetField("_oodleNative", PrivateStatic)
        ?? throw new InvalidOperationException("Machina OodleFactory._oodleNative is unavailable.");

    private static readonly FieldInfo ImplementationField =
        typeof(OodleFactory).GetField("_oodleImplementation", PrivateStatic)
        ?? throw new InvalidOperationException("Machina OodleFactory._oodleImplementation is unavailable.");

    private static readonly object FactoryLock =
        typeof(OodleFactory).GetField("_lock", PrivateStatic)?.GetValue(null)
        ?? throw new InvalidOperationException("Machina OodleFactory._lock is unavailable.");

    private readonly TempDirectory _root = new("OodleRuntime");

    [Theory]
    [InlineData("missing_dos_header")]
    [InlineData("invalid_pe_offset")]
    [InlineData("missing_pe_signature")]
    [InlineData("pe32_instead_of_pe32_plus")]
    [InlineData("zero_image_size")]
    public void ScannerRefusesMalformedPeImages(string malformedCase)
    {
        var profile = LoadProfileForBytes([0x00]);
        var scanner = new OodleSignatureScan(profile);
        var image = BuildMalformedPe(malformedCase);
        var memory = Marshal.AllocHGlobal(image.Length);
        try
        {
            Marshal.Copy(image, 0, memory, image.Length);

            var error = Assert.Throws<InvalidDataException>(() => scanner.Read(memory));

            Assert.Contains("mapped Oodle image", error.Message, StringComparison.Ordinal);
            Assert.Empty(scanner.LastResults);
        }
        finally
        {
            Marshal.FreeHGlobal(memory);
        }
    }

    /// <summary>
    /// Review 2026-12-14, item 3. A call whose target is not where the expected RVAs put it is
    /// never handed to Machina, which writes its allocator hooks and binds its delegates at what the
    /// scan returns before any later check could refuse it. The scan still reports where it landed.
    /// </summary>
    [Fact]
    public void TheScannerWithholdsACallThatResolvesAwayFromItsExpectedRva()
    {
        var (image, patterns, targets) = MappedImageWithEverySignature();
        var profile = OodleSignatureProfile.Discovered(Region.Cn, Build, new string('a', 64), image.Length, patterns);
        var memory = Marshal.AllocHGlobal(image.Length);
        try
        {
            Marshal.Copy(image, 0, memory, image.Length);

            Assert.Equal(targets, new OodleSignatureScan(profile).Read(memory));
            Assert.Equal(targets, new OodleSignatureScan(profile, targets).Read(memory));

            var expected = new Dictionary<SignatureType, int>(targets)
            {
                [SignatureType.OodleNetwork1TCP_Train] = targets[SignatureType.OodleNetwork1TCP_Train] + 0x40,
            };
            var scan = new OodleSignatureScan(profile, expected);
            var resolved = scan.Read(memory);

            Assert.False(resolved.ContainsKey(SignatureType.OodleNetwork1TCP_Train));
            Assert.Equal(targets.Count - 1, resolved.Count);
            Assert.Equal(targets[SignatureType.OodleNetwork1TCP_Train],
                scan.LastResults.Single(result => result.Type == SignatureType.OodleNetwork1TCP_Train).ResolvedRva);
        }
        finally
        {
            Marshal.FreeHGlobal(memory);
        }
    }

    [Fact]
    public void FailedInstallClearsMachinaNative_WhenValidPeHasNoProfileSignatures()
    {
        var executable = NativeFixtureAsExecutable().Executable;
        WriteProfileForExecutable(executable);
        var options = new CaptureStartOptions(
            "test", 1, null, null, OodleMode.FfxivTcp, null, executable, Region.Cn, Build,
            AllowCandidateOodleSignature: true);
        using var logger = NewLogger();
        using var runtime = OodleSignatureRuntime.TryCreate(options, _root.Path, logger);
        Assert.NotNull(runtime);

        var originalImplementation = ReadImplementation();
        ClearMachinaNative();
        try
        {
            var error = Assert.Throws<CollectorException>(() => runtime!.Install());

            Assert.Equal(ErrorCodes.Internal, error.Code);
            // Audit 2026-10-20, A2-4: any failure here - a full temp folder, an antivirus scan, a
            // profile that no longer fits - reads the same neutral sentence; the tool a maintainer
            // regenerates the profile with is named in the local log only.
            Assert.Equal(MentorRecorder.Collector.Contracts.Texts.CollectorTexts.CaptureOodleProfileLoadFailed(), error.Text);
            Assert.DoesNotContain("tools/", error.Message, StringComparison.Ordinal);
            Assert.DoesNotContain("签名档案", error.Message, StringComparison.Ordinal);
            Assert.Contains(File.ReadAllLines(logger.CurrentPath), line =>
                line.Contains("oodle_signature_override_failed", StringComparison.Ordinal) &&
                line.Contains("oodle-signature-finder", StringComparison.Ordinal));
            Assert.Null(ReadMachinaNative());
        }
        finally
        {
            runtime!.Dispose();
            ClearMachinaNative();
            WriteImplementation(originalImplementation);
        }
    }

    [Fact]
    public void NativeUninitializeFailureIsVisibleAndKeepsRuntimeForRetry()
    {
        var profile = LoadProfileForBytes([0]);
        var runtime = (OodleSignatureRuntime)Activator.CreateInstance(typeof(OodleSignatureRuntime),
            BindingFlags.Instance | BindingFlags.NonPublic, null,
            new object?[] { "synthetic", OodleImplementation.FfxivTcp, profile, RotatingFileLogger.Disabled, null }, null)!;
        var native = DispatchProxy.Create<IOodleNative, FailingNative>();
        var proxy = (FailingNative)native;
        var args = new object?[] { null, null };
        Assert.True((bool)typeof(OodleSignatureRuntime).GetMethod("TryGetRuntimeContract", PrivateStatic)!.Invoke(null, args)!);
        void Set(string name, object value) => typeof(OodleSignatureRuntime).GetField(name, BindingFlags.Instance | BindingFlags.NonPublic)!.SetValue(runtime, value);
        Set("_contract", args[0]!);
        Set("_installedNative", native);
        Set("_installed", true);
        lock (FactoryLock) NativeField.SetValue(null, native);
        try
        {
            // The native call itself failed (R4, L-C9): any exception thrown before it would pass ThrowsAny.
            var error = Assert.Throws<CollectorException>(runtime.Dispose);
            Assert.IsType<IOException>(error.InnerException);
            Assert.Equal(1, proxy.Attempts);
            Assert.Same(native, ReadMachinaNative());
            proxy.Fail = false;
            runtime.Dispose();
            Assert.Null(ReadMachinaNative());
            Assert.Equal(2, proxy.Attempts);
        }
        finally { proxy.Fail = false; runtime.Dispose(); ClearMachinaNative(); }
    }

    public class FailingNative : DispatchProxy
    {
        public bool Fail = true;
        public bool FailOnlyFirst;
        public int Attempts;
        public string? MarkerPath;
        public bool MarkerPresentAtFirstAttempt;
        protected override object? Invoke(MethodInfo? targetMethod, object?[]? args)
        {
            if (targetMethod!.Name == "UnInitialize")
            {
                if (Attempts == 0 && MarkerPath is not null) MarkerPresentAtFirstAttempt = File.Exists(MarkerPath);
                Attempts++;
                if (Fail && !(FailOnlyFirst && Attempts > 1)) throw new IOException("synthetic uninitialize fault");
            }
            return targetMethod.ReturnType == typeof(bool) ? false : null;
        }
    }

    [Fact]
    public void FailedInstallRetainsNativeWhoseRollbackCannotUninitialize()
    {
        var runtime = (OodleSignatureRuntime)Activator.CreateInstance(typeof(OodleSignatureRuntime),
            BindingFlags.Instance | BindingFlags.NonPublic, null,
            new object?[] { "synthetic", OodleImplementation.FfxivTcp, LoadProfileForBytes([0]), RotatingFileLogger.Disabled, null }, null)!;
        var native = DispatchProxy.Create<IOodleNative, FailingNative>();
        var proxy = (FailingNative)native;
        var originalImplementation = ReadImplementation();
        lock (FactoryLock) NativeField.SetValue(null, native);
        WriteImplementation(OodleImplementation.FfxivTcp);
        try
        {
            Assert.Throws<CollectorException>(runtime.Install);
            var rolledBack = proxy.Attempts;
            Assert.True(rolledBack >= 1, "the failed install must have tried to release the native it installed");
            // Each release reached the native call and failed there (R4, L-C9), and the native stays for the retry.
            var error = Assert.Throws<CollectorException>(runtime.Dispose);
            Assert.IsType<IOException>(error.InnerException);
            Assert.Equal(rolledBack + 1, proxy.Attempts);
            Assert.Same(native, ReadMachinaNative());
            proxy.Fail = false;
            runtime.Dispose();
            Assert.Null(ReadMachinaNative());
            Assert.Equal(rolledBack + 2, proxy.Attempts);
        }
        finally { proxy.Fail = false; runtime.Dispose(); ClearMachinaNative(); WriteImplementation(originalImplementation); }
    }

    [Fact]
    public void ANewBuildWithoutItsOwnProfileBorrowsTheNewestVerifiedPatterns()
    {
        var (image, executable) = NativeFixtureAsExecutable();
        // The donor is bound to another executable (hash of other bytes) on an older build,
        // and each of its patterns occurs exactly once in this image.
        WriteDonorProfile(image, "2026.08.05.0000.0000", OodleSignatureProfile.VerifiedStatus);
        var options = new CaptureStartOptions(
            "test", 1, null, null, OodleMode.FfxivTcp, null, executable, Region.Cn, "2026.09.01.0000.0000");

        using var runtime = OodleSignatureRuntime.TryCreate(options, _root.Path);

        Assert.NotNull(runtime);
        Assert.True(runtime!.IsPatternFallback);
        Assert.Equal(OodleSignatureRuntime.PatternFallbackSource, runtime.SourceToken);
        Assert.Equal("2026.08.05.0000.0000", runtime.Profile.GameBuild);
    }

    [Fact]
    public void ExactCandidateDoesNotDisplaceVerifiedDonorDuringRecording()
    {
        var (image, executable) = NativeFixtureAsExecutable();
        WriteDonorProfile(image, "2026.08.05.0000.0000", OodleSignatureProfile.VerifiedStatus);
        const string build = "2026.11.25.0000.0000";
        OodleSignatureTestFiles.WriteFor(_root.Combine(OodleSignatureProfile.DirectoryName),
            "cn.candidate", build, executable);
        var options = new CaptureStartOptions(
            "test", 1, null, null, OodleMode.FfxivTcp, null, executable, Region.Cn, build);

        using var recording = OodleSignatureRuntime.TryCreate(options, _root.Path);
        Assert.NotNull(recording);
        Assert.True(recording.IsPatternFallback);
        Assert.Equal(OodleSignatureProfile.VerifiedStatus, recording.Profile.Status);
        // Review 2026-12-14, item 3: the donor's calls must land where the exact CANDIDATE recorded
        // them, and the status in force is not the donor's VERIFIED: its patterns were never
        // verified on this executable.
        var candidate = OodleSignatureProfile.TryLoad(
            _root.Combine(OodleSignatureProfile.DirectoryName, "cn.candidate.json"), out _)!;
        Assert.Equal(candidate.ResolvedRvas, recording.ExpectedRvas);
        Assert.Equal(OodleSignatureProfile.CandidateStatus, recording.StatusToken);

        using var trace = OodleSignatureRuntime.TryCreate(
            options with { AllowCandidateOodleSignature = true }, _root.Path);
        Assert.NotNull(trace);
        Assert.Equal("cn.candidate", trace.Profile.Id);
        Assert.Equal(candidate.ResolvedRvas, trace.ExpectedRvas);
    }

    [Fact]
    public void ACandidateDonorOrAPatternThatDoesNotFitFallsBackToBuiltin()
    {
        var (image, executable) = NativeFixtureAsExecutable();
        var options = new CaptureStartOptions(
            "test", 1, null, null, OodleMode.FfxivTcp, null, executable, Region.Cn, "2026.09.01.0000.0000");

        WriteDonorProfile(image, "2026.08.05.0000.0000", OodleSignatureProfile.CandidateStatus);
        Assert.Null(OodleSignatureRuntime.TryCreate(options, _root.Path));

        foreach (var file in Directory.EnumerateFiles(_root.Combine(OodleSignatureProfile.DirectoryName)))
        {
            File.Delete(file);
        }

        WriteDonorProfile(image, "2026.08.05.0000.0000", OodleSignatureProfile.VerifiedStatus, fit: false);
        Assert.Null(OodleSignatureRuntime.TryCreate(options, _root.Path));
    }

    /// <summary>
    /// Audit 2026-11-26, A2-1. A donor runs in ordinary recording, so a pattern of it that still
    /// matches exactly once - but in a section the header does not mark executable - is refused
    /// like a discovered one, and the built-in table is used instead.
    /// </summary>
    [Fact]
    public void ADonorPatternThatMatchesOnlyOutsideCodeIsRejected()
    {
        var (image, executable) = NativeFixtureAsExecutable();
        var data = OodleSignatureRuntime.PeSections(image).First(section => !section.Executable && section.RawSize > 0x200);
        const string planted = "de ad be ef 01 02 03 04 e8";
        var at = data.RawOffset + 0x100;
        var bytes = planted.Split(' ').Select(part => Convert.ToByte(part, 16)).ToArray();
        bytes.CopyTo(image, at);
        BinaryPrimitives.WriteInt32LittleEndian(image.AsSpan(at + bytes.Length, 4), 0x10);
        File.WriteAllBytes(executable, image);
        WriteDonorProfile(image, "2026.08.05.0000.0000", OodleSignatureProfile.VerifiedStatus,
            replace: new[] { (SignatureType.OodleNetwork1TCP_Train, planted) });

        // The plain gate would take it: one match, a target inside the file.
        Assert.True(OodleSignaturePattern.TryParse(planted, out var pattern, out _));
        Assert.Equal(new[] { at }, OodleSignaturePattern.FindAll(pattern, image, limit: 2));
        Assert.False(OodleSignatureDiscovery.IsCallSite(image, OodleSignatureRuntime.PeSections(image), at, pattern));
        var options = new CaptureStartOptions(
            "test", 1, null, null, OodleMode.FfxivTcp, null, executable, Region.Cn, "2026.09.01.0000.0000");
        using var logger = NewLogger();

        Assert.Null(OodleSignatureRuntime.TryCreate(options, _root.Path, logger));

        var lines = File.ReadAllLines(logger.CurrentPath);
        Assert.Contains(lines, line => line.Contains("oodle_signature_donor_rejected", StringComparison.Ordinal) &&
            line.Contains("OodleNetwork1TCP_Train is not a call inside code", StringComparison.Ordinal));
        Assert.DoesNotContain(lines, line => line.Contains(OodleSignatureRuntime.PatternFallbackSource, StringComparison.Ordinal));
    }

    /// <summary>
    /// Audit 2026-12-06, A2a-2 (the second half of 11-26 A2-1). Each donor signature must settle on a call of its own:
    /// two patterns of different lengths that end on the same call inside code each pass every other gate, yet would
    /// have Machina call one function for two roles. Such a donor is refused, and the built-in table is used instead.
    /// </summary>
    [Fact]
    public void ADonorWhoseTwoSignaturesSettleOnOneCallIsRejected()
    {
        var (image, executable) = NativeFixtureAsExecutable();
        var sections = OodleSignatureRuntime.PeSections(image);
        var code = sections.First(section => section.Executable && section.RawSize > 0x1000);
        string? shorter = null;
        string? longer = null;
        for (var site = code.RawOffset + code.RawSize / 2; shorter is null && site + 13 < code.RawOffset + code.RawSize; site++)
        {
            if (image[site + 8] != 0xe8)
            {
                continue;
            }

            var text = string.Join(' ', image.AsSpan(site, 9).ToArray().Select(b => b.ToString("x2")));
            Assert.True(OodleSignaturePattern.TryParse(text, out var pattern, out _));
            var hits = OodleSignaturePattern.FindAll(pattern, image, limit: 2);
            var target = hits.Count == 1 ? OodleSignaturePattern.ResolveRelativeTarget(image, hits[0], pattern.Length) : null;
            if (hits.Count == 1 && target is > 0 && target < image.Length &&
                OodleSignatureDiscovery.IsCallSite(image, sections, site, pattern))
            {
                shorter = text;
                // Four more bytes in front: still exactly one match, ending on the very same call.
                longer = string.Join(' ', image.AsSpan(site - 4, 13).ToArray().Select(b => b.ToString("x2")));
            }
        }

        Assert.NotNull(shorter);
        WriteDonorProfile(image, "2026.08.05.0000.0000", OodleSignatureProfile.VerifiedStatus,
            replace: new[] { (SignatureType.OodleNetwork1TCP_Train, shorter!), (SignatureType.OodleNetwork1UDP_Train, longer!) });
        var options = new CaptureStartOptions(
            "test", 1, null, null, OodleMode.FfxivTcp, null, executable, Region.Cn, "2026.09.01.0000.0000");
        using var logger = NewLogger();

        Assert.Null(OodleSignatureRuntime.TryCreate(options, _root.Path, logger));

        var lines = File.ReadAllLines(logger.CurrentPath);
        Assert.Contains(lines, line => line.Contains("oodle_signature_donor_rejected", StringComparison.Ordinal) &&
            line.Contains("settles on a call another signature already uses", StringComparison.Ordinal));
        Assert.DoesNotContain(lines, line => line.Contains(OodleSignatureRuntime.PatternFallbackSource, StringComparison.Ordinal));
    }

    /// <summary>
    /// 2026-11-20. A region with no profile of its own has no donor either. A round the player
    /// started (the only place a CANDIDATE may be used) searches the executable with every
    /// pattern this installation knows, another region's included; ordinary recording does not.
    /// </summary>
    [Fact]
    public void ARegionWithoutAnyProfileIsSearchedOnlyWhereACandidateIsAllowed()
    {
        var (image, executable) = NativeFixtureAsExecutable();
        WriteDonorProfile(image, "2026.08.05.0000.0000", OodleSignatureProfile.VerifiedStatus);
        var recording = new CaptureStartOptions(
            "test", 1, null, null, OodleMode.FfxivTcp, null, executable, Region.Global, "2026.11.03.0000.0000");

        Assert.Null(OodleSignatureRuntime.TryCreate(recording, _root.Path));

        using var runtime = OodleSignatureRuntime.TryCreate(
            recording with { AllowCandidateOodleSignature = true }, _root.Path);

        Assert.NotNull(runtime);
        Assert.True(runtime!.IsPatternFallback);
        Assert.Equal("discovered.global.2026.11.03.0000.0000", runtime.Profile.Id);
        Assert.Equal(OodleSignatureProfile.CandidateStatus, runtime.Profile.Status);
        Assert.Equal(Enum.GetValues<SignatureType>().Length, runtime.Profile.Signatures.Count);
    }

    /// <summary>
    /// The excerpts of the executable's code are the last resort (owner, 2026-11-20): a search
    /// that settled all twelve writes none, one that could not writes them once, with the whole
    /// hash and the section table a maintainer needs beside them.
    /// </summary>
    [Fact]
    public void CodeExcerptsAreLoggedOnlyWhenTheSearchCouldNotSettleEverySignature()
    {
        var (image, executable) = NativeFixtureAsExecutable();
        var options = new CaptureStartOptions(
            "test", 1, null, null, OodleMode.FfxivTcp, null, executable, Region.Global, "2026.11.03.0000.0000",
            AllowCandidateOodleSignature: true);
        using var logger = NewLogger();

        WriteDonorProfile(image, "2026.08.05.0000.0000", OodleSignatureProfile.VerifiedStatus);
        using (var found = OodleSignatureRuntime.TryCreate(options, _root.Path, logger))
        {
            Assert.NotNull(found);
        }

        var lines = File.ReadAllLines(logger.CurrentPath);
        Assert.Contains(lines, line => line.Contains("oodle_signature_discovery", StringComparison.Ordinal) &&
            line.Contains("\"complete\":true", StringComparison.Ordinal));
        Assert.DoesNotContain(lines, line => line.Contains("oodle_signature_context", StringComparison.Ordinal));
        Assert.DoesNotContain(lines, line => line.Contains("oodle_signature_sections", StringComparison.Ordinal));

        // No pattern of this installation fits this file: nothing to use, and the last resort.
        // The file has one place two bytes off the built-in TCP_Train pattern, so there is at
        // least one near miss to show (audit 2026-11-20, A2-4: the check used to pass with none).
        foreach (var file in Directory.EnumerateFiles(_root.Combine(OodleSignatureProfile.DirectoryName)))
        {
            File.Delete(file);
        }

        var synthetic = _root.Combine("synthetic", "ffxiv_dx11.exe");
        Directory.CreateDirectory(Path.GetDirectoryName(synthetic)!);
        File.WriteAllBytes(synthetic, OodleSignatureDiscoveryTests.ImageWith((0x400, "41 83 fc 02 75 0a 48 8b 0f e8")));
        Assert.Null(OodleSignatureRuntime.TryCreate(options with { GameExecutablePath = synthetic }, _root.Path, logger));

        lines = File.ReadAllLines(logger.CurrentPath)[lines.Length..];
        var discovery = Assert.Single(lines, line => line.Contains("oodle_signature_discovery", StringComparison.Ordinal));
        Assert.Contains("\"complete\":false", discovery, StringComparison.Ordinal);
        Assert.Contains("OodleNetwork1TCP_Train", discovery, StringComparison.Ordinal);
        // The whole hash survives the logger's redaction of long hexadecimal runs.
        Assert.DoesNotContain("[hex]", discovery, StringComparison.Ordinal);
        Assert.Single(lines, line => line.Contains("oodle_signature_sections", StringComparison.Ordinal));
        var context = lines.Where(line => line.Contains("oodle_signature_context", StringComparison.Ordinal)).ToArray();
        Assert.Contains(context, line =>
            line.Contains("\"signature\":\"OodleNetwork1TCP_Train\"", StringComparison.Ordinal) &&
            line.Contains("\"kind\":\"candidate\"", StringComparison.Ordinal) &&
            line.Contains("\"file_offset\":\"000003E0\"", StringComparison.Ordinal));
        Assert.All(context, line =>
        {
            Assert.Contains("\"reason\":\"incomplete\"", line, StringComparison.Ordinal);
            Assert.DoesNotContain("[hex]", line, StringComparison.Ordinal);
        });
    }

    /// <summary>
    /// Audit 2026-11-20, A1-2 / A2-4. A round that used a discovered set and read no IPC segment,
    /// but failed to decompress something, writes the excerpts when it stops - however many
    /// control segments (keep-alives) it framed. A round that read IPC writes none.
    /// </summary>
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void ADiscoveredSetThatReadNoIpcLogsTheCodeAroundItsCallSitesWhenTheRoundStops(bool ipcRead)
    {
        using var logger = NewLogger();
        using var runtime = DiscoveredRuntime(logger);
        var source = new MachinaCaptureSource(_ => new MachinaCleanupTests.NativeMonitor());
        source.Start(new CaptureStartOptions("synthetic", 42, null, null, OodleMode.LibraryTcp, null, null),
            new NullCaptureObserver());
        typeof(MachinaCaptureSource).GetField("_oodleSignatureRuntime", BindingFlags.Instance | BindingFlags.NonPublic)!
            .SetValue(source, runtime);
        var onMessage = typeof(MachinaCaptureSource).GetMethod("OnMessage", BindingFlags.Instance | BindingFlags.NonPublic)!;
        var onTrace = typeof(MachinaCaptureSource).GetMethod("OnMonitorTrace", BindingFlags.Instance | BindingFlags.NonPublic)!;
        var stream = new DecodedTcpStream("stream", "tuple");
        onMessage.Invoke(source, new object[] { stream, 0L, Segment(segmentType: 7, length: 16), MessageDirection.Inbound });
        if (ipcRead)
        {
            onMessage.Invoke(source, new object[] { stream, 0L, Segment(FfxivFraming.SegmentTypeIpc, 32), MessageDirection.Inbound });
        }

        onTrace.Invoke(source, new object[] { MachinaCaptureSource.DecodeFailureTraceMarkers[0] });
        var before = File.ReadAllLines(logger.CurrentPath).Length;

        source.Stop();

        var lines = File.ReadAllLines(logger.CurrentPath)[before..];
        var excerpts = lines.Where(line => line.Contains("oodle_signature_sections", StringComparison.Ordinal)).ToArray();
        if (ipcRead)
        {
            Assert.Empty(excerpts);
        }
        else
        {
            Assert.Contains("\"reason\":\"decode_failed\"", Assert.Single(excerpts), StringComparison.Ordinal);
        }
    }

    /// <summary>
    /// Audit 2026-11-20, A2-1. While a discovered set is in force a marker naming the executable's
    /// hash lies in the data directory, and a clean stop removes it. One left behind means that
    /// set's round died: the next round logs the code around its call sites with reason
    /// <c>crashed</c>, uses the built-in table and says so, and keeps the marker.
    /// </summary>
    [Fact]
    public void ADiscoveredSetWhoseRoundsDidNotStopCleanlyIsHeldBack()
    {
        var data = _root.Combine("data");
        using var logger = NewLogger();
        var options = DiscoveryOptions();
        var hash = GameExecutableHash.Compute(options.GameExecutablePath)!;
        var marker = OodleSignatureRuntime.CrashSentinelPath(data, hash)!;
        Assert.DoesNotContain(Path.GetFileName(options.GameExecutablePath!), marker, StringComparison.OrdinalIgnoreCase);

        // Written when the set is handed to Machina, removed by a clean stop of the source.
        using (var runtime = OodleSignatureRuntime.TryCreate(options, _root.Path, logger, dataDirectory: data))
        {
            Assert.True(runtime!.IsDiscovered);
            Assert.False(File.Exists(marker));
            runtime.ArmCrashSentinel();
            Assert.Equal(hash, OodleCrashMarker.Read(marker)!.ExeSha256);
            var source = new MachinaCaptureSource(_ => new MachinaCleanupTests.NativeMonitor());
            source.Start(new CaptureStartOptions("synthetic", 42, null, null, OodleMode.LibraryTcp, null, null),
                new NullCaptureObserver());
            source.KeepSignatureRuntimeForTest(runtime);
            source.Stop();
            Assert.False(File.Exists(marker));
        }

        // Two rounds in a row that never stopped leave it behind (review 2026-12-14, second round, item 2: one
        // leftover is tried once more).
        for (var round = 0; round < 2; round++)
        {
            using var runtime = OodleSignatureRuntime.TryCreate(options, _root.Path, logger, dataDirectory: data);
            Assert.True(runtime!.IsDiscovered);
            runtime.ArmCrashSentinel();
        }

        var before = File.ReadAllLines(logger.CurrentPath).Length;
        Assert.Null(OodleSignatureRuntime.TryCreate(options, _root.Path, logger, dataDirectory: data));

        var lines = File.ReadAllLines(logger.CurrentPath)[before..];
        Assert.DoesNotContain(lines, line => line.Contains("oodle_signature_discovery", StringComparison.Ordinal));
        Assert.Contains("\"reason\":\"crashed\"",
            Assert.Single(lines, line => line.Contains("oodle_signature_sections", StringComparison.Ordinal)),
            StringComparison.Ordinal);
        Assert.Contains(lines, line => line.Contains("oodle_signature_source", StringComparison.Ordinal) &&
            line.Contains("\"source\":\"builtin\"", StringComparison.Ordinal) &&
            line.Contains("not searched again", StringComparison.Ordinal));
        Assert.True(File.Exists(marker));
        Assert.Null(OodleSignatureRuntime.TryCreate(options, _root.Path, logger, dataDirectory: data));
        Assert.True(File.Exists(marker));
    }

    /// <summary>
    /// Review 2026-12-16 (G-1, docs/privacy-boundary.md section 4.4). Elevated, the marker lies in the pinned data
    /// directory and is reached only as a plain file of one name there: a second name of a file elsewhere is neither
    /// read as a marker - it counts as a leftover of no known version, which holds nothing back - nor written through
    /// when the set is armed, nor deleted when it is cleared.
    /// </summary>
    [Fact]
    public void ElevatedTheMarkerIsNeitherReadNorWrittenThroughASecondName()
    {
        using var root = new PinnedDataRoot("OodleRuntime");
        using var logger = NewLogger();
        var options = DiscoveryOptions();
        var hash = GameExecutableHash.Compute(options.GameExecutablePath)!;
        var marker = OodleSignatureRuntime.CrashSentinelPath(root.Path, hash)!;
        var now = DateTimeOffset.UtcNow;
        var elsewhere = Path.Combine(root.Protected, "held.marker");
        var held = OodleCrashMarker.Next(hash, OodleCrashMarker.Next(hash, null, now), now).Format();
        File.WriteAllText(elsewhere, held);
        HardLink.Create(marker, elsewhere);

        var read = OodleCrashMarker.Read(marker)!;
        Assert.Equal(string.Empty, read.ExeSha256);
        Assert.False(read.Holds(now));

        using (var runtime = OodleSignatureRuntime.TryCreate(options, _root.Path, logger, dataDirectory: root.Path))
        {
            Assert.True(runtime!.IsDiscovered);
            runtime.ArmCrashSentinel();
            runtime.ClearCrashSentinel();
        }

        Assert.Equal(held, File.ReadAllText(elsewhere));
        Assert.True(File.Exists(marker));
        Assert.Contains(File.ReadAllLines(logger.CurrentPath),
            line => line.Contains("oodle_signature_sentinel_failed", StringComparison.Ordinal));
    }

    /// <summary>
    /// Audit 2026-11-20, A2-1, through <see cref="OodleSignatureRuntime.Install"/> itself: the marker is
    /// on disk by the time Machina's native slot is first touched, and an install that is refused
    /// removes it again. Machina's slot holds a probe whose release fails, so the install stops there
    /// and never initialises the discovered set (a successful install needs a real client; not tested).
    /// </summary>
    [Fact]
    public void InstallingADiscoveredSetWritesItsMarkerFirstAndARefusedInstallRemovesIt()
    {
        var data = _root.Combine("data");
        var options = DiscoveryOptions();
        var marker = OodleSignatureRuntime.CrashSentinelPath(data, GameExecutableHash.Compute(options.GameExecutablePath)!)!;
        using var runtime = OodleSignatureRuntime.TryCreate(options, _root.Path, dataDirectory: data);
        Assert.True(runtime!.IsDiscovered);
        var native = DispatchProxy.Create<IOodleNative, FailingNative>();
        var probe = (FailingNative)native;
        probe.MarkerPath = marker;
        var originalImplementation = ReadImplementation();
        lock (FactoryLock) NativeField.SetValue(null, native);
        WriteImplementation(OodleImplementation.FfxivTcp);
        try
        {
            Assert.Throws<CollectorException>(runtime.Install);

            Assert.True(probe.Attempts > 0, "the install must have reached Machina's native slot");
            Assert.True(probe.MarkerPresentAtFirstAttempt, "the marker must be written before Machina gets the set");
            Assert.False(File.Exists(marker), "a refused install leaves no marker behind");
        }
        finally { probe.Fail = false; runtime.Dispose(); ClearMachinaNative(); WriteImplementation(originalImplementation); }
    }

    /// <summary>
    /// Audit 2026-11-20, A2-1. The live source keeps the marker in the Collector's data directory, the
    /// one beside its temp-copy manifest: a marker left there by a round that died makes the next
    /// round fall back to the built-in table without searching again.
    /// </summary>
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void TheCaptureSourceLooksForTheMarkerBesideItsTempManifest(bool failStart)
    {
        var data = _root.Combine("data");
        var options = DiscoveryOptions();
        var hash = GameExecutableHash.Compute(options.GameExecutablePath)!;
        var marker = OodleSignatureRuntime.CrashSentinelPath(data, hash)!;
        Directory.CreateDirectory(data);
        // A second leftover in a row from this version: held back (review 2026-12-14, second round, item 2).
        var now = DateTimeOffset.UtcNow;
        File.WriteAllText(marker, OodleCrashMarker.Next(hash, OodleCrashMarker.Next(hash, null, now), now).Format());
        using var logger = NewLogger();
        // Should the marker be missed, the discovered set's install stops at this probe instead of
        // initialising anything, and the assertions below fail.
        var native = DispatchProxy.Create<IOodleNative, FailingNative>();
        var probe = (FailingNative)native;
        var originalImplementation = ReadImplementation();
        lock (FactoryLock) NativeField.SetValue(null, native);
        WriteImplementation(OodleImplementation.FfxivTcp);
        var source = new MachinaCaptureSource(
            _ => new MachinaCleanupTests.NativeMonitor { FailStart = failStart },
            connectionCounter: (_, _) => 0, logger: logger,
            oodleTempManifestPath: Path.Combine(data, "oodle-temp-copies.json"));
        try
        {
            if (failStart)
                Assert.Throws<CollectorException>(() => source.Start(options, new NullCaptureObserver()));
            else
                source.Start(options, new NullCaptureObserver());

            var active = failStart ? OodleSignatureUse.None : OodleSignatureUse.Builtin;
            Assert.Equal(active with { Notice = CollectorTexts.CaptureOodleTemporarySignaturePaused() },
                source.SignatureUse);
            Assert.Contains(File.ReadAllLines(logger.CurrentPath), line =>
                line.Contains("oodle_signature_source", StringComparison.Ordinal) &&
                line.Contains("not searched again", StringComparison.Ordinal));
            source.Stop();
            Assert.True(File.Exists(marker));
        }
        finally
        {
            source.Dispose();
            probe.Fail = false;
            ClearMachinaNative();
            WriteImplementation(originalImplementation);
        }
    }

    /// <summary>A Global client with only a CN donor: the search finds all twelve in e_sqlite3.dll.</summary>
    private CaptureStartOptions DiscoveryOptions()
    {
        var (image, executable) = NativeFixtureAsExecutable();
        WriteDonorProfile(image, "2026.08.05.0000.0000", OodleSignatureProfile.VerifiedStatus);
        return new CaptureStartOptions(
            "test", 1, null, null, OodleMode.FfxivTcp, null, executable, Region.Global, "2026.11.03.0000.0000",
            AllowCandidateOodleSignature: true);
    }

    /// <summary>The test output's e_sqlite3.dll, a real x64 PE image, copied in as the client executable.</summary>
    private (byte[] Image, string Executable) NativeFixtureAsExecutable() => OodleSignatureTestFiles.NativeFixtureAsExecutable(_root.Path);

    /// <summary>A log under the test root, on a clock in 2026.</summary>
    private RotatingFileLogger NewLogger() =>
        new(_root.Combine("logs"), new TestClock(DateTimeOffset.UnixEpoch.AddYears(56)));

    private OodleSignatureRuntime DiscoveredRuntime(RotatingFileLogger logger)
    {
        var runtime = OodleSignatureRuntime.TryCreate(DiscoveryOptions(), _root.Path, logger);
        Assert.NotNull(runtime);
        Assert.True(runtime!.IsDiscovered);
        return runtime;
    }

    /// <summary>
    /// A minimal mapped PE32+ image holding one call site per signature, each a unique run ending on
    /// <c>e8</c> (<c>ff 15</c> for the allocator pair), with the patterns and the RVAs they resolve to.
    /// </summary>
    private static (byte[] Image, Dictionary<SignatureType, int[]> Patterns, Dictionary<SignatureType, int> Targets)
        MappedImageWithEverySignature()
    {
        const int peOffset = 0x80;
        const int optionalHeader = peOffset + 4 + 20;
        var image = new byte[0x1000];
        BinaryPrimitives.WriteUInt16LittleEndian(image.AsSpan(0, 2), 0x5a4d);
        BinaryPrimitives.WriteInt32LittleEndian(image.AsSpan(0x3c, 4), peOffset);
        BinaryPrimitives.WriteUInt32LittleEndian(image.AsSpan(peOffset, 4), 0x00004550);
        BinaryPrimitives.WriteUInt16LittleEndian(image.AsSpan(optionalHeader, 2), 0x020b);
        BinaryPrimitives.WriteInt32LittleEndian(image.AsSpan(optionalHeader + 56, 4), image.Length);

        var patterns = new Dictionary<SignatureType, int[]>();
        var targets = new Dictionary<SignatureType, int>();
        var site = 0x400;
        foreach (var type in Enum.GetValues<SignatureType>())
        {
            var tail = type is SignatureType.OodleMalloc or SignatureType.OodleFree
                ? new byte[] { 0xff, 0x15 }
                : new byte[] { 0xe8 };
            var bytes = new byte[] { 0x41, (byte)(site >> 4), 0x42, 0x43, 0x44, 0x45, 0x46, 0x47 }.Concat(tail).ToArray();
            bytes.CopyTo(image, site);
            BinaryPrimitives.WriteInt32LittleEndian(image.AsSpan(site + bytes.Length, 4), 0x10);
            patterns[type] = bytes.Select(value => (int)value).ToArray();
            targets[type] = site + bytes.Length + 4 + 0x10;
            site += 0x40;
        }

        return (image, patterns, targets);
    }

    /// <summary>A framed segment of <paramref name="length"/> bytes and the given type.</summary>
    private static byte[] Segment(ushort segmentType, int length)
    {
        var bytes = new byte[length];
        BinaryPrimitives.WriteUInt32LittleEndian(bytes.AsSpan(0, 4), (uint)length);
        BinaryPrimitives.WriteUInt16LittleEndian(bytes.AsSpan(12, 2), segmentType);
        return bytes;
    }

    /// <summary>A donor profile for another executable whose patterns are runs of <paramref name="image"/>; see <see cref="OodleSignatureTestFiles.WriteDonor"/>.</summary>
    private void WriteDonorProfile(
        byte[] image, string build, string status, bool fit = true,
        IReadOnlyList<(SignatureType Type, string Pattern)>? replace = null) =>
        OodleSignatureTestFiles.WriteDonor(_root.Path, image, build, status, fit, replace);

    public void Dispose()
    {
        ClearMachinaNative();
        _root.Dispose();
    }

    private OodleSignatureProfile LoadProfileForBytes(byte[] executableBytes)
    {
        var executable = _root.Combine(Guid.NewGuid().ToString("N") + ".exe");
        File.WriteAllBytes(executable, executableBytes);
        var path = WriteProfileForExecutable(executable);
        return OodleSignatureProfile.TryLoad(path, out var reason)
               ?? throw new InvalidOperationException(reason);
    }

    private string WriteProfileForExecutable(string executable) => OodleSignatureTestFiles.WriteFor(
        _root.Combine(OodleSignatureProfile.DirectoryName), Guid.NewGuid().ToString("N"), Build, executable);

    private static byte[] BuildMalformedPe(string malformedCase)
    {
        var image = new byte[512];
        if (malformedCase == "missing_dos_header")
        {
            return image;
        }

        BinaryPrimitives.WriteUInt16LittleEndian(image.AsSpan(0, 2), 0x5a4d);
        if (malformedCase == "invalid_pe_offset")
        {
            BinaryPrimitives.WriteInt32LittleEndian(image.AsSpan(0x3c, 4), 0x20);
            return image;
        }

        const int peOffset = 0x80;
        BinaryPrimitives.WriteInt32LittleEndian(image.AsSpan(0x3c, 4), peOffset);
        if (malformedCase == "missing_pe_signature")
        {
            return image;
        }

        BinaryPrimitives.WriteUInt32LittleEndian(image.AsSpan(peOffset, 4), 0x00004550);
        const int optionalHeader = peOffset + 4 + 20;
        if (malformedCase == "pe32_instead_of_pe32_plus")
        {
            BinaryPrimitives.WriteUInt16LittleEndian(image.AsSpan(optionalHeader, 2), 0x010b);
            return image;
        }

        if (malformedCase != "zero_image_size")
        {
            throw new ArgumentOutOfRangeException(nameof(malformedCase), malformedCase, null);
        }

        BinaryPrimitives.WriteUInt16LittleEndian(image.AsSpan(optionalHeader, 2), 0x020b);
        BinaryPrimitives.WriteInt32LittleEndian(image.AsSpan(optionalHeader + 56, 4), 0);
        return image;
    }

    private static IOodleNative? ReadMachinaNative()
    {
        lock (FactoryLock)
        {
            return NativeField.GetValue(null) as IOodleNative;
        }
    }

    private static OodleImplementation ReadImplementation()
    {
        lock (FactoryLock)
        {
            return (OodleImplementation)(ImplementationField.GetValue(null)
                ?? throw new InvalidOperationException("Machina Oodle implementation is unavailable."));
        }
    }

    private static void WriteImplementation(OodleImplementation implementation)
    {
        lock (FactoryLock)
        {
            ImplementationField.SetValue(null, implementation);
        }
    }

    private static void ClearMachinaNative()
    {
        lock (FactoryLock)
        {
            var native = NativeField.GetValue(null) as IOodleNative;
            NativeField.SetValue(null, null);
            try
            {
                native?.UnInitialize();
            }
            catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
            {
                // The static field is already clear. A partially initialized third-party
                // object must not prevent the test fixture from restoring isolation.
            }
        }
    }
}
