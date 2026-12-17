using System.Buffers.Binary;
using System.Security.Cryptography;
using System.Text.Json;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Parsing;
using MentorRecorder.Collector.Protocol.Pipeline;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.UnitTests;

public sealed class HolminsterDutyStageTests
{
    private const uint FinishObjective = 0x80000016;
    private const uint NextObjective = 0x80000015;
    private const string Session = "5e3c568b-3816-437b-a31f-fd7374be70a6";

    private static readonly (uint Command, uint First, uint Second, long Epoch, string Digest, string? Phase)[] Rows =
    [
            (DutyStartSignal.CommencedCommand, 5400, 0, 1_795_834_660_209, "e5b81ebb2d17", "trash1"),
            (FinishObjective, 0, 1, 1_795_834_747_146, "8e6c1dce1d6b", null),
            (NextObjective, 1, 0, 1_795_834_747_146, "bfff704e570d", "boss1"),
            (FinishObjective, 1, 1, 1_795_834_777_321, "cfae1eac98dc", null),
            (NextObjective, 2, 0, 1_795_834_777_321, "b8c7990f244e", "trash2"),
            (FinishObjective, 2, 1, 1_795_834_857_240, "eb964ac9c4e0", null),
            (NextObjective, 3, 0, 1_795_834_857_240, "6862cf2c59b6", "boss2"),
            (FinishObjective, 3, 1, 1_795_834_888_606, "fca97be0ee72", null),
            (NextObjective, 4, 0, 1_795_834_888_606, "04e39e88cc87", "trash3"),
            (FinishObjective, 4, 1, 1_795_835_006_285, "b1718740268b", null),
            (NextObjective, 5, 0, 1_795_835_006_285, "16fcb5e5d8f5", "boss3"),
            (DutyClearSignal.Command, 0, 0, 1_795_835_042_476, "92b0317b74cd", null),
    ];

    [Fact]
    public void TheBlindTraceDirectorSequenceProjectsEveryStage()
    {
        var stage = new HolminsterDutyStage();
        stage.Reset("zone");
        foreach (var row in Rows)
        {
            var message = Director(row.Command, row.First, row.Second, row.Epoch);
            Assert.Equal(row.Digest, CaptureTraceSink.HashPrefix(message.Payload.Span));
            Assert.True(HolminsterDutyStage.IsCarrier(message));
            Assert.Equal(row.Phase is not null, stage.Observe(message));
            if (row.Phase is not null)
                Assert.Equal(row.Phase, stage.Phase);
        }
    }

    [Fact]
    public void APartialObjectiveOrForeignConnectionCannotAdvanceAndADuplicateDoesNotRewind()
    {
        var stage = new HolminsterDutyStage();
        stage.Reset("zone");
        var start = Director(DutyStartSignal.CommencedCommand, 5400, 0, 100);
        Assert.True(stage.Observe(start));
        Assert.False(HolminsterDutyStage.IsCarrier(start with { Opcode = 0x1234 }));
        Assert.False(HolminsterDutyStage.IsCarrier(start with { Direction = MessageDirection.Outbound }));
        var wrongDirector = start.Payload.ToArray();
        BinaryPrimitives.WriteUInt16LittleEndian(wrongDirector.AsSpan(4), 7);
        Assert.False(HolminsterDutyStage.IsCarrier(start with { Payload = wrongDirector }));
        Assert.False(stage.Observe(Director(NextObjective, 1, 0, 200)));
        Assert.False(stage.Observe(Director(FinishObjective, 0, 1, 200)));
        Assert.False(stage.Observe(Director(NextObjective, 1, 0, 200) with { ConnectionKey = "other" }));
        Assert.False(stage.Observe(Director(NextObjective, 1, 0, 201)));
        Assert.Equal("trash1", stage.Phase);

        Assert.False(stage.Observe(Director(FinishObjective, 0, 1, 202)));
        Assert.True(stage.Observe(Director(NextObjective, 1, 0, 202)));
        Assert.False(stage.Observe(start));
        Assert.False(stage.Observe(Director(FinishObjective, 0, 1, 203)));
        Assert.False(stage.Observe(Director(NextObjective, 1, 0, 203)));
        Assert.Equal("boss1", stage.Phase);
    }

    [Fact]
    public void ANewOrPartiallyObservedRunWaitsForAnAnchoredFullUpdate()
    {
        var stage = new HolminsterDutyStage();
        stage.Reset("zone");
        Assert.True(stage.Observe(Director(DutyStartSignal.CommencedCommand, 5400, 0, 100)));
        stage.Reset();
        Assert.Equal("unknown", stage.Phase);
        Assert.False(stage.Observe(Director(FinishObjective, 2, 1, 200)));
        Assert.False(stage.Observe(Director(NextObjective, 3, 0, 200)));
        stage.Reset("zone");
        Assert.False(stage.Observe(Director(DutyStartSignal.TimeRemainingCommand, 5300, 0, 201)));
        Assert.False(stage.Observe(Director(DutyStartSignal.CommencedCommand, 5400, 0, 202)));
        Assert.False(stage.Observe(Director(FinishObjective, 4, 1, 198)));
        Assert.False(stage.Observe(Director(NextObjective, 5, 0, 198)));
        Assert.Equal("unknown", stage.Phase);
        Assert.False(stage.Observe(Director(FinishObjective, 2, 1, 300)));
        Assert.True(stage.Observe(Director(NextObjective, 3, 0, 300)));
        Assert.Equal("boss2", stage.Phase);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void ARecoveredStartWaitsForTheNextVerifiedObjective(bool shared)
    {
        var stage = new HolminsterDutyStage();
        stage.Reset("zone");
        var start = Director(DutyStartSignal.CommencedCommand, 5400, 0, 100);
        if (shared)
            stage.RestoreStartAnchor(DutyStartSignal.ReadAnchor(start)!.Value);
        else
            Assert.False(stage.ObserveReplayed(start));
        Assert.Equal("unknown", stage.Phase);
        Assert.False(stage.Observe(Director(FinishObjective, 2, 1, 200)));
        Assert.True(stage.Observe(Director(NextObjective, 3, 0, 200)));
        Assert.Equal("boss2", stage.Phase);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task LivePipelinePublishesPhaseAndClearsItWhenTheRunEnds(bool cleared)
    {
        using var fixture = new TestDatabase();
        var source = SyntheticProfile.Select().Profile!;
        var profile = source with
        {
            Region = Region.Cn,
            GameBuild = HolminsterDutyStage.ClientBuild,
            Status = ProfileCompatibilityStatus.Verified,
            Messages = source.Messages.Where(message => message.Name != "DUTY_RESULT").ToArray(),
        };
        var pipeline = OpenPipeline(fixture, profile, out var bus);
        using var events = bus.Subscribe(Guid.NewGuid().ToString("D"));
        Assert.Null(pipeline.GetCurrentRun().DutyPhase);
        EnterHolminster(pipeline, profile, 10_000);
        Assert.Equal("unknown", pipeline.GetCurrentRun().DutyPhase);

        pipeline.Accept(Director(DutyStartSignal.TimeRemainingCommand, 5000, 0, 24_000) with { ConnectionKey = "foreign" });
        pipeline.Accept(Director(DutyStartSignal.CommencedCommand, 5400, 0, 25_000));
        pipeline.Accept(Director(FinishObjective, 0, 1, 26_000));
        pipeline.Accept(Director(NextObjective, 1, 0, 26_000));
        Assert.Equal("boss1", pipeline.GetCurrentRun().DutyPhase);

        var eventsBeforeLoss = await events.DrainAsync();
        Assert.Equal(2, eventsBeforeLoss.Count(e => e["kind"]!.GetValue<string>() == "run_phase_changed"));
        // A failed decode may have hidden a later objective on the original, verified build.
        pipeline.Accept(Director(FinishObjective, 1, 1, 27_000) with { PreviousDecodeErrors = 1 });
        pipeline.Accept(Director(NextObjective, 2, 0, 27_000) with { PreviousDecodeErrors = 1 });
        Assert.Equal("unknown", pipeline.GetCurrentRun().DutyPhase);
        Assert.Equal(RunState.EnteredDuty, pipeline.GetCurrentRun().State);
        Assert.Single(await events.DrainAsync(), e => e["kind"]!.GetValue<string>() == "run_phase_changed");
        Assert.True(profile.ObservesDutyClear);
        if (cleared)
            pipeline.Accept(Director(DutyClearSignal.Command, 0, 0, 29_000));
        else
            pipeline.OnConnectionLost(Session);
        Assert.Null(pipeline.GetCurrentRun().DutyPhase);
    }

    private static LiveProtocolPipeline OpenPipeline(TestDatabase fixture, ProtocolProfile profile, out LiveEventBus bus)
    {
        var selection = new ProfileSelection(profile.Status, profile.ToBinding(), profile, profile.Region,
            profile.GameBuild, "in-memory stage test profile");
        bus = new LiveEventBus(fixture.Clock);
        var pipeline = new LiveProtocolPipeline(fixture.Database, fixture.Clock, bus, _ => selection);
        var sessions = new CaptureSessionRepository(fixture.Database);
        fixture.Database.RunInTransaction(transaction => sessions.Insert(new CaptureSession
        {
            CaptureSessionId = Session,
            StartedAtUtc = fixture.Clock.UtcNow,
            CollectorVersion = Program.Version,
            Region = profile.Region,
            ProtocolProfileId = profile.ProfileId,
            ProfileStatus = ProfileStatus.Verified,
        }, transaction));
        pipeline.OnCaptureStarted(Session);
        return pipeline;
    }

    private static void EnterHolminster(LiveProtocolPipeline pipeline, ProtocolProfile profile, long popEpoch)
    {
        var pop = new byte[8];
        BinaryPrimitives.WriteUInt16LittleEndian(pop, (ushort)profile.MentorRouletteId!.Value);
        BinaryPrimitives.WriteUInt32LittleEndian(pop.AsSpan(4), 676);
        pipeline.Accept(Message(61441, pop, popEpoch) with { SegmentType = 61440 });
        Assert.Null(pipeline.GetCurrentRun().DutyPhase);
        var zone = new byte[16];
        BinaryPrimitives.WriteUInt32LittleEndian(zone, HolminsterDutyStage.Territory);
        BinaryPrimitives.WriteUInt32LittleEndian(zone.AsSpan(4), 676);
        BinaryPrimitives.WriteUInt32LittleEndian(zone.AsSpan(8), 1);
        zone[12] = 1;
        pipeline.Accept(Message(61442, zone, popEpoch + 10_000) with { SegmentType = 61440 });
        Assert.Equal(RunState.EnteredDuty, pipeline.GetCurrentRun().State);
    }

    [Theory]
    [InlineData(Region.Cn, "complete", true)]
    [InlineData(Region.Cn, "conflicting-carrier", false)]
    [InlineData(Region.Cn, "missing-objective", false)]
    [InlineData(Region.Cn, "foreign-objective", false)]
    [InlineData(Region.Cn, "obfuscated-start", false)]
    [InlineData(Region.Cn, "missing-commence", false)]
    [InlineData(Region.Cn, "interrupted", false)]
    [InlineData(Region.Cn, "decode-gap", false)]
    [InlineData(Region.Cn, "decode-gap-on-clear", false)]
    [InlineData(Region.Global, "complete", false)]
    [InlineData(Region.Tc, "complete", false)]
    public void ANewBuildRequiresACompleteScopedProofBeforeEnabling(Region region, string scenario, bool learns)
    {
        const string nextBuild = "2026.12.01.0000.0000";
        const ushort wire = 0x10a9;
        using var fixture = new TestDatabase();
        var source = SyntheticProfile.Select().Profile!;
        var profile = new ProtocolProfile(source.ProfileId, region, nextBuild, source.GeneratedAtUtc,
            source.MentorRouletteId, ProfileCompatibilityStatus.Verified, source.MatchWindow,
            source.Messages.Where(message => message.Name != "DUTY_RESULT").ToArray(),
            source.Fixtures, source.ProvenanceSummary, source.ProfileSha256, source.SourcePath,
            source.FixturesVerified, ObfuscatedOpcodes: scenario == "obfuscated-start" ? [0x10aa] : []);
        var pipeline = OpenPipeline(fixture, profile, out _);
        EnterHolminster(pipeline, profile, 10_000);
        var messages = RecordedDirectorMessages();
        foreach (var (message, index) in messages.Select((message, index) => (message, index)))
        {
            if ((index == 4 && scenario == "missing-objective") || (index == 0 && scenario == "missing-commence"))
                continue;
            if (index == 4 && scenario == "interrupted")
            {
                pipeline.OnConnectionLost(Session);
                break;
            }

            var alternateCarrier = (index == 4 && scenario == "conflicting-carrier") ||
                (index == 0 && scenario == "obfuscated-start");
            pipeline.Accept(message with
            {
                Opcode = alternateCarrier ? (ushort)0x10aa : wire,
                ConnectionKey = index == 4 && scenario == "foreign-objective" ? "other" : "zone",
                PreviousDecodeErrors = ((scenario == "decode-gap" && index >= 4) ||
                    (scenario == "decode-gap-on-clear" && index == messages.Length - 1)) ? 1 : 0,
            });
            // While the new build learns, a supported duty reports its stage as unknown; no tracker runs outside CN.
            Assert.Equal(region == Region.Cn && pipeline.GetCurrentRun().State == RunState.EnteredDuty ? "unknown" : null,
                pipeline.GetCurrentRun().DutyPhase);
        }

        var recorded = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        var expectedResult = scenario == "interrupted" ? RunResult.Disconnected :
            region == Region.Tc ? RunResult.Unknown : RunResult.Completed;
        Assert.Equal(expectedResult, recorded.Result);
        var store = new DutyStageCalibrationStore(fixture.Database.Path);
        var confirmed = store.Load(nextBuild, DutyStageRecipe.Holminster);
        if (!learns)
        {
            Assert.Null(confirmed);
            return;
        }

        Assert.Equal(wire, Assert.Single(Assert.IsType<Dictionary<ushort, ushort>>(confirmed)).Value);
        EnterHolminster(pipeline, profile, 1_795_835_050_000);
        Assert.Equal("unknown", pipeline.GetCurrentRun().DutyPhase);
        pipeline.Accept(Director(DutyStartSignal.CommencedCommand, 5400, 0, 1_795_835_065_000) with { Opcode = wire });
        Assert.Equal("trash1", pipeline.GetCurrentRun().DutyPhase);
        pipeline.Accept(Director(FinishObjective, 0, 1, 1_795_835_066_000) with { Opcode = 0x10aa });
        Assert.Equal("unknown", pipeline.GetCurrentRun().DutyPhase);
        Assert.Equal(RunState.EnteredDuty, pipeline.GetCurrentRun().State);

        // Clearing the calibration progress forgets the learned carriers too, on disk and in memory.
        pipeline.DiscardCalibration();
        Assert.Null(new DutyStageCalibrationStore(fixture.Database.Path).Load(nextBuild, DutyStageRecipe.Holminster));
    }

    [Fact]
    public void ClearingStageBindingsRemovesUnlockedFilesAndCanBeRetried()
    {
        using var fixture = new TestDatabase();
        var folder = Path.Combine(Path.GetDirectoryName(fixture.Database.Path)!, "duty-stage-calibration");
        Directory.CreateDirectory(folder);
        foreach (var name in new[] { "one.json", "two.json", "three.json" })
            File.WriteAllText(Path.Combine(folder, name), "{}");

        var locked = Directory.GetFiles(folder)[0];
        var store = new DutyStageCalibrationStore(fixture.Database.Path);
        using (File.Open(locked, FileMode.Open, FileAccess.Read, FileShare.None))
        {
            Assert.IsAssignableFrom<IOException>(store.Forget());
            Assert.Equal(locked, Assert.Single(Directory.GetFiles(folder)));
        }

        Assert.Null(store.Forget());
        Assert.Empty(Directory.GetFiles(folder));
    }

    /// <summary>
    /// docs/privacy-boundary.md section 4.4. Elevated, stage bindings are saved, read and forgotten in the data
    /// directory as before; through a junction an ordinary program put where their folder is, nothing is read, written
    /// or deleted, each refusal is reported, and what the junction points to stays as it was.
    /// </summary>
    [Fact]
    public void ElevatedStageBindingsAreKeptInPlaceButNeverThroughAJunctionedFolder()
    {
        const string build = "2026.12.01.0000.0000";
        var carriers = new Dictionary<ushort, ushort> { [HolminsterDutyStage.Opcode] = 0x1234 };
        using var root = new PinnedDataRoot("DutyStageCalibration");
        new DutyStageCalibrationStore(root.Combine("mentor_recorder.db")).Save(build, DutyStageRecipe.Holminster, carriers);
        var plain = new DutyStageCalibrationStore(root.Combine("mentor_recorder.db"));
        Assert.Equal(carriers, plain.Load(build, DutyStageRecipe.Holminster));
        Assert.Null(plain.Forget());
        Assert.Empty(Directory.GetFiles(root.Combine("duty-stage-calibration")));

        new DutyStageCalibrationStore(Path.Combine(root.Protected, "mentor_recorder.db")).Save(build, DutyStageRecipe.Holminster, carriers);
        var before = root.ProtectedContents();
        var linked = Directory.CreateDirectory(root.Combine("linked")).FullName;
        Junction.Create(Path.Combine(linked, "duty-stage-calibration"), Path.Combine(root.Protected, "duty-stage-calibration"));
        var faults = new List<string>();
        var store = new DutyStageCalibrationStore(Path.Combine(linked, "mentor_recorder.db"), (name, _) => faults.Add(name));

        Assert.Null(store.Load(build, DutyStageRecipe.Holminster));
        store.Save("2026.12.02.0000.0000", DutyStageRecipe.Holminster, carriers);
        Assert.IsAssignableFrom<IOException>(store.Forget());

        Assert.Equal(new[] { "duty_stage_calibration_load_failed", "duty_stage_calibration_save_failed",
            "duty_stage_calibration_forget_failed" }, faults);
        Assert.Equal(before, root.ProtectedContents());
    }

    [Fact]
    public void AnUnreadableStageBindingIsReportedButAMissingOneIsNot()
    {
        const string build = "2026.12.01.0000.0000";
        using var fixture = new TestDatabase();
        var faults = new List<string>();
        Assert.Null(new DutyStageCalibrationStore(fixture.Database.Path, (name, _) => faults.Add(name))
            .Load(build, DutyStageRecipe.Holminster));
        Assert.Empty(faults);

        var folder = Path.Combine(Path.GetDirectoryName(fixture.Database.Path)!, "duty-stage-calibration");
        Directory.CreateDirectory(folder);
        var digest = Convert.ToHexString(SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(build)));
        var file = Path.Combine(folder, $"{DutyStageRecipe.Holminster.Territory}-{digest}.json");
        File.WriteAllText(file, "{ not json");

        Assert.Null(new DutyStageCalibrationStore(fixture.Database.Path, (name, _) => faults.Add(name))
            .Load(build, DutyStageRecipe.Holminster));
        Assert.Equal("duty_stage_calibration_load_failed", Assert.Single(faults));

        // A file larger than any binding the store writes is not read either, and that is said too, not passed over
        // as if nothing had been learned (audit 2026-12-06, D1b-2).
        faults.Clear();
        File.WriteAllText(file, "{" + new string(' ', 5000) + "}");
        Assert.Null(new DutyStageCalibrationStore(fixture.Database.Path, (name, _) => faults.Add(name))
            .Load(build, DutyStageRecipe.Holminster));
        Assert.Equal("duty_stage_calibration_load_failed", Assert.Single(faults));
    }

    private static DecodedMessage[] RecordedDirectorMessages()
    {
        var messages = Rows.Select(row => Director(row.Command, row.First, row.Second, row.Epoch)).ToArray();
        var path = Environment.GetEnvironmentVariable("MR_HOLMINSTER_PHASE_TRACE");
        if (string.IsNullOrEmpty(path))
            return messages;

        using (var file = File.OpenRead(path))
            Assert.Equal("763e44d1d587af8590347099bc898947af40917ec6d307754f4108b1fff8c92e",
                Convert.ToHexString(SHA256.HashData(file)).ToLowerInvariant());
        var wanted = Rows.Select((row, index) => (row.Digest, index)).ToDictionary(pair => pair.Digest, pair => pair.index);
        var indexInRun = 0;
        foreach (var line in File.ReadLines(path))
        {
            using var doc = JsonDocument.Parse(line);
            var row = doc.RootElement;
            if (!row.TryGetProperty("h12", out var digest) || !wanted.TryGetValue(digest.GetString()!, out var index))
                continue;

            Assert.Equal(indexInRun++, index);
            Assert.Equal("0x00a9", row.GetProperty("op").GetString());
            Assert.Equal("S2C", row.GetProperty("dir").GetString());
            Assert.Equal("d97fd326", row.GetProperty("conn").GetString());
            Assert.Equal(messages[index].Epoch, row.GetProperty("epoch").GetInt64());
            Assert.Equal(messages[index].Payload.Length, row.GetProperty("len").GetInt32());
            Assert.Equal(Rows[index].Digest, CaptureTraceSink.HashPrefix(messages[index].Payload.Span));
        }
        Assert.Equal(Rows.Length, indexInRun);
        return messages;
    }

    private static DecodedMessage Director(uint command, uint first, uint second, long epoch)
    {
        var payload = new byte[40];
        BinaryPrimitives.WriteUInt16LittleEndian(payload, DutyClearSignal.Category);
        BinaryPrimitives.WriteUInt16LittleEndian(payload.AsSpan(4), 72);
        BinaryPrimitives.WriteUInt16LittleEndian(payload.AsSpan(6), DutyClearSignal.DirectorType);
        BinaryPrimitives.WriteUInt32LittleEndian(payload.AsSpan(8), command);
        BinaryPrimitives.WriteUInt32LittleEndian(payload.AsSpan(12), first);
        BinaryPrimitives.WriteUInt32LittleEndian(payload.AsSpan(16), second);
        return Message(0x00a9, payload, epoch);
    }

    private static DecodedMessage Message(ushort opcode, byte[] payload, long epoch) =>
        new(Session, MessageDirection.Inbound, DateTimeOffset.UnixEpoch.AddMilliseconds(epoch),
            TimeSpan.FromMilliseconds(epoch), epoch, 3, opcode, payload, "zone");
}
