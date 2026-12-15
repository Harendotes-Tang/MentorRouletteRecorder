using System.Text.Json.Nodes;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Pipeline;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Protocol.Sharing;
using MentorRecorder.Collector.Storage.Repositories;
using Bed = MentorRecorder.Collector.UnitTests.SharedCalibrationTestBed;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// When a shared code that reads the server's own match takes over from a queue-inferred profile that is
/// already recording (1.4.0-beta.1, real machine): inside the capture session, between two runs, never
/// mid-run, never at the cost of a run the player is already queued for.
/// </summary>
public sealed class SharedCalibrationSwapTimingTests : IDisposable
{
    private readonly Bed _bed = new();

    public void Dispose() => _bed.Dispose();

    /// <summary>
    /// The evening of the report. Evidence had been wiped and capture began after the login burst, so the
    /// first burst holding both the zone marker and the territory is the first duty entry: the required
    /// criterion passes mid-run. Two mentor roulettes follow each other with fifteen seconds between them.
    /// </summary>
    private static DecodedMessage[] ReportedEvening() => Marked(
        CalibrationObserverTests.Noise(1_000, 100_000)
            .Concat(CalibrationObserverTests.QueueAndPop(100_000, 9, 116_000))
            .Concat(CalibrationObserverTests.Noise(101_000, 124_000))
            .Concat(CalibrationObserverTests.Cluster(125_000, 1039))
            .Concat(CalibrationObserverTests.Noise(130_000, 210_000))
            .Concat(CalibrationObserverTests.Cluster(215_000, 5000))
            .Concat(CalibrationObserverTests.Noise(220_000, 230_000))
            .Concat(CalibrationObserverTests.QueueAndPop(230_000, 9, 247_000))
            .Concat(CalibrationObserverTests.Noise(231_000, 253_000))
            .Concat(CalibrationObserverTests.Cluster(254_000, 1039))
            .Concat(CalibrationObserverTests.Noise(260_000, 400_000))
            .Concat(CalibrationObserverTests.Cluster(405_000, 5000))
            .Concat(CalibrationObserverTests.Noise(410_000, 430_000)));

    private static DecodedMessage[] Marked(IEnumerable<DecodedMessage> traffic)
    {
        byte marker = 1;
        return traffic.OrderBy(message => message.Mono).Select(message =>
        {
            if (message.Opcode is not (CalibrationTrafficCases.ZoneInit or CalibrationTrafficCases.Territory or CalibrationTrafficCases.Reply or CalibrationTrafficCases.Request))
            {
                return message;
            }

            var payload = message.Payload.ToArray();
            payload[^1] = marker++;
            return message with { Payload = payload };
        }).ToArray();
    }

    /// <summary>Feeds one message at a time and lets background work land after each: a bind that takes no time at all.</summary>
    private static async Task FeedSettling(LiveProtocolPipeline pipeline, string session, IEnumerable<DecodedMessage> traffic)
    {
        foreach (var message in traffic)
        {
            await Bed.FeedAndSettleAsync(pipeline, session, new[] { message });
        }
    }

    /// <summary>
    /// Both duties of the evening recorded in full, returned in match order. Weak, not wrong: neither record is marked the
    /// way a withdrawn calibration marks what it recorded.
    /// </summary>
    private MentorRun[] AssertTwoCompleteRunsNeverFlagged()
    {
        var runs = _bed.AllRuns().OrderBy(run => run.MatchedAtUtc).ToArray();
        Assert.Equal(2, runs.Length);
        Assert.All(runs, run => Assert.NotNull(run.EnteredAtUtc));
        Assert.All(runs, run => Assert.NotNull(run.EndedAtUtc));
        var revisions = new RunRevisionRepository(_bed.Db.Database);
        Assert.All(runs, run => Assert.DoesNotContain(
            revisions.ListForRun(run.RunId, 1, 50).Items, revision => revision.Reason?.Contains("校准", StringComparison.Ordinal) == true));
        return runs;
    }

    private LiveProtocolPipeline QueueInferredLocalWithBetterCodePublished(LiveEventBus? bus = null)
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.QueueRequest);
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState));
        var pipeline = _bed.Pipeline(_bed.Services(), bus);
        Assert.Equal(ProfileOrigin.Local, pipeline.Refresh(Bed.Game()).Origin);
        return pipeline;
    }

    /// <summary>
    /// The queue-inferred profile records the first duty while the better code passes. The bind is slow: the profile is
    /// written when the first run ends, but the reload behind it lands only after the player has queued again and the
    /// popup has gone by. Selected, but the machine that holds the player's queue request is left alone until that run
    /// is over.
    /// </summary>
    private async Task<(LiveProtocolPipeline Pipeline, DecodedMessage[] Evening, string Session)> SelectedWhileThePlayerIsQueuedAsync()
    {
        var pipeline = QueueInferredLocalWithBetterCodePublished();
        await Bed.Idle(pipeline);
        var evening = ReportedEvening();
        var session = _bed.Start(pipeline);
        await FeedSettling(pipeline, session, Bed.Before(evening, 214_000));
        using var release = new ManualResetEventSlim(false);
        _bed.BeforeReload = () => release.Wait(TimeSpan.FromSeconds(30));
        Bed.Feed(pipeline, session, Bed.From(Bed.Before(evening, 250_000), 214_000));
        release.Set();
        await Bed.Idle(pipeline);
        _bed.BeforeReload = null;

        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        Assert.Null(pipeline.CalibrationStatus().Shared.BoundAtUtc);
        return (pipeline, evening, session);
    }

    [Fact]
    public async Task ACodeVerifiedMidRunIsSwappedInBetweenTheTwoRunsOfTheSameSession()
    {
        var pipeline = QueueInferredLocalWithBetterCodePublished();
        await Bed.Idle(pipeline);
        var evening = ReportedEvening();
        var session = _bed.Start(pipeline);

        // Through the first duty: recorded by the queue-inferred profile, the swap held back while it runs.
        await FeedSettling(pipeline, session, Bed.Before(evening, 214_000));
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        Assert.Equal(ProfileOrigin.Local, pipeline.Current.Origin);

        // The run ends; fifteen idle seconds later the player queues again.
        await FeedSettling(pipeline, session, Bed.From(Bed.Before(evening, 229_000), 214_000));
        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        Assert.NotNull(pipeline.CalibrationStatus().Shared.BoundAtUtc);

        await FeedSettling(pipeline, session, Bed.From(evening, 229_000));

        var runs = AssertTwoCompleteRunsNeverFlagged();
        // The second run was opened by the popup itself, seventeen seconds after the request.
        Assert.Equal(evening.Single(message => message.Opcode == CalibrationTrafficCases.Reply && message.Mono == TimeSpan.FromMilliseconds(247_000)).ObservedAtUtc, runs[1].MatchedAtUtc);
        Assert.NotEqual(runs[0].ProtocolProfileId, runs[1].ProtocolProfileId);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task ASwapThatLandsWhileThePlayerIsAlreadyQueuedStillRecordsTheRun(bool failFirstSwap)
    {
        var (pipeline, evening, session) = await SelectedWhileThePlayerIsQueuedAsync();

        await FeedSettling(pipeline, session, Bed.From(Bed.Before(evening, 400_000), 250_000));
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        Assert.Null(pipeline.CalibrationStatus().Shared.BoundAtUtc);

        if (failFirstSwap)
        {
            using var reject = _bed.Db.Database.CreateCommand();
            reject.CommandText = "CREATE TEMP TRIGGER reject_profile_update BEFORE UPDATE OF protocol_profile_id ON capture_sessions " +
                "BEGIN SELECT RAISE(ABORT, 'transient profile update failure'); END;";
            reject.ExecuteNonQuery();
        }

        await FeedSettling(pipeline, session, Bed.From(evening, 400_000));
        if (failFirstSwap)
        {
            Assert.Null(pipeline.CalibrationStatus().Shared.BoundAtUtc);
            using var recover = _bed.Db.Database.CreateCommand();
            recover.CommandText = "DROP TRIGGER reject_profile_update;";
            recover.ExecuteNonQuery();
            await FeedSettling(pipeline, session, CalibrationObserverTests.Noise(440_000, 450_000));
        }

        AssertTwoCompleteRunsNeverFlagged();
        // Owed, not forgotten: it took over the moment that run ended, in this same session.
        Assert.NotNull(pipeline.CalibrationStatus().Shared.BoundAtUtc);
    }

    /// <summary>
    /// Audit 2026-10-03, V3-3. Every code of a build records under one profile id, so a code's own runs are told
    /// apart by when it began recording, and that moment is kept with its document. A code selected while the
    /// profile in force still held the player's run is owed the swap; capture stopped before it came due, so the
    /// swap went with the session and the code records from the next one. Its runs therefore date from the stop.
    /// The moment its file was written was kept instead, and everything the other profile recorded between the
    /// two was later taken for this code's own: marked pending review when the code was withdrawn, and counted
    /// as its proving duty across a restart.
    /// </summary>
    [Fact]
    public async Task ACodeWhoseSwapWasStillOwedWhenCaptureStoppedRecordsFromTheStop()
    {
        var (pipeline, _, session) = await SelectedWhileThePlayerIsQueuedAsync();
        var document = ProfileLoader.Load(_bed.SharedProfilePath).ProfileSha256;
        Assert.NotNull(_bed.Store.BoundSince(Region.Cn, Bed.Build, document));

        _bed.Db.Clock.UtcNow += TimeSpan.FromHours(2);
        await Bed.StopAndSettleAsync(pipeline, session);

        Assert.Equal(
            UtcTimestamp.Truncate(_bed.Db.Clock.UtcNow - SharedBindResult.ClockAllowance),
            _bed.Store.BoundSince(Region.Cn, Bed.Build, document));
    }

    /// <summary>
    /// Review 2026-12-14, item 5. A code bound between two runs swaps the parser at once; when that swap fails - the
    /// session row cannot be written - the code is selected all the same, so the swap is owed, exactly as when it fails
    /// later (<c>SettleOwedSharedSwap</c>). Forgotten, the old parser recorded the rest of the session under a shared
    /// profile the card and the diagnostics already showed, and withdrawing that profile could not stop it.
    /// </summary>
    [Fact]
    public async Task ASwapThatFailsWhenTheCodeIsBoundIsOwedNotForgotten()
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.QueueRequest);
        var pipeline = _bed.Pipeline(_bed.Services(fetch: false));
        Assert.Equal(ProfileOrigin.Local, pipeline.Refresh(Bed.Game()).Origin);
        var session = _bed.Start(pipeline);
        await FeedSettling(pipeline, session, CalibrationObserverTests.Noise(1_000, 10_000));
        var local = SessionProfile(session);
        _bed.WriteSharedProfile(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState).Payload);
        using (var reject = _bed.Db.Database.CreateCommand())
        {
            reject.CommandText = "CREATE TEMP TRIGGER reject_profile_update BEFORE UPDATE OF protocol_profile_id ON capture_sessions " +
                "BEGIN SELECT RAISE(ABORT, 'transient profile update failure'); END;";
            reject.ExecuteNonQuery();
        }

        var result = ((ISharedCalibrationHost)pipeline).CommitSharedBind(
            new SharedBindRequest(Bed.SharedProfileId, _bed.DiskSelect(), null));

        Assert.Equal(SharedBindOutcome.Selected, result.Outcome);
        Assert.True(result.SwapOwed);
        Assert.Equal("AFTER_THIS_RUN", result.Reason);
        Assert.Equal(local, SessionProfile(session));

        using (var recover = _bed.Db.Database.CreateCommand())
        {
            recover.CommandText = "DROP TRIGGER reject_profile_update;";
            recover.ExecuteNonQuery();
        }

        await FeedSettling(pipeline, session, CalibrationObserverTests.Noise(10_000, 12_000));
        Assert.Equal(Bed.SharedProfileId, SessionProfile(session));
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
    }

    /// <summary>
    /// Review 2026-12-14, item 40. The shared session holds a withdrawal or a swap while a run is under way, and a queue
    /// request the queue-inferred machine has parked is one: the machine still reads IDLE, but the duty that request
    /// leads to would be lost with the profile. It reads the pipeline's own rule (RunUnderWay), not the bare state.
    /// </summary>
    [Fact]
    public async Task AQueueRequestTheMachineHasParkedCountsAsARunInFlight()
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.QueueRequest);
        var pipeline = _bed.Pipeline(_bed.Services(fetch: false));
        Assert.Equal(ProfileOrigin.Local, pipeline.Refresh(Bed.Game()).Origin);
        var session = _bed.Start(pipeline);
        var evening = ReportedEvening();
        var host = (ISharedCalibrationHost)pipeline;

        await FeedSettling(pipeline, session, Bed.Before(evening, 100_000));
        Assert.False(host.SharedRunInFlight());

        await FeedSettling(pipeline, session, Bed.From(Bed.Before(evening, 101_000), 100_000));
        Assert.Equal(RunState.Idle, pipeline.RunState);
        Assert.True(host.SharedRunInFlight());
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
    }

    private string? SessionProfile(string session)
    {
        using var command = _bed.Db.Database.CreateCommand();
        command.CommandText = "SELECT protocol_profile_id FROM capture_sessions WHERE capture_session_id = $id";
        command.Parameters.AddWithValue("$id", session);
        return command.ExecuteScalar() as string;
    }

    private DecodedMessage DelayedNoise(string session, long monoMs, int queueMs)
    {
        var noise = CalibrationObserverTests.Noise(monoMs, monoMs + 500).First() with
        {
            CaptureSessionId = session,
            QueuedAt = (_bed.Db.Clock, _bed.Db.Clock.Elapsed),
        };
        _bed.Db.Clock.Elapsed += TimeSpan.FromMilliseconds(queueMs);
        return noise;
    }

    [Theory]
    [InlineData(false, 0)]
    [InlineData(true, 0)]
    [InlineData(true, 6000)]
    public void AReplayedEntryCountsOnlySilenceSinceTheLastMessageForDisplay(bool laterMessage, int queueMs)
    {
        var pipeline = _bed.Pipeline(_bed.Services(fetch: false));
        pipeline.Refresh(Bed.Game());
        var session = _bed.Start(pipeline);
        Bed.Feed(pipeline, session, CalibrationObserverTests.Session1());
        Bed.Feed(pipeline, session, CalibrationObserverTests.QueueAndPop(400_000, 9, 416_000)
            .Concat(CalibrationObserverTests.Cluster(420_000, 1039).Where(message => message.Mono <= TimeSpan.FromMilliseconds(420_400))));
        if (laterMessage)
        {
            _bed.Db.Clock.Elapsed += TimeSpan.FromSeconds(30);
            pipeline.Accept(DelayedNoise(session, 450_400, queueMs));
        }
        _bed.Db.Clock.Elapsed += TimeSpan.FromSeconds(9);
        Assert.True(pipeline.ConfirmCalibration(Bed.AllCorrect(pipeline.CalibrationStatus())).BoundInSession);
        var current = pipeline.GetCurrentRun();
        Assert.Equal(RunState.EnteredDuty, current.State);
        var capturedMs = laterMessage ? 30_000 : 0;
        Assert.InRange(current.ElapsedMs!.Value, capturedMs + queueMs + 9_000, capturedMs + queueMs + 14_000);
        pipeline.OnConnectionLost(session);
        Assert.Equal(capturedMs, Assert.Single(_bed.AllRuns()).DurationMs);
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
    }

    [Theory]
    [InlineData(false, 5000, 0, 0)]
    [InlineData(false, 5001, 0, 0)]
    [InlineData(false, 4900, 200, 0)]
    [InlineData(false, 0, 0, 6000)]
    [InlineData(true, 5000, 0, 0)]
    [InlineData(true, 5001, 0, 0)]
    [InlineData(true, 4900, 200, 0)]
    [InlineData(true, 0, 0, 6000)]
    public async Task AStagedPopupAgesDuringSilenceBeforeBinding(bool shared, int silenceMs, int writeMs, int queueMs)
    {
        var bus = new LiveEventBus(_bed.Db.Clock);
        var pipeline = _bed.Pipeline(_bed.Services(fetch: false), bus);
        pipeline.Refresh(Bed.Game());
        var session = _bed.Start(pipeline);
        SharedCandidateStage? stage = null;
        if (shared)
        {
            _bed.WriteSharedProfile(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState).Payload);
            stage = new SharedCandidateStage(session, _bed.DiskSelect()(Bed.Game()).Profile!);
        }
        else
        {
            Bed.Feed(pipeline, session, CalibrationObserverTests.Session1());
            Assert.Equal(CalibrationState.Ready, pipeline.CalibrationStatus().State);
        }

        using var live = bus.Subscribe(Guid.NewGuid().ToString("D"));
        _bed.Db.Clock.Elapsed = TimeSpan.FromHours(2);
        foreach (var item in CalibrationObserverTests.QueueAndPop(400_000, 9, 416_000))
        {
            var message = item with { CaptureSessionId = session };
            pipeline.Accept(message);
            stage?.Accept(message);
        }
        var popupAt = _bed.Db.Clock.Elapsed;
        if (queueMs > 0)
        {
            // A later packet was decoded just 100 ms after the popup but delivered six seconds late.
            _bed.Db.Clock.Elapsed += TimeSpan.FromMilliseconds(100);
            var noise = DelayedNoise(session, 416_100, queueMs);
            pipeline.Accept(noise);
            stage?.Accept(noise);
        }
        _bed.Db.Clock.Elapsed += TimeSpan.FromMilliseconds(silenceMs);
        var beforeWrite = _bed.Db.Clock.Elapsed;
        if (writeMs > 0)
        {
            using var command = _bed.Db.Database.CreateCommand();
            command.Connection!.CreateFunction("advance_match_clock", () =>
            {
                _bed.Db.Clock.Elapsed += TimeSpan.FromMilliseconds(writeMs);
                return 0L;
            });
            command.CommandText = "CREATE TEMP TRIGGER delay_match AFTER INSERT ON mentor_runs " +
                "BEGIN SELECT advance_match_clock(); END;";
            command.ExecuteNonQuery();
        }
        if (stage is not null)
        {
            var result = ((ISharedCalibrationHost)pipeline).CommitSharedBind(
                new SharedBindRequest(Bed.SharedProfileId, _bed.DiskSelect(), stage));
            Assert.Equal(SharedBindOutcome.Bound, result.Outcome);
        }
        else
        {
            Assert.True(pipeline.ConfirmCalibration(Bed.AllCorrect(pipeline.CalibrationStatus())).BoundInSession);
        }

        var match = Assert.Single(await StateChanges(live), payload => payload["state"]!.GetValue<string>() == "MENTOR_MATCHED");
        Assert.Equal(beforeWrite + TimeSpan.FromMilliseconds(writeMs), _bed.Db.Clock.Elapsed);
        if (_bed.Db.Clock.Elapsed - popupAt > TimeSpan.FromSeconds(5)) Assert.False(match.ContainsKey("match_from_queue"));
        else Assert.False(match["match_from_queue"]!.GetValue<bool>());
        Assert.Single(_bed.AllRuns());
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
    }

    /// <summary>
    /// First run with nothing in force: the code binds when the duty's own loading burst completes the
    /// required criterion, and the staged popup and the staged entry reach the desktop back to back. A popup
    /// that is nine seconds old is history, not news - only an explicit <c>match_from_queue: false</c> is
    /// spoken, so the replayed match leaves the field out. The entry, and the next live popup, still speak.
    /// </summary>
    [Fact]
    public async Task APopupReplayedFromStagingIsNotAnnouncedAsAFreshMatch()
    {
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState));
        var bus = new LiveEventBus(_bed.Db.Clock);
        var pipeline = _bed.Pipeline(_bed.Services(), bus);
        Assert.Equal(ProfileStatus.UnsupportedBuild, pipeline.Refresh(Bed.Game()).Status);
        await Bed.Idle(pipeline);
        using var live = bus.Subscribe(Guid.NewGuid().ToString("D"));
        var evening = ReportedEvening();
        var session = _bed.Start(pipeline);

        await FeedSettling(pipeline, session, Bed.Before(evening, 214_000));
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        var replayed = await StateChanges(live);
        var stale = Assert.Single(replayed, payload => payload["state"]!.GetValue<string>() == "MENTOR_MATCHED");
        Assert.Null(stale["match_from_queue"]);
        Assert.NotNull(stale["run"]);
        Assert.Contains(replayed, payload => payload["state"]!.GetValue<string>() == "ENTERED_DUTY");

        await FeedSettling(pipeline, session, Bed.From(evening, 214_000));
        var fresh = Assert.Single(await StateChanges(live), payload => payload["state"]!.GetValue<string>() == "MENTOR_MATCHED");
        Assert.False(fresh["match_from_queue"]!.GetValue<bool>());
        Assert.Equal(2, _bed.AllRuns().Count);
    }

    /// <summary>
    /// Audit 2026-11-26 D1b-1. A bind refused because the staging is not this session's (or overflowed) changes
    /// nothing: the shared session leaves the candidate to try again, so the pipeline must not have installed the
    /// reloaded selector either, or the next selection would bind the written profile without that commit.
    /// </summary>
    [Fact]
    public void ABindRefusedForItsStagingLeavesTheSelectorAsItWas()
    {
        var pipeline = _bed.Pipeline(_bed.Services(fetch: false));
        Assert.NotEqual(ProfileOrigin.Shared, pipeline.Refresh(Bed.Game()).Origin);
        var session = _bed.Start(pipeline);
        _bed.WriteSharedProfile(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState).Payload);

        var refused = ((ISharedCalibrationHost)pipeline).CommitSharedBind(
            new SharedBindRequest(Bed.SharedProfileId, _bed.DiskSelect(), null));

        Assert.Equal(SharedBindOutcome.SessionChanged, refused.Outcome);
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
        Assert.NotEqual(ProfileOrigin.Shared, pipeline.Refresh(Bed.Game()).Origin);
    }

    private static async Task<IReadOnlyList<JsonObject>> StateChanges(LiveEventSubscription subscription) =>
        (await subscription.DrainAsync())
            .Where(payload => payload["kind"]?.GetValue<string>() == LiveEventBus.KindToken(LiveEventKind.RunStateChanged))
            .ToArray();
}
