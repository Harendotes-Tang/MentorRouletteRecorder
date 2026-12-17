using System.Text.Json;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Profiles;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// A confirmed calibration becomes a VERIFIED profile file the ordinary loader accepts, with
/// evidence for every opcode and none of the template-only sections.
/// </summary>
public sealed class LocalProfileWriterTests : IDisposable
{
    private const string Build = "2026.09.01.0000.0000";
    private static readonly DateTimeOffset Confirmed = new(2026, 9, 9, 12, 30, 0, TimeSpan.Zero);
    private readonly TempDirectory _temp = TempDirectory.Reserve();
    private readonly string _root;

    public LocalProfileWriterTests() => _root = _temp.Combine("protocol-profiles");

    public void Dispose() => _temp.Dispose();

    private static UserText Label(string chinese) => new("test.calibration_label", chinese);

    private static CalibrationDraft ReadyDraft(CalibrationTemplate template)
    {
        var messages = new[]
        {
            template.Pop with { Opcode = 0xC002 },
            template.ZoneInitialization with { Opcode = 0xA107 },
            template.ZoneTerritory! with { Opcode = 0xA108 },
            template.PlayerJob! with { Opcode = 0xA109 },
        };
        var events = new[]
        {
            new CalibrationEvent("finder_request-60000", "finder_request", 60_000, Confirmed.AddMinutes(-30), Label("排本：练级迷宫"), 1, null, null, true),
            new CalibrationEvent("pop-120000", "pop", 120_000, Confirmed.AddMinutes(-29), Label("匹配弹窗：练级迷宫"), 1, null, null, true),
            new CalibrationEvent("duty_enter-125000", "duty_enter", 125_000, Confirmed.AddMinutes(-28), Label("进入副本：沙斯塔夏溶洞"), null, 1039, "沙斯塔夏溶洞", true),
            new CalibrationEvent("duty_exit-215000", "duty_exit", 215_000, Confirmed.AddMinutes(-5), Label("离开副本"), null, null, null, true),
        };
        var samples = new Dictionary<string, int>
        {
            ["messages.CONTENT_FINDER_POP.opcode"] = 3,
            ["messages.ZONE_INITIALIZATION.opcode"] = 3,
            ["messages.ZONE_TERRITORY.opcode"] = 1,
            ["messages.PLAYER_JOB.opcode"] = 3,
            [ProfileLoader.CalibrationEvidenceKey] = 2,
        };
        return new CalibrationDraft(
            CalibrationDraftStatus.Ready, Array.Empty<UserText>(), new CalibrationProgress(true, true, 3, true, true),
            events, messages, 0xC001, samples, new long[] { 1 }, template.Source.ProfileId);
    }

    /// <summary>
    /// A profile whose match is inferred from the queue has to survive the ordinary loader like
    /// any other, carry the request as its CONTENT_FINDER_POP, and open a window long enough for
    /// a real queue: the announcement path measures an accept timer in seconds, this one
    /// measures a mentor roulette queued as a damage dealer.
    /// </summary>
    [Fact]
    public void AQueueInferredProfileIsWrittenAsTheRequestWithAQueueLengthWindow()
    {
        var template = CalibrationObserverTests.Template();
        var request = template.Calibration.FinderRequest;
        var draft = ReadyDraft(template) with
        {
            MatchSource = CalibrationMatchSource.QueueRequest,
            Messages = new[]
            {
                template.Pop with
                {
                    Opcode = 0xC001,
                    Direction = request.Direction,
                    ExpectedLength = request.ExpectedLength,
                    Fields = new[] { request.RouletteField },
                },
                template.ZoneInitialization with { Opcode = 0xA107 },
                template.ZoneTerritory! with { Opcode = 0xA108 },
                template.PlayerJob! with { Opcode = 0xA109 },
            },
        };

        var result = LocalProfileWriter.Write(draft, template, Build, Confirmed, _root);

        var report = ProfileLoader.Validate(result.Path);
        Assert.Empty(report.Errors);
        var profile = Assert.IsType<ProtocolProfile>(report.Profile);
        Assert.Equal(ProfileCompatibilityStatus.Verified, profile.Status);
        Assert.Equal(TimeSpan.FromHours(1), profile.MatchWindow);
        var pop = profile.Message("CONTENT_FINDER_POP")!;
        Assert.Equal(PacketDirection.ClientToServer, pop.Direction);
        Assert.Equal(0xC001, pop.Opcode);
        Assert.Equal(24, pop.ExpectedLength);
        Assert.Equal(0, pop.Field("roulette_id")!.Offset);
        Assert.True(profile.MatchFromQueue);
        Assert.True(profile.ToBinding().MatchFromQueue);
        Assert.Contains("推断", profile.ProvenanceSummary, StringComparison.Ordinal);
        // The hour is the format's ceiling, not the template's window, and the pop is the request's shape, not the
        // template pop's (audit 2026-12-06, Q5-3, C2-2).
        Assert.DoesNotContain("匹配窗口 3600 秒）继承", profile.ProvenanceSummary, StringComparison.Ordinal);
        Assert.Contains("匹配窗口取格式允许的上限 3600 秒", profile.ProvenanceSummary, StringComparison.Ordinal);
        using var document = JsonDocument.Parse(File.ReadAllText(result.Path));
        Assert.Contains(document.RootElement.GetProperty("provenance").GetProperty("evidence").EnumerateArray(),
            item => item.GetProperty("method").GetString() == "OBSERVED_LOCAL_TRAFFIC" &&
                item.GetProperty("note").GetString()!.Contains("排本请求结构 calibration.finder_request", StringComparison.Ordinal));
    }

    [Fact]
    public void WritesAVerifiedProfileTheLoaderAndCatalogAccept()
    {
        var template = CalibrationObserverTests.Template();

        var result = LocalProfileWriter.Write(ReadyDraft(template), template, Build, Confirmed, _root);

        Assert.Equal(Path.Combine(_root, "cn", "cn.2026.09.01.0000.0000.local.json"), result.Path);
        Assert.Equal("cn.2026.09.01.0000.0000.local", result.ProfileId);
        Assert.True(File.Exists(result.Path));

        var report = ProfileLoader.Validate(result.Path);
        Assert.Empty(report.Errors);
        var profile = Assert.IsType<ProtocolProfile>(report.Profile);
        Assert.Equal(ProfileCompatibilityStatus.Verified, profile.Status);
        Assert.Equal(Build, profile.GameBuild);
        Assert.Equal(Region.Cn, profile.Region);
        Assert.Equal(9, profile.MentorRouletteId);
        Assert.Equal(TimeSpan.FromSeconds(120), profile.MatchWindow);
        Assert.Equal(result.Sha256, profile.ProfileSha256);
        Assert.Equal(0xC002, profile.Message("CONTENT_FINDER_POP")!.Opcode);
        Assert.Equal(0xA107, profile.Message("ZONE_INITIALIZATION")!.Opcode);
        Assert.Equal(0xA108, profile.Message("ZONE_TERRITORY")!.Opcode);
        Assert.Equal(0xA109, profile.Message("PLAYER_JOB")!.Opcode);
        Assert.Equal(ProfileFieldRole.Selector, profile.Message("CONTENT_FINDER_POP")!.Field("finder_state")!.Role);
        Assert.Equal(new long[] { 3 }, profile.Message("CONTENT_FINDER_POP")!.Field("finder_state")!.Constraints.In);
        Assert.True(profile.ToBinding().IsUsable);

        // Never a template for the next build, never a candidate, never fixture-bound.
        Assert.Null(profile.Calibration);
        Assert.Empty(profile.Hypotheses);
        Assert.Empty(profile.Fixtures);
        using var document = JsonDocument.Parse(File.ReadAllText(result.Path));
        Assert.False(document.RootElement.TryGetProperty("calibration", out _));
        Assert.False(document.RootElement.TryGetProperty("hypotheses", out _));

        var catalog = ProfileCatalog.Load(_root);
        Assert.Contains(catalog.UsableFor(Region.Cn), entry => entry.ProfileId == result.ProfileId);
        Assert.DoesNotContain(Directory.GetFiles(Path.Combine(_root, "cn")), file => file.Contains(".tmp-", StringComparison.Ordinal));
    }

    [Fact]
    public void EveryMessageCarriesObservedEvidenceAndTheRequiredOnesUserConfirmation()
    {
        var template = CalibrationObserverTests.Template();
        var result = LocalProfileWriter.Write(ReadyDraft(template), template, Build, Confirmed, _root);

        using var document = JsonDocument.Parse(File.ReadAllText(result.Path));
        var evidence = document.RootElement.GetProperty("provenance").GetProperty("evidence").EnumerateArray()
            .Select(item => (Field: item.GetProperty("field").GetString(), Method: item.GetProperty("method").GetString()))
            .ToArray();
        foreach (var name in new[] { "CONTENT_FINDER_POP", "ZONE_INITIALIZATION", "ZONE_TERRITORY", "PLAYER_JOB" })
        {
            Assert.Contains(evidence, item => item.Field == "messages." + name + ".opcode" && item.Method == "OBSERVED_LOCAL_TRAFFIC");
        }

        Assert.Contains(evidence, item => item.Field == "messages.CONTENT_FINDER_POP.opcode" && item.Method == "USER_CONFIRMED");
        Assert.Contains(evidence, item => item.Field == "messages.ZONE_INITIALIZATION.opcode" && item.Method == "USER_CONFIRMED");
        Assert.DoesNotContain(evidence, item => item.Method == "SYNTHETIC");
        Assert.Equal("2026-09-09T12:30:00.000Z", document.RootElement.GetProperty("generated_at").GetString());
        var observed = document.RootElement.GetProperty("provenance").GetProperty("evidence").EnumerateArray()
            .Where(item => item.GetProperty("method").GetString() == "OBSERVED_LOCAL_TRAFFIC")
            .ToDictionary(item => item.GetProperty("field").GetString()!, item => item.GetProperty("note").GetString()!);
        Assert.Contains("唯一已知副本进本佐证", observed["messages.CONTENT_FINDER_POP.opcode"], StringComparison.Ordinal);
        Assert.Contains("进本、出本簇各恰好一次", observed["messages.ZONE_INITIALIZATION.opcode"], StringComparison.Ordinal);
    }

    [Fact]
    public void ADraftThatIsNotReadyIsRefusedAndNothingIsWritten()
    {
        var template = CalibrationObserverTests.Template();
        var draft = ReadyDraft(template) with { Status = CalibrationDraftStatus.Observing };

        Assert.Throws<InvalidOperationException>(() => LocalProfileWriter.Write(draft, template, Build, Confirmed, _root));
        Assert.False(Directory.Exists(_root));
    }

    [Fact]
    public void ADraftMissingARequiredMessageIsRefusedByTheLoaderBeforeWriting()
    {
        var template = CalibrationObserverTests.Template();
        var ready = ReadyDraft(template);
        var draft = ready with { Messages = ready.Messages.Where(message => message.Name != "ZONE_INITIALIZATION").ToArray() };

        var error = Assert.Throws<InvalidOperationException>(() => LocalProfileWriter.Write(draft, template, Build, Confirmed, _root));
        Assert.Contains("E_PROFILE_MISSING_MESSAGE", error.Message, StringComparison.Ordinal);
        Assert.False(Directory.Exists(_root));
    }

    [Fact]
    public void WritingTheSameBuildAgainReplacesTheFile()
    {
        var template = CalibrationObserverTests.Template();
        var first = LocalProfileWriter.Write(ReadyDraft(template), template, Build, Confirmed, _root);
        var later = ReadyDraft(template) with { Messages = ReadyDraft(template).Messages.Select(m => m.Name == "PLAYER_JOB" ? m with { Opcode = 0xA110 } : m).ToArray() };

        var second = LocalProfileWriter.Write(later, template, Build, Confirmed.AddHours(1), _root);

        Assert.Equal(first.Path, second.Path);
        Assert.NotEqual(first.Sha256, second.Sha256);
        Assert.Single(Directory.GetFiles(Path.Combine(_root, "cn")));
        Assert.Equal(0xA110, ProfileLoader.Load(second.Path).Message("PLAYER_JOB")!.Opcode);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void DisposingAnUnpublishedProfilePreservesThePreviousCatalogue(bool hasExistingProfile)
    {
        var template = CalibrationObserverTests.Template();
        var existing = hasExistingProfile
            ? LocalProfileWriter.Write(ReadyDraft(template), template, Build, Confirmed, _root)
            : null;
        var original = existing is null ? null : File.ReadAllBytes(existing.Path);
        using (var pending = LocalProfileWriter.Prepare(ReadyDraft(template), template, Build, Confirmed.AddHours(1), _root))
        {
            var selected = new ProfileSelector(ProfileCatalog.LoadMerged(null, _root)).Select(Region.Cn, Build);
            Assert.Equal(hasExistingProfile, selected.IsUsable);
            if (existing is not null)
            {
                Assert.Equal(original, File.ReadAllBytes(existing.Path));
                Assert.Equal(existing.Sha256, selected.Profile!.ProfileSha256);
            }
        }

        Assert.Equal(hasExistingProfile ? 1 : 0,
            Directory.EnumerateFiles(_root, "*", SearchOption.AllDirectories).Count());
        if (existing is not null)
        {
            Assert.Equal(original, File.ReadAllBytes(existing.Path));
        }
    }

    [Fact]
    public void CommittingAPreparedProfilePublishesOnceAndDisposalKeepsIt()
    {
        var template = CalibrationObserverTests.Template();
        LocalProfileWriteResult written;
        using (var pending = LocalProfileWriter.Prepare(ReadyDraft(template), template, Build, Confirmed, _root))
        {
            Assert.False(File.Exists(pending.Result.Path));
            written = pending.Commit();
            Assert.Throws<InvalidOperationException>(() => pending.Commit());
        }

        var selected = new ProfileSelector(ProfileCatalog.LoadMerged(null, _root)).Select(Region.Cn, Build);
        Assert.True(selected.IsUsable);
        Assert.Equal(written.Sha256, selected.Profile!.ProfileSha256);
        Assert.Single(Directory.EnumerateFiles(_root, "*", SearchOption.AllDirectories));
    }

    [Fact]
    public void AFailedCommitPreservesTheExistingProfileAndCleansOnlyItsTemporaryFile()
    {
        var template = CalibrationObserverTests.Template();
        var existing = LocalProfileWriter.Write(ReadyDraft(template), template, Build, Confirmed, _root);
        var original = File.ReadAllBytes(existing.Path);
        using (var destination = new FileStream(existing.Path, FileMode.Open, FileAccess.Read, FileShare.Read))
        using (var pending = LocalProfileWriter.Prepare(ReadyDraft(template), template, Build, Confirmed.AddHours(1), _root))
        {
            var error = Record.Exception(() => pending.Commit());
            Assert.True(error is IOException or UnauthorizedAccessException);
        }

        Assert.Equal(original, File.ReadAllBytes(existing.Path));
        Assert.Single(Directory.EnumerateFiles(_root, "*", SearchOption.AllDirectories));
    }

    [Fact]
    public void APreparationIoFailureDoesNotReplaceItsBlockingFile()
    {
        Directory.CreateDirectory(Path.GetDirectoryName(_root)!);
        File.WriteAllText(_root, "a file occupies the requested profile root");
        var template = CalibrationObserverTests.Template();

        Assert.Throws<IOException>(() =>
            LocalProfileWriter.Prepare(ReadyDraft(template), template, Build, Confirmed, _root));

        Assert.Equal("a file occupies the requested profile root", File.ReadAllText(_root));
        Assert.Single(Directory.EnumerateFiles(Path.GetDirectoryName(_root)!, "*", SearchOption.AllDirectories));
    }

    /// <summary>
    /// docs/privacy-boundary.md section 4.4. Elevated, a confirmed profile is written into the data directory as before,
    /// but never through a junction an ordinary program put where its region folder is: neither the temporary file nor
    /// the published profile lands where the junction points, and what is there stays as it was.
    /// </summary>
    [Fact]
    public void ElevatedAProfileIsWrittenInPlaceButNeverThroughAJunctionedRegionFolder()
    {
        using var root = new PinnedDataRoot("LocalProfileWriter");
        var template = CalibrationObserverTests.Template();
        var plain = LocalProfileWriter.Write(ReadyDraft(template), template, Build, Confirmed, root.Combine("plain"));
        Assert.True(ProfileLoader.Validate(plain.Path).Profile is not null);

        var kept = LocalProfileWriter.Write(ReadyDraft(template), template, Build, Confirmed, root.Protected);
        var before = root.ProtectedContents();
        var local = root.Combine("protocol-profiles");
        Directory.CreateDirectory(local);
        Junction.Create(Path.Combine(local, LocalProfileWriter.RegionDirectory(Region.Cn)), Path.GetDirectoryName(kept.Path)!);

        Assert.Throws<Storage.UnsafeDataPathException>(() =>
            LocalProfileWriter.Prepare(ReadyDraft(template), template, Build, Confirmed.AddHours(1), local));

        Assert.Equal(before, root.ProtectedContents());
    }

    [Theory]
    [InlineData(Region.Cn, "2026.09.01.0000.0000", "cn.2026.09.01.0000.0000.local")]
    [InlineData(Region.Global, "2026.09.01.0000.0000", "global.2026.09.01.0000.0000.local")]
    [InlineData(Region.Tc, "2026.09.01.0000.0000", "tc.2026.09.01.0000.0000.local")]
    [InlineData(Region.Cn, "Weird Build_1", "cn.weird-build-1.local")]
    public void ProfileIdsAreLowercaseFileSafeAndSchemaValid(Region region, string build, string expected)
    {
        var id = LocalProfileWriter.ProfileIdFor(region, build);

        Assert.Equal(expected, id);
        Assert.Matches("^[a-z0-9][a-z0-9.-]{0,63}$", id);
    }

    [Fact]
    public void AnUnknownRegionHasNoDirectory()
    {
        Assert.Throws<ArgumentException>(() => LocalProfileWriter.RegionDirectory(Region.Unknown));
    }

    // -------------------------------------------------------------------- goldens ----
    // Pins what LocalProfileWriter writes, byte for byte, for every way a draft can
    // name the match and for the drafts that leave the optional messages out.
    //
    // Shared calibration rebuilds a profile from a handful of learned values by running the same
    // "template + learned values -> messages" transform the draft uses. That transform lives
    // outside CalibrationDraft, and moving it must not change a single byte of a
    // profile a player already has on disk; these goldens are what holds that.

    public static TheoryData<string> Cases() => new(CalibrationTrafficCases.All);

    [Theory]
    [MemberData(nameof(Cases))]
    public void TheWrittenProfileIsByteForByteTheGolden(string name)
    {
        var template = CalibrationObserverTests.Template();
        var draft = CalibrationTrafficCases.Derive(name);
        Assert.Equal(CalibrationDraftStatus.Ready, draft.Status);
        Assert.Equal(CalibrationTrafficCases.Source(name), draft.MatchSource);
        Assert.Equal(CalibrationTrafficCases.ExpectedMessages(name), draft.Messages.Select(message => message.Name));

        var result = LocalProfileWriter.Write(draft, template, CalibrationTrafficCases.Build, Confirmed, _root);
        var actual = File.ReadAllBytes(result.Path);

        var golden = Path.Combine(AppContext.BaseDirectory, "Fixtures", "calibration-golden", name + ".json");
        if (File.Exists(golden) && File.ReadAllBytes(golden).AsSpan().SequenceEqual(actual))
        {
            return;
        }

        // Leave the actual bytes where a diff tool can reach them; the assertion stays strict.
        var dump = Path.Combine(Path.GetTempPath(), "MentorRecorder.Tests", "golden-actual");
        Directory.CreateDirectory(dump);
        File.WriteAllBytes(Path.Combine(dump, name + ".json"), actual);
        Assert.Fail($"profile for '{name}' differs from {golden}; actual output written to {dump}");
    }

    /// <summary>
    /// A profile the marker scan found shares the announcement's wire shape but none of its search rules. Its
    /// evidence describes the scan, not the announcement criteria it never had to meet.
    /// </summary>
    [Fact]
    public void AMarkerScanProfileStatesTheMarkerScanRule()
    {
        var template = CalibrationObserverTests.Template();
        var draft = CalibrationTrafficCases.Derive(CalibrationTrafficCases.MarkerOffset);
        Assert.Equal(CalibrationMatchSource.MarkerOffset, draft.MatchSource);

        var result = LocalProfileWriter.Write(draft, template, Build, Confirmed, _root);
        using var document = JsonDocument.Parse(File.ReadAllText(result.Path));
        var notes = document.RootElement.GetProperty("provenance").GetProperty("evidence").EnumerateArray()
            .Where(item => item.GetProperty("field").GetString() == "messages.CONTENT_FINDER_POP.opcode")
            .Select(item => item.GetProperty("note").GetString()!)
            .ToArray();

        Assert.Contains(notes, note => note.Contains("字节位置", StringComparison.Ordinal) &&
            note.Contains("不要求它先于每一次已知副本进本", StringComparison.Ordinal));
        Assert.DoesNotContain(notes, note => note.Contains("从不出现在任何换区簇内部", StringComparison.Ordinal));
        // Neither the length nor the offset is the template's, and the scan may have found the template's own
        // offset after all (audit 2026-12-06, C2-2).
        Assert.DoesNotContain(notes, note => note.Contains("字段偏移继承自模板", StringComparison.Ordinal));
        Assert.DoesNotContain(notes, note => note.Contains("不在模板声明的位置", StringComparison.Ordinal));
    }

    /// <summary>
    /// Audit 2026-11-03, C-7. A confirmation that could not be written put the system's English
    /// explanation on the calibration card - for a file another program held open, the whole path
    /// under the player's Windows user name. Each kind of failure is a catalogue sentence of its own,
    /// and the draft stays ready to confirm again.
    /// </summary>
    [Theory]
    [InlineData("busy", "calibration.write_failed.busy")]
    [InlineData("denied", "calibration.write_failed.busy")]
    [InlineData("disk", "calibration.write_failed.disk")]
    [InlineData("refused", "calibration.write_failed.refused")]
    [InlineData("not_selected", "calibration.written_not_selected")]
    public void AConfirmationThatCannotBeWrittenIsExplainedInPlainWords(string failure, string key)
    {
        using var bed = new SharedCalibrationTestBed();
        const string path = "C:\\Users\\someone\\AppData\\Local\\MentorRecorder\\protocol-profiles\\cn\\cn.local.json";
        Exception? thrown = failure switch
        {
            "busy" => new IOException(
                $"The process cannot access the file '{path}' because it is being used by another process.",
                unchecked((int)0x80070020)),
            "denied" => new UnauthorizedAccessException($"Access to the path '{path}' is denied."),
            "disk" => new IOException("There is not enough space on the disk.", unchecked((int)0x80070070)),
            "refused" => new InvalidOperationException("the calibrated profile was refused before writing: E_PROFILE_SCHEMA x"),
            _ => null,
        };
        var services = bed.Services(fetch: false);
        services = thrown is null
            ? services with
            {
                ReloadSelect = () => game => new ProfileSelection(
                    ProfileCompatibilityStatus.Unsupported, Domain.StateMachine.ProfileBinding.FailClosed, null,
                    game.Region, game.GameBuild, ProfileSelector.NoProfileMatchesReason),
            }
            : services with { PrepareWrite = (_, _, _, _) => throw thrown };
        var pipeline = bed.Pipeline(services);
        pipeline.Refresh(SharedCalibrationTestBed.Game());
        var session = bed.Start(pipeline);
        SharedCalibrationTestBed.Feed(pipeline, session, CalibrationObserverTests.Session1());
        var ready = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, ready.State);

        var refusal = Assert.Throws<CollectorException>(() => pipeline.ConfirmCalibration(
            SharedCalibrationTestBed.AllCorrect(ready)));

        Assert.Equal(key, refusal.Text!.Key);
        Assert.Empty(refusal.Text.Args);
        Assert.DoesNotMatch("[A-Za-z]", refusal.Message);
        if (thrown is not null)
        {
            Assert.Equal(CalibrationState.Ready, pipeline.CalibrationStatus().State);
        }

        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
    }
}
