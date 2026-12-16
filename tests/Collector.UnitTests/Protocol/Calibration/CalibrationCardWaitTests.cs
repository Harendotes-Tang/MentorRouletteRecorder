using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.StateMachine;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Pipeline;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// What the session sees while the calibration card waits for the player - the queue request, the entry, a loss,
/// the CN clear and the duty-start contents - is kept and replayed when the player confirms, so a duty played
/// meanwhile is recorded as it would have been live. The rest of calibration in the pipeline is in
/// <see cref="CalibrationPipelineTests"/>, whose fixture this copies.
/// </summary>
public sealed class CalibrationCardWaitTests : IDisposable
{
    private const string Build = "2026.09.01.0000.0000";
    private readonly TempDirectory _localRoot = TempDirectory.Reserve();

    public void Dispose() => _localRoot.Dispose();

    private static ProfileSelection NoProfile(GameProcessDetection game) => new(
        ProfileCompatibilityStatus.Unsupported, ProfileBinding.FailClosed, null, game.Region, game.GameBuild,
        ProfileSelector.NoProfileMatchesReason);

    private static GameProcessDetection NewBuild =>
        GameProcessDetection.NotRunning with { Region = Region.Cn, GameBuild = Build };

    /// <summary>Calibration services over the test's local root.</summary>
    /// <param name="template">
    /// Template to calibrate from; <see cref="CalibrationObserverTests.Template"/> by default.
    /// </param>
    private CalibrationServices Services(CalibrationTemplate? template = null)
    {
        var selected = template ?? CalibrationObserverTests.Template();
        return new(
            _ => selected,
            () =>
            {
                var selector = new ProfileSelector(ProfileCatalog.LoadMerged(null, _localRoot.Path));
                return game => selector.Select(game.Region, game.GameBuild);
            },
            (draft, chosen, build, now) => LocalProfileWriter.Prepare(draft, chosen, build, now, _localRoot.Path));
    }

    private static LiveProtocolPipeline Pipeline(TestDatabase db, CalibrationServices services) =>
        new(db.Database, db.Clock, new LiveEventBus(db.Clock), NoProfile, null, services);

    /// <summary>A pipeline refreshed for the new build, with a capture session started on it.</summary>
    private static LiveProtocolPipeline Started(TestDatabase db, CalibrationServices services, out string sessionId)
    {
        var pipeline = Pipeline(db, services);
        pipeline.Refresh(NewBuild);
        sessionId = db.OpenCaptureSession(Region.Cn, Build);
        pipeline.OnCaptureStarted(sessionId);
        return pipeline;
    }

    private static IReadOnlyList<MentorRun> AllRuns(TestDatabase db) =>
        new RunRepository(db.Database).Query(null, null, 1, 50).Items;

    private static void Feed(LiveProtocolPipeline pipeline, string sessionId, IEnumerable<DecodedMessage> traffic)
    {
        foreach (var message in traffic)
        {
            pipeline.Accept(message with { CaptureSessionId = sessionId });
        }
    }

    /// <summary>
    /// Audit 2026-10-03 ODp-1, the counting-only half. The card waits for the player, who queues for
    /// the mentor roulette and confirms while waiting. The machine bound by the confirmation is new
    /// and knew nothing of the request, so the duty it led to was ignored and never recorded. What
    /// the session saw of the confirmed profile's messages while the card waited is handed to the
    /// new machine first, in order.
    /// </summary>
    [Fact]
    public void AMentorQueueMadeWhileTheCardWaitedStillBecomesARunAfterConfirming()
    {
        using var db = new TestDatabase();
        var pipeline = ReadyAfterAQueueInferredEvening(db, out var sessionId);

        var request = CalibrationObserverTests.Message(MessageDirection.Outbound, 0xC001,
            CalibrationObserverTests.Bytes(24, (0, 9)), 400_000);
        Feed(pipeline, sessionId, new[] { request });
        var ready = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, ready.State);
        Assert.True(pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)).BoundInSession);
        Assert.Equal(RunState.Idle, pipeline.RunState);

        Feed(pipeline, sessionId, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xA108,
                CalibrationObserverTests.Bytes(136, (2, 15), (3, 4)), 420_000),
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xA107,
                CalibrationObserverTests.Bytes(456, (100, 2)), 420_100),
        });

        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        var run = Assert.Single(AllRuns(db));
        Assert.Equal(9, run.MentorRouletteId);
        Assert.Equal(request.ObservedAtUtc, run.MatchedAtUtc);
    }

    /// <summary>
    /// Audit 2026-10-03, V2-2. While the card waited the player queued and entered the duty, and then
    /// the session lost something: the queue overflowed, the game connection closed, or a direction of
    /// the zone connection was given up. Only the messages used to be kept, so the replay after the
    /// confirmation followed a duty that, as far as the new machine could tell, was still going: it
    /// stayed entered until the game closed, or the next thing seen ended it with a confident result.
    /// The loss is kept in its place among the messages and replayed with them, and ends the duty as it
    /// would have live. A direction given up on a connection that carried none of these messages -
    /// the chat server's - loses nothing, then as live.
    /// </summary>
    [Theory]
    [InlineData("overflow", RunResult.Interrupted)]
    [InlineData("connection", RunResult.Disconnected)]
    [InlineData("zone", RunResult.Interrupted)]
    [InlineData("chat", null)]
    public void ALossWhileTheCardWaitedIsReplayedWithTheMessagesKept(string loss, RunResult? expected)
    {
        using var db = new TestDatabase();
        var pipeline = ReadyWithADutyUnderWay(db, out var sessionId);
        switch (loss)
        {
            case "overflow":
                pipeline.OnEventsDropped(sessionId, 3);
                break;
            case "connection":
                pipeline.OnConnectionLost(sessionId);
                break;
            default:
                pipeline.OnDirectionDamaged(sessionId, loss, MessageDirection.Inbound);
                break;
        }

        var ready = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, ready.State);
        Assert.True(pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)).BoundInSession);

        var run = Assert.Single(AllRuns(db));
        Assert.Equal(9, run.MentorRouletteId);
        Assert.NotNull(run.EnteredAtUtc);
        if (expected is { } result)
        {
            Assert.Equal(result, run.Result);
            Assert.Equal(DetectionConfidence.Low, run.DetectionConfidence);
            Assert.NotNull(run.EndedAtUtc);
        }
        else
        {
            Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
            Assert.Null(run.EndedAtUtc);
        }
    }

    // The CN clear signal while the card waits (duty-result design, section 4 item 7). Its message is
    // not one the draft declares, so without being kept on its own a duty played during 「核对并启用」
    // was replayed as entry and exit only, and ended UNKNOWN with a question at confirmation time.

    /// <summary>The clear seen while the card waited is replayed with the duty, which ends as 通关.</summary>
    [Fact]
    public void AClearSeenWhileTheCardWaitedCompletesTheReplayedRun()
    {
        using var db = new TestDatabase();
        var pipeline = ReadyWithADutyUnderWay(db, out var sessionId);
        var clear = CalibrationTrafficCases.Clear(900_000);
        Feed(pipeline, sessionId, new[] { clear });

        var ready = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, ready.State);
        Assert.True(pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)).BoundInSession);

        var run = Assert.Single(AllRuns(db));
        Assert.Equal(RunResult.Completed, run.Result);
        Assert.False(run.PendingReview);
        Assert.Equal(clear.ObservedAtUtc, run.EndedAtUtc);
        Assert.Equal(1, pipeline.DutyClearSignalCount);
        Assert.Equal(1, pipeline.DutyClearCompletionCount);
    }

    /// <summary>
    /// The game connection closed after the kept clear, while the card still waited: the replay completes
    /// the run and then hands the loss over in its place. The zone change seen after the confirmation is
    /// no longer known to be the exit from that duty, so no exit line is written for it.
    /// </summary>
    [Fact]
    public void AConnectionLostAfterAKeptClearDropsTheExitLine()
    {
        using var db = new TestDatabase();
        var pipeline = ReadyWithADutyUnderWay(db, out var sessionId);
        var notes = new List<DutyClearNote>();
        pipeline.DutyClearObserved += notes.Add;
        Feed(pipeline, sessionId, new[] { CalibrationTrafficCases.Clear(900_000) });
        pipeline.OnConnectionLost(sessionId);

        var ready = pipeline.CalibrationStatus();
        Assert.True(pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)).BoundInSession);
        Feed(pipeline, sessionId, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xA108,
                CalibrationObserverTests.Bytes(136, (2, 16), (3, 4)), 1_900_000),
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xA107,
                CalibrationObserverTests.Bytes(456, (100, 3)), 1_900_100),
        });

        Assert.Equal(RunResult.Completed, Assert.Single(AllRuns(db)).Result);
        Assert.True(Assert.Single(notes).Completed);
        Assert.Equal(1, pipeline.DutyClearCompletionCount);
    }

    /// <summary>
    /// Only while a ready draft waits: a clear from before the card was ready belongs to a duty nothing
    /// will be replayed for, and is not kept.
    /// </summary>
    [Fact]
    public void AClearSeenBeforeTheDraftWasReadyIsNotKept()
    {
        using var db = new TestDatabase();
        var pipeline = ReadyWithADutyUnderWay(db, out _, beforeReady: new[] { CalibrationTrafficCases.Clear(100_000) });

        var ready = pipeline.CalibrationStatus();
        Assert.True(pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)).BoundInSession);

        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        Assert.Equal(0, pipeline.DutyClearSignalCount);
    }

    /// <summary>
    /// Only the exact clear and the two duty-start contents are kept: the director's other messages -
    /// the progress, the two that follow the clear - are not, so none of them reaches the parser the
    /// confirmation binds.
    /// </summary>
    [Fact]
    public void ANearMissWhileTheCardWaitedIsNotKept()
    {
        using var db = new TestDatabase();
        var pipeline = ReadyWithADutyUnderWay(db, out var sessionId);
        Feed(pipeline, sessionId, new[]
        {
            CalibrationTrafficCases.Clear(600_000, command: 0x80000015, parameter: 1),
            CalibrationTrafficCases.Clear(900_000, command: 0x40000007, parameter: 0),
            CalibrationTrafficCases.Clear(900_001, command: 0x40000007, parameter: 1),
        });

        var ready = pipeline.CalibrationStatus();
        Assert.True(pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)).BoundInSession);

        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        Assert.Equal(0, pipeline.IgnoredCount);
        Assert.Equal(0, pipeline.DutyClearSignalCount);
    }

    /// <summary>
    /// A kept clear takes its place under the same bound as every other entry: at most
    /// <c>LiveProtocolPipeline.MaxCardWaitMessages</c> (2048), the oldest going first.
    /// </summary>
    [Fact]
    public void KeptClearsStayWithinTheCardWaitBound()
    {
        using var db = new TestDatabase();
        var pipeline = ReadyWithADutyUnderWay(db, out var sessionId);
        const int maxCardWaitMessages = 2048;
        Feed(pipeline, sessionId, Enumerable.Range(0, maxCardWaitMessages + 10)
            .Select(index => CalibrationTrafficCases.Clear(500_000 + (index * 100L), dutyNumber: (ushort)index)));

        var ready = pipeline.CalibrationStatus();
        Assert.True(pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)).BoundInSession);

        Assert.Equal(maxCardWaitMessages, pipeline.DutyClearSignalCount);
    }

    /// <summary>
    /// Audit 2026-10-20, D1-1. The duty commenced while the card waited, and the player confirmed inside
    /// it. Only the clear used to be kept, so the replay entered the duty without its commencement and
    /// the next live remaining-time report - five minutes later - decided the run had been joined in
    /// progress. The two duty-start contents are kept like the clear, so the replay decides it as live.
    /// </summary>
    [Fact]
    public void ADutyThatCommencedWhileTheCardWaitedIsNotJoinedInProgress()
    {
        using var db = new TestDatabase();
        var pipeline = ReadyWithADutyUnderWay(db, out var sessionId);
        Feed(pipeline, sessionId, new[]
        {
            CalibrationTrafficCases.Clear(494_500, command: 0x40000001, parameter: 7200),
            CalibrationTrafficCases.Clear(494_563, command: 0x80000004, parameter: 7199),
        });

        var ready = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, ready.State);
        Assert.True(pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)).BoundInSession);
        Feed(pipeline, sessionId, new[] { CalibrationTrafficCases.Clear(794_563, command: 0x80000004, parameter: 6899) });

        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        var run = Assert.Single(AllRuns(db));
        Assert.False(run.JoinedInProgress);
    }

    /// <summary>
    /// Audit 2026-10-20, D1-3. A duty entered while the card waited is replayed when the player confirms,
    /// five minutes later. Its time in the duty counts from the entry, not from the replay.
    /// </summary>
    [Fact]
    public void AReplayedEntryCountsItsTimeInTheDutyFromTheEntry()
    {
        using var db = new TestDatabase();
        var pipeline = ReadyWithADutyUnderWay(db, out var sessionId);
        Feed(pipeline, sessionId, CalibrationObserverTests.Noise(430_000, 720_000));

        var ready = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, ready.State);
        Assert.True(pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)).BoundInSession);

        var current = pipeline.GetCurrentRun();
        Assert.Equal(RunState.EnteredDuty, current.State);
        Assert.InRange(current.ElapsedMs!.Value, 299_000, 320_000);
    }

    /// <summary>
    /// A long duty while the card waits sends a remaining-time report every five minutes. Only the first
    /// after anything else is kept - the rest say nothing the replay needs - so they cannot push the queue
    /// request and the entry out of the hour the kept messages span, and the duty is still replayed.
    /// </summary>
    [Fact]
    public void RemainingTimeReportsWhileTheCardWaitsDoNotCrowdOutTheDuty()
    {
        using var db = new TestDatabase();
        var pipeline = ReadyWithADutyUnderWay(db, out var sessionId);
        Feed(pipeline, sessionId, new[] { CalibrationTrafficCases.Clear(494_500, command: 0x40000001, parameter: 7200) }
            .Concat(Enumerable.Range(0, 20).Select(index => CalibrationTrafficCases.Clear(
                494_563 + (index * 300_000L), command: 0x80000004, parameter: (uint)(7199 - (index * 300))))));

        var ready = pipeline.CalibrationStatus();
        Assert.True(pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)).BoundInSession);

        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        var run = Assert.Single(AllRuns(db));
        Assert.Equal(9, run.MentorRouletteId);
        Assert.False(run.JoinedInProgress);
    }

    /// <summary>
    /// The card is ready on the queue-inferred evening (Session1 without its match message, plus a
    /// second queue) and half a minute of noise after it, while the session records nothing.
    /// </summary>
    /// <param name="db">Database under test.</param>
    /// <param name="sessionId">The capture session.</param>
    /// <param name="beforeReady">Extra messages seen before the draft became ready.</param>
    private LiveProtocolPipeline ReadyAfterAQueueInferredEvening(
        TestDatabase db, out string sessionId, IEnumerable<DecodedMessage>? beforeReady = null)
    {
        var pipeline = Started(db, Services(), out sessionId);
        Feed(pipeline, sessionId, CalibrationTrafficCases.Traffic(CalibrationTrafficCases.QueueRequest)
            .Concat(CalibrationObserverTests.Noise(301_000, 330_000))
            .Concat(beforeReady ?? Array.Empty<DecodedMessage>())
            .OrderBy(message => message.Mono));
        Assert.Equal(CalibrationState.Ready, pipeline.CalibrationStatus().State);
        return pipeline;
    }

    /// <summary>
    /// The card is ready and the player is in a mentor duty: queued, placed in the duty's territory and
    /// entered, all while the session records nothing.
    /// </summary>
    /// <param name="db">Database under test.</param>
    /// <param name="sessionId">The capture session.</param>
    /// <param name="beforeReady">Extra messages seen before the draft became ready.</param>
    private LiveProtocolPipeline ReadyWithADutyUnderWay(
        TestDatabase db, out string sessionId, IEnumerable<DecodedMessage>? beforeReady = null)
    {
        var pipeline = ReadyAfterAQueueInferredEvening(db, out sessionId, beforeReady);
        Feed(pipeline, sessionId, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Outbound, 0xC001,
                CalibrationObserverTests.Bytes(24, (0, 9)), 400_000),
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xA108,
                CalibrationObserverTests.Bytes(136, (2, 15), (3, 4)), 420_000),
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xA107,
                CalibrationObserverTests.Bytes(456, (100, 2)), 420_100),
        });
        return pipeline;
    }
}
