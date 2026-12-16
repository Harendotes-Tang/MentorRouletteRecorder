using System.Buffers.Binary;
using System.Diagnostics;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Parsing;
using MentorRecorder.Collector.Protocol.Pipeline;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The steps of the live pipeline that a request handler or a capture stop drives - reading a finished run,
/// replaying what a confirmation waited through, ending the run in flight - while a long unit of work (a staged
/// batch, a purge, an import) holds the database. What they read and write waits for it as live capture: the long
/// work gives way, the step is not held for its whole length, and nothing the step began is refused half-way or
/// left unpublished (re-review 2026-12-02, RV-C1 / RV-C2).
/// </summary>
public sealed class LivePipelineDatabaseWaitTests
{
    private const int MentorRoulette = 42;
    private const ushort SyntheticSegmentType = 61440;
    private static readonly DateTimeOffset Start = new(2026, 9, 4, 4, 0, 0, TimeSpan.Zero);

    /// <summary>Well under <see cref="DatabaseBlocker.GivingWayHold"/>: a step that waited the hold out took longer.</summary>
    private static readonly TimeSpan Prompt = TimeSpan.FromSeconds(5);

    [Fact]
    public void IdenticalRefusalsPersistIndividuallyEvenOnceTheErrorRingIsFull()
    {
        using var fixture = new TestDatabase();
        var (pipeline, session) = Recording(fixture, new LiveEventBus(fixture.Clock));
        var stored = new ParserErrorRepository(fixture.Database, fixture.Clock);
        var invalid = Message(session, 61441, 1000, new byte[1]);
        for (var i = 0; i < ProfileMessageParser.ErrorRingCapacity + 1; i++) pipeline.Accept(invalid);
        Assert.Equal(ProfileMessageParser.ErrorRingCapacity + 1, stored.Count());
        Assert.Equal(ProfileMessageParser.ErrorRingCapacity, pipeline.RecentErrors.Count);

        pipeline.Accept(Message(session, 50000, 1500, new byte[1]));
        pipeline.Accept(Pop(session, 2000));
        Assert.Equal(1, pipeline.IgnoredCount);
        Assert.Equal(1, pipeline.ParseOkCount);
        Assert.Equal(ProfileMessageParser.ErrorRingCapacity + 1, pipeline.ParseFailCount);
        Assert.Equal(pipeline.ParseFailCount, stored.Count());
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
    }

    /// <summary>
    /// A refusal's diagnostic row is written under the pipeline lock inside the per-message live-capture scope, so
    /// it waits for the database as live capture does: a long hold gives way and the row is still kept, instead of
    /// the capture thread waiting the hold out (review 2026-12-14, item 43: already so since H1a-1; the test pins it).
    /// </summary>
    [Fact]
    public async Task ARefusalIsPersistedPromptlyWhileALongHoldGivesWay()
    {
        using var fixture = new TestDatabase();
        var (pipeline, session) = Recording(fixture, new LiveEventBus(fixture.Clock));
        var stored = new ParserErrorRepository(fixture.Database, fixture.Clock);

        var holder = DatabaseBlocker.GivingWay(fixture.Database);
        await holder.Entered.WaitAsync(TimeSpan.FromSeconds(10));
        var refused = Stopwatch.StartNew();
        try
        {
            pipeline.Accept(Message(session, 61441, 1000, new byte[1]));
        }
        finally
        {
            refused.Stop();
            await holder.DisposeAsync();
        }

        Assert.True(refused.Elapsed < Prompt, $"the refusal waited {refused.Elapsed.TotalMilliseconds:F0} ms");
        Assert.True(holder.GaveWay);
        Assert.Equal(1, pipeline.ParseFailCount);
        Assert.Equal(1, stored.Count());
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
    }

    /// <summary>
    /// A finished run read on a pipe's read loop, where reads wait only briefly for the database, during a long hold:
    /// the collapse to IDLE is answered and published once at once. A terminal state holds no run, so the collapse
    /// reads no row and has nothing the short wait could refuse after the machine moved (re-review 2026-12-02, RV-C1:
    /// this half of the finding does not occur; the test pins it).
    /// </summary>
    [Fact]
    public async Task ReadingAFinishedRunOnTheReadLoopPublishesTheCollapseDuringALongHold()
    {
        using var fixture = new TestDatabase();
        var bus = new LiveEventBus(fixture.Clock);
        var (pipeline, session) = Recording(fixture, bus);
        pipeline.Accept(Pop(session, 10_000));
        pipeline.Accept(Zone(session, 15_000));
        pipeline.OnConnectionLost(session);
        Assert.Equal(RunState.Disconnected, pipeline.RunState);
        using var subscription = bus.Subscribe(Guid.NewGuid().ToString("D"));

        var holder = DatabaseBlocker.GivingWay(fixture.Database);
        await holder.Entered.WaitAsync(TimeSpan.FromSeconds(10));
        LiveRunSnapshot current;
        var read = Stopwatch.StartNew();
        try
        {
            // As PipeConnection answers GetCurrentRun (MessageDispatcher.ReadOnlyMessageTypes).
            using var boundedWaits = fixture.Database.BoundGateWaits();
            current = pipeline.GetCurrentRun();
        }
        finally
        {
            read.Stop();
            await holder.DisposeAsync();
        }

        Assert.Equal(RunState.Idle, current.State);
        Assert.True(read.Elapsed < Prompt, $"the read waited {read.Elapsed.TotalMilliseconds:F0} ms");
        Assert.False(holder.GaveWay);
        Assert.Single(await subscription.DrainAsync(), payload => Kind(payload) == "run_state_changed" &&
            payload["state"]!.GetValue<string>() == "IDLE");
        Assert.Equal(RunState.Idle, pipeline.GetCurrentRun().State);
    }

    /// <summary>
    /// The player confirms the calibration card after queueing for and entering a mentor duty while it waited. The
    /// session row is updated and the kept messages are replayed into the new machine while the pipeline's lock is
    /// held; those writes and reads wait as live capture, so the hold gives way and the replayed run is recorded and
    /// published at once instead of after the hold.
    /// </summary>
    [Fact]
    public async Task AConfirmationReplaysWhatTheCardWaitedThroughWhileALongHoldGivesWay()
    {
        using var bed = new SharedCalibrationTestBed();
        var bus = new LiveEventBus(bed.Db.Clock);
        var pipeline = bed.Pipeline(bed.Services(fetch: false), bus);
        pipeline.Refresh(SharedCalibrationTestBed.Game());
        var session = bed.Start(pipeline);
        SharedCalibrationTestBed.Feed(pipeline, session, CalibrationTrafficCases.Traffic(CalibrationTrafficCases.QueueRequest)
            .Concat(CalibrationObserverTests.Noise(301_000, 330_000)));
        // Queued and entered while the card waited (CalibrationPipelineTests.ReadyWithADutyUnderWay).
        SharedCalibrationTestBed.Feed(pipeline, session, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Outbound, 0xC001,
                CalibrationObserverTests.Bytes(24, (0, 9)), 400_000),
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xA108,
                CalibrationObserverTests.Bytes(136, (2, 15), (3, 4)), 420_000),
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xA107,
                CalibrationObserverTests.Bytes(456, (100, 2)), 420_100),
        });
        var ready = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, ready.State);
        Assert.Empty(bed.AllRuns());
        using var subscription = bus.Subscribe(Guid.NewGuid().ToString("D"));

        var holder = DatabaseBlocker.GivingWay(bed.Db.Database);
        await holder.Entered.WaitAsync(TimeSpan.FromSeconds(10));
        CalibrationConfirmation result;
        var confirmed = Stopwatch.StartNew();
        try
        {
            result = pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready));
        }
        finally
        {
            confirmed.Stop();
            await holder.DisposeAsync();
        }

        Assert.True(result.BoundInSession);
        Assert.True(confirmed.Elapsed < Prompt, $"the confirmation waited {confirmed.Elapsed.TotalMilliseconds:F0} ms");
        Assert.True(holder.GaveWay);
        var run = Assert.Single(bed.AllRuns());
        Assert.Equal(9, run.MentorRouletteId);
        Assert.NotNull(run.EnteredAtUtc);
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        Assert.Contains(await subscription.DrainAsync(), payload => Kind(payload) == "run_created");
    }

    /// <summary>
    /// Capture stops while a duty is recorded. Ending the run in flight waits as live capture, so the hold gives way
    /// and the run is closed and published at once instead of after the hold.
    /// </summary>
    [Fact]
    public async Task StoppingCaptureEndsTheRunInFlightWhileALongHoldGivesWay()
    {
        using var fixture = new TestDatabase();
        var bus = new LiveEventBus(fixture.Clock);
        var (pipeline, session) = Recording(fixture, bus);
        pipeline.Accept(Pop(session, 10_000));
        pipeline.Accept(Zone(session, 15_000));
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        using var subscription = bus.Subscribe(Guid.NewGuid().ToString("D"));

        var holder = DatabaseBlocker.GivingWay(fixture.Database);
        await holder.Entered.WaitAsync(TimeSpan.FromSeconds(10));
        var stopped = Stopwatch.StartNew();
        try
        {
            pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
        }
        finally
        {
            stopped.Stop();
            await holder.DisposeAsync();
        }

        Assert.True(stopped.Elapsed < Prompt, $"the stop waited {stopped.Elapsed.TotalMilliseconds:F0} ms");
        Assert.True(holder.GaveWay);
        Assert.NotNull(Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items).EndedAtUtc);
        Assert.Contains(await subscription.DrainAsync(), payload => Kind(payload) == "run_finished");
    }

    /// <summary>
    /// Review 2026-12-16 M5: a request handler or a shared-calibration task that writes while it holds the pipeline's
    /// lock - here saving the capture settings, as <c>UpdateCaptureSettings</c> does - holds the capture thread behind
    /// that lock, where its wait is announced to nobody. Its own wait for the database is therefore a live-capture wait,
    /// whatever thread it is on: the long hold gives way and the write lands at once instead of after the hold.
    /// </summary>
    [Fact]
    public async Task AWriteUnderThePipelineLockMakesALongHoldGiveWayWhicheverThreadHoldsIt()
    {
        using var fixture = new TestDatabase();
        var (pipeline, session) = Recording(fixture, new LiveEventBus(fixture.Clock));
        var settings = new SettingsRepository(fixture.Database, fixture.Clock);

        var holder = DatabaseBlocker.GivingWay(fixture.Database);
        await holder.Entered.WaitAsync(TimeSpan.FromSeconds(10));
        var saved = Stopwatch.StartNew();
        try
        {
            pipeline.ApplyCandidateSettings(enabled: false, persist: () => settings.SetSetting("capture.test_marker", "true"));
        }
        finally
        {
            saved.Stop();
            await holder.DisposeAsync();
        }

        Assert.True(saved.Elapsed < Prompt, $"the settings write waited {saved.Elapsed.TotalMilliseconds:F0} ms");
        Assert.True(holder.GaveWay);
        Assert.Equal("true", settings.GetSetting("capture.test_marker"));
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
    }

    /// <summary>
    /// Review 2026-12-16 (low): the run in flight read on a pipe's read loop while a long unit of work holds the
    /// database. It is read off the writer's gate, so the poll neither waits there under the pipeline's lock - holding the
    /// capture thread behind it - nor is refused after the read loop's short wait: the committed row is answered.
    /// </summary>
    [Fact]
    public async Task ReadingTheRunInFlightOnTheReadLoopNeitherWaitsForNorIsRefusedByALongHold()
    {
        using var fixture = new TestDatabase();
        var (pipeline, session) = Recording(fixture, new LiveEventBus(fixture.Clock));
        pipeline.Accept(Pop(session, 10_000));
        pipeline.Accept(Zone(session, 15_000));
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);

        var holder = new DatabaseBlocker(fixture.Database);
        await holder.Entered.WaitAsync(TimeSpan.FromSeconds(10));
        LiveRunSnapshot current;
        try
        {
            // As PipeConnection answers GetCurrentRun (MessageDispatcher.ReadOnlyMessageTypes).
            using var boundedWaits = fixture.Database.BoundGateWaits();
            current = pipeline.GetCurrentRun();
            Assert.False(holder.Finished);
        }
        finally
        {
            await holder.DisposeAsync();
        }

        Assert.Equal(RunState.EnteredDuty, current.State);
        Assert.NotNull(current.Run);
        Assert.NotNull(current.Run!.EnteredAtUtc);
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
    }

    /// <summary>A pipeline recording with the synthetic profile on a capture session of its own.</summary>
    private static (LiveProtocolPipeline Pipeline, string Session) Recording(TestDatabase fixture, LiveEventBus bus)
    {
        var selection = SyntheticProfile.Select();
        Assert.True(selection.IsUsable);
        var pipeline = new LiveProtocolPipeline(fixture.Database, fixture.Clock, bus, _ => selection);
        var session = fixture.OpenCaptureSession(Region.Cn, null, ProfileStatus.Verified);
        pipeline.OnCaptureStarted(session);
        return (pipeline, session);
    }

    private static string Kind(JsonObject payload) => payload["kind"]?.GetValue<string>() ?? string.Empty;

    /// <summary>A decoded message for the synthetic profile.</summary>
    private static DecodedMessage Message(string session, ushort opcode, long monoMs, byte[] payload) =>
        new(session, MessageDirection.Inbound, Start.AddMilliseconds(monoMs), TimeSpan.FromMilliseconds(monoMs),
            monoMs, SyntheticSegmentType, opcode, payload, "synthetic-connection");

    private static DecodedMessage Pop(string session, long monoMs)
    {
        var payload = new byte[8];
        BinaryPrimitives.WriteUInt16LittleEndian(payload.AsSpan(0), MentorRoulette);
        BinaryPrimitives.WriteUInt32LittleEndian(payload.AsSpan(4), 900_001);
        return Message(session, 61441, monoMs, payload);
    }

    private static DecodedMessage Zone(string session, long monoMs)
    {
        var payload = new byte[16];
        BinaryPrimitives.WriteUInt32LittleEndian(payload.AsSpan(0), 800_001);
        BinaryPrimitives.WriteUInt32LittleEndian(payload.AsSpan(4), 900_001);
        BinaryPrimitives.WriteUInt32LittleEndian(payload.AsSpan(8), 1);
        payload[12] = 1;
        return Message(session, 61442, monoMs, payload);
    }
}
