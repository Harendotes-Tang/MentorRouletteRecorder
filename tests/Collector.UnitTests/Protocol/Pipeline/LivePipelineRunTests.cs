using System.Buffers.Binary;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Storage.Repositories;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Protocol.Pipeline;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The live bridge, <see cref="Protocol.Pipeline.LiveProtocolPipeline"/>, over the synthetic profile: decoded messages and capture
/// lifecycle reports in, runs and published run events out, including connection losses and damaged directions.
/// The processor underneath is covered in <see cref="ProtocolPipelineTests"/>, and the CN clear signal in
/// <see cref="LivePipelineDutyClearTests"/>.
/// </summary>
public sealed class LivePipelineRunTests : LivePipelineTestBase
{
    /// <summary>
    /// The live bridge stamps its lifecycle events with a monotonic reading, and the duration
    /// of a run is that reading minus the entry reading. Both must come off the same clock:
    /// the pipeline's own session timer starts later than the capture source's, so mixing
    /// them shortens an interrupted duty, usually all the way to zero.
    /// </summary>
    [Fact]
    public void LiveLifecycleEventsUseTheSameMonotonicClockAsTheMessages()
    {
        using var fixture = new TestDatabase();

        var pipeline = NewPipeline(fixture);
        pipeline.OnCaptureStarted(SessionId);

        pipeline.Accept(PopMessage(10_000));
        pipeline.Accept(ZoneMessage(15_000));
        pipeline.Accept(JobMessage(900_000));

        // The stop is observed a long time after the last message in wall-clock terms, but
        // the duty lasted from the entry to the last thing the game actually said.
        fixture.Clock.UtcNow = Start.AddMilliseconds(950_000);
        pipeline.OnCaptureStopped(SessionId, CaptureEndReason.UserStop);

        var run = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Equal(RunResult.Interrupted, run.Result);
        Assert.Equal(885_000, run.DurationMs);
    }

    /// <summary>
    /// Every <c>run_state_changed</c> the live bridge publishes carries the run it is about.
    ///
    /// A client announcing "进入 {duty}" reads the name off this event and de-duplicates by
    /// <c>run_id</c>. Without them it falls back to the snapshot taken when the pop arrived --
    /// which on the CN client names no duty at all -- so every entry is announced as
    /// "进入 未知副本" and every reconnect replays the announcement (review finding H-3).
    /// </summary>
    [Fact]
    public async Task EveryStateChangeCarriesTheRunItIsAbout()
    {
        using var fixture = new TestDatabase();
        var bus = new LiveEventBus(fixture.Clock);
        var pipeline = NewPipeline(fixture, bus);
        using var subscription = bus.Subscribe(Guid.NewGuid().ToString("D"));

        pipeline.OnCaptureStarted(SessionId);
        pipeline.Accept(PopMessage(10_000));
        pipeline.Accept(ZoneMessage(15_000));

        var stateChanges = (await subscription.DrainAsync())
            .Where(payload => payload["kind"]!.GetValue<string>() == "run_state_changed")
            .ToArray();

        Assert.NotEmpty(stateChanges);
        Assert.All(stateChanges, payload => Assert.NotNull(payload["run"]));

        var runId = new RunRepository(fixture.Database).Query(null, null, 1, 50).Items.Single().RunId;
        var entered = stateChanges.Single(
            payload => payload["state"]!.GetValue<string>() == "ENTERED_DUTY");
        Assert.Equal(runId, entered["run"]!["run_id"]!.GetValue<string>());
        Assert.Equal(900_001, entered["run"]!["content_id"]!.GetValue<int>());
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task MatchSourceTravelsWithLiveAndReplayedStateEvents(bool fromQueue)
    {
        using var fixture = new TestDatabase();
        var bus = new LiveEventBus(fixture.Clock);
        var pipeline = NewPipeline(fixture, bus, MatchSourceSelection(fromQueue));
        using var live = bus.Subscribe(Guid.NewGuid().ToString("D"));
        pipeline.OnCaptureStarted(SessionId);
        pipeline.Accept(PopMessage(10_000) with
        {
            Direction = fromQueue ? MessageDirection.Outbound : MessageDirection.Inbound,
        });
        if (fromQueue)
        {
            Assert.Empty(await live.DrainAsync());
            pipeline.Accept(KnownDutyZoneMessage(15_000));
        }

        var matched = Assert.Single(await live.DrainAsync(), payload =>
            payload["kind"]!.GetValue<string>() == "run_state_changed" &&
            payload["state"]!.GetValue<string>() == (fromQueue ? "ENTERED_DUTY" : "MENTOR_MATCHED"));
        Assert.Equal(fromQueue, matched["match_from_queue"]!.GetValue<bool>());
        Assert.NotNull(matched["run"]);

        using var replay = bus.Subscribe(Guid.NewGuid().ToString("D"));
        var replayed = Assert.Single(await replay.DrainAsync(), payload =>
            payload["event_id"]!.GetValue<string>() == matched["event_id"]!.GetValue<string>());
        Assert.Equal(fromQueue, replayed["match_from_queue"]!.GetValue<bool>());
    }

    /// <summary>
    /// Reported from a real evening: the match popped and was announced, somebody withdrew, the
    /// finder put the party back in the queue by itself, and when the match popped again nothing
    /// was said. The second pop is the same run - the machine refreshes it and the state does not
    /// change - so no state event went out and the desktop had nothing to speak for. A pop that
    /// arrives well after the last one is a new popup on the player's screen, and says so; the
    /// three or four copies the client sends within a second of each other are still one.
    /// </summary>
    [Fact]
    public async Task AMatchOfferedAgainAfterSomeoneWithdrewIsAnnouncedAgain()
    {
        using var fixture = new TestDatabase();
        var bus = new LiveEventBus(fixture.Clock);
        var pipeline = NewPipeline(fixture, bus, MatchSourceSelection(fromQueue: false));
        using var live = bus.Subscribe(Guid.NewGuid().ToString("D"));
        pipeline.OnCaptureStarted(SessionId);

        pipeline.Accept(PopMessage(10_000));
        pipeline.Accept(PopMessage(10_300));
        var first = (await live.DrainAsync()).Where(payload =>
            payload["kind"]!.GetValue<string>() == "run_state_changed").ToArray();
        Assert.Single(first);
        Assert.Equal(1, first[0]["match_offer"]!.GetValue<int>());

        // Inside the match window: the same run, offered a second time.
        pipeline.Accept(PopMessage(40_000));
        var second = Assert.Single(await live.DrainAsync(), payload =>
            payload["kind"]!.GetValue<string>() == "run_state_changed");
        Assert.Equal("MENTOR_MATCHED", second["state"]!.GetValue<string>());
        Assert.Equal(2, second["match_offer"]!.GetValue<int>());
        Assert.Equal(first[0]["run"]!["run_id"]!.GetValue<string>(), second["run"]!["run_id"]!.GetValue<string>());
        Assert.False(second["match_from_queue"]!.GetValue<bool>());

        // Long after it: the machine closes the lapsed run and opens another, and the state is
        // MENTOR_MATCHED before and after - which used to mean no event, and no voice, at all.
        pipeline.Accept(PopMessage(400_000));
        var third = Assert.Single(await live.DrainAsync(), payload =>
            payload["kind"]!.GetValue<string>() == "run_state_changed");
        Assert.Equal("MENTOR_MATCHED", third["state"]!.GetValue<string>());
        Assert.Equal(1, third["match_offer"]!.GetValue<int>());
        Assert.NotEqual(second["run"]!["run_id"]!.GetValue<string>(), third["run"]!["run_id"]!.GetValue<string>());
    }

    /// <summary>
    /// Audit 2026-10-20, D1-3. The desktop shows the current run's elapsed time as its time in the duty and
    /// holds it against the duty's average, which runs from entry to end. It used to count from the
    /// popup. Now it is absent until the run enters the duty and counts from the entry.
    /// </summary>
    [Fact]
    public void TheCurrentRunsElapsedTimeIsItsTimeInTheDuty()
    {
        using var fixture = new TestDatabase();
        var pipeline = NewPipeline(fixture, selection: MatchSourceSelection(fromQueue: false));
        pipeline.OnCaptureStarted(SessionId);

        pipeline.Accept(PopMessage(10_000));
        var matched = pipeline.GetCurrentRun();
        Assert.Equal(RunState.MentorMatched, matched.State);
        Assert.Null(matched.ElapsedMs);

        pipeline.Accept(ZoneMessage(80_000));
        var entered = pipeline.GetCurrentRun();
        Assert.Equal(RunState.EnteredDuty, entered.State);
        Assert.InRange(entered.ElapsedMs!.Value, 0, 10_000);
    }

    [Fact]
    public async Task AnUnobservedCancellationThenTeleportLeavesNoHistoryOrCurrentRun()
    {
        using var fixture = new TestDatabase();
        var bus = new LiveEventBus(fixture.Clock);
        var pipeline = NewPipeline(fixture, bus, MatchSourceSelection(fromQueue: true));
        using var live = bus.Subscribe(Guid.NewGuid().ToString("D"));
        pipeline.OnCaptureStarted(SessionId);
        pipeline.Accept(PopMessage(10_000) with { Direction = MessageDirection.Outbound });
        // This profile has no cancellation opcode or duty flag, so only the ordinary zone
        // change after the user cancels is observable.
        pipeline.Accept(ZoneMessage(15_000, 5000));

        var current = pipeline.GetCurrentRun();
        Assert.Equal(RunState.Idle, current.State);
        Assert.Null(current.Run);
        Assert.Empty(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Empty(await live.DrainAsync());

        pipeline.Accept(PopMessage(30_000) with { Direction = MessageDirection.Outbound });
        pipeline.Accept(KnownDutyZoneMessage(35_000));
        var entered = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Equal(Start.AddSeconds(30), entered.MatchedAtUtc);
        Assert.Equal(Start.AddSeconds(35), entered.EnteredAtUtc);
        Assert.Equal(1039, entered.TerritoryId);
        Assert.Equal(entered.RunId, pipeline.GetCurrentRun().Run!.RunId);
        var events = await live.DrainAsync();
        Assert.Single(events, item => item["kind"]!.GetValue<string>() == "run_created");
        Assert.DoesNotContain(events, item => item["state"]?.GetValue<string>() == "MENTOR_MATCHED");

        pipeline.Accept(Message(61443, 95_000, new byte[] { 1, 0, 0, 0 }));
        var finished = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Equal(RunResult.Completed, finished.Result);
        Assert.Equal(60_000, finished.DurationMs);
    }

    private static ProfileSelection MatchSourceSelection(bool fromQueue)
    {
        var original = SyntheticProfile.Select();
        var profile = original.Profile! with
        {
            MatchWindow = fromQueue ? TimeSpan.FromHours(1) : original.Profile!.MatchWindow,
            Messages = original.Profile!.Messages.Select(message => message.Name switch
            {
                "CONTENT_FINDER_POP" => message with
                {
                    Direction = fromQueue ? PacketDirection.ClientToServer : PacketDirection.ServerToClient,
                },
                "ZONE_INITIALIZATION" when fromQueue => message with
                {
                    Fields = message.Fields.Where(field => field.Name != "is_duty_instance").ToArray(),
                },
                _ => message,
            }).ToArray(),
        };
        return original with
        {
            Region = Region.Cn,
            Profile = profile,
            Binding = original.Binding with { MatchFromQueue = profile.MatchFromQueue },
        };
    }

    private static DecodedMessage KnownDutyZoneMessage(long monoMs)
    {
        var zone = ZoneMessage(monoMs);
        var payload = zone.Payload.ToArray();
        BinaryPrimitives.WriteUInt32LittleEndian(payload, 1039);
        return zone with { Payload = payload };
    }

    /// <summary>
    /// One pop straight after another publishes exactly one <c>run_finished</c> for the run
    /// that was displaced and exactly one <c>run_created</c> for the one that replaced it.
    ///
    /// The observable state machine cannot show this case: RestartOn writes the terminal state
    /// and clears it inside a single step (review finding L-14).
    /// </summary>
    [Fact]
    public async Task APopThatDisplacesARunPublishesOneRunFinishedAndOneRunCreated()
    {
        using var fixture = new TestDatabase();
        var bus = new LiveEventBus(fixture.Clock);
        var pipeline = NewPipeline(fixture, bus);
        using var subscription = bus.Subscribe(Guid.NewGuid().ToString("D"));

        pipeline.OnCaptureStarted(SessionId);
        pipeline.Accept(PopMessage(0));
        pipeline.Accept(ZoneMessage(5_000));
        pipeline.Accept(PopMessage(600_000));

        var events = await subscription.DrainAsync();
        var kinds = events.Select(payload => payload["kind"]!.GetValue<string>()).ToArray();

        Assert.Equal(1, kinds.Count(kind => kind == "run_finished"));
        Assert.Equal(2, kinds.Count(kind => kind == "run_created"));

        var runs = new RunRepository(fixture.Database).Query(null, null, 1, 50).Items;
        Assert.Equal(2, runs.Count);

        var finished = events.Single(payload => payload["kind"]!.GetValue<string>() == "run_finished");
        Assert.NotNull(finished["run"]);
        Assert.NotNull(finished["state"]);
    }

    /// <summary>
    /// A lost game connection inside a duty ends the run as DISCONNECTED, driven through the
    /// bridge the capture layer actually calls rather than by poking the processor.
    ///
    /// Calling <c>SemanticEventProcessor.OnConnectionLost</c> directly only proves the
    /// processor reacts; it leaves the terminal state without a producer on the live path
    /// (review finding H-6).
    /// </summary>
    [Fact]
    public void AConnectionLostReportedToTheBridgeEndsTheRunAsDisconnected()
    {
        using var fixture = new TestDatabase();
        var bus = new LiveEventBus(fixture.Clock);
        var pipeline = NewPipeline(fixture, bus);

        pipeline.OnCaptureStarted(SessionId);
        pipeline.Accept(PopMessage(10_000));
        pipeline.Accept(ZoneMessage(15_000));

        // Reported by capture session id, exactly as CaptureController reports it.
        fixture.Clock.UtcNow = Start.AddMilliseconds(70_000);
        pipeline.OnConnectionLost(SessionId);

        var run = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Equal(RunResult.Disconnected, run.Result);
        Assert.NotEqual(RunResult.LeftOrAbandoned, run.Result);
        Assert.Equal(RunState.Disconnected, pipeline.RunState);
    }

    /// <summary>A report naming another capture session changes nothing.</summary>
    [Fact]
    public void AConnectionLostFromAnotherSessionIsIgnored()
    {
        using var fixture = new TestDatabase();
        var pipeline = NewPipeline(fixture);

        pipeline.OnCaptureStarted(SessionId);
        pipeline.Accept(PopMessage(10_000));
        pipeline.Accept(ZoneMessage(15_000));

        pipeline.OnConnectionLost("40000000-0000-4000-8000-000000000009");

        var run = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Null(run.EndedAtUtc);
    }

    /// <summary>
    /// The read path collapses a terminal state to IDLE and must publish that collapse.
    /// Collapsing silently leaves a client that polls between the terminal state and the next
    /// declared message without <c>run_state_changed(IDLE)</c>: by the time a message arrives,
    /// the before-state the publication compares against is already IDLE (findings L-9, R-9).
    /// </summary>
    [Fact]
    public async Task ReadingAFinishedRunPublishesTheCollapseToIdleExactlyOnce()
    {
        using var fixture = new TestDatabase();
        var bus = new LiveEventBus(fixture.Clock);
        var pipeline = NewPipeline(fixture, bus);

        pipeline.OnCaptureStarted(SessionId);
        pipeline.Accept(PopMessage(10_000));
        pipeline.Accept(ZoneMessage(15_000));
        pipeline.OnConnectionLost(SessionId);
        Assert.Equal(RunState.Disconnected, pipeline.RunState);

        using var subscription = bus.Subscribe(Guid.NewGuid().ToString("D"));

        // Two polls, exactly as a Desktop that refreshes on a timer makes.
        Assert.Equal(RunState.Idle, pipeline.GetCurrentRun().State);
        Assert.Equal(RunState.Idle, pipeline.GetCurrentRun().State);

        var idle = (await subscription.DrainAsync())
            .Where(payload => payload["kind"]!.GetValue<string>() == "run_state_changed")
            .Where(payload => payload["state"]!.GetValue<string>() == "IDLE")
            .ToArray();

        Assert.Single(idle);
    }

    /// <summary>
    /// Audit 2026-10-03 ODp-2, CS3a-X1. A direction of the connection that carried the match, given up
    /// by the capture after a gap it could not fill, delivers nothing more, so the match in flight can
    /// no longer be followed to its end - the same loss as a queue overflow (docs/state-machine.md 3.3
    /// rule 3). It used to reach calibration only: the run sat in MENTOR_MATCHED until the game closed
    /// and was then written off as a confident cancellation nobody was asked to check.
    /// </summary>
    [Fact]
    public void ADamagedGameDirectionClosesAMatchedRunPendingReview()
    {
        using var fixture = new TestDatabase();
        var pipeline = NewPipeline(fixture);
        pipeline.OnCaptureStarted(SessionId);
        pipeline.OnCaptureHealth(Health());
        pipeline.Accept(PopMessage(10_000));
        Assert.Equal(RunState.MentorMatched, pipeline.RunState);

        pipeline.OnCaptureHealth(Health(damagedDirections: 1));
        pipeline.OnDirectionDamaged(SessionId, "synthetic-connection", MessageDirection.Inbound);

        var run = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Equal(RunResult.CancelledBeforeEntry, run.Result);
        Assert.Equal(DetectionConfidence.Low, run.DetectionConfidence);
        Assert.True(run.PendingReview);
        Assert.Null(run.EnteredAtUtc);

        // The session-wide count is calibration's reading, not another loss: the next match stands.
        pipeline.Accept(PopMessage(400_000));
        pipeline.OnCaptureHealth(Health(damagedDirections: 1));
        Assert.Equal(RunState.MentorMatched, pipeline.RunState);
        pipeline.OnCaptureStopped(SessionId, CaptureEndReason.UserStop);
    }

    /// <summary>
    /// Audit 2026-10-03, CS3a-X1. The client keeps several connections open, and only the one the
    /// profile's messages arrive on carries the run. A direction given up on another one - the chat
    /// server's, say - loses nothing the run is followed by: the match stands and the duty is
    /// entered. The session-wide count rose all the same, and it ends no run.
    /// </summary>
    [Fact]
    public void ADamagedDirectionOfAConnectionThatCarriedNoProfileMessageLeavesTheRunAlone()
    {
        using var fixture = new TestDatabase();
        var pipeline = NewPipeline(fixture);
        pipeline.OnCaptureStarted(SessionId);
        pipeline.OnCaptureHealth(Health());
        pipeline.Accept(PopMessage(10_000));

        pipeline.OnCaptureHealth(Health(damagedDirections: 1));
        pipeline.OnDirectionDamaged(SessionId, "chat-connection", MessageDirection.Inbound);
        Assert.Equal(RunState.MentorMatched, pipeline.RunState);

        pipeline.Accept(ZoneMessage(15_000));
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        pipeline.OnCaptureStopped(SessionId, CaptureEndReason.UserStop);
        var run = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.NotNull(run.EnteredAtUtc);
    }

    /// <summary>A marker for another capture session changes nothing in this one.</summary>
    [Fact]
    public void ADamagedDirectionOfAnotherSessionIsIgnored()
    {
        using var fixture = new TestDatabase();
        var pipeline = NewPipeline(fixture);
        pipeline.OnCaptureStarted(SessionId);
        pipeline.Accept(PopMessage(10_000));

        pipeline.OnDirectionDamaged(Guid.NewGuid().ToString("D"), "synthetic-connection", MessageDirection.Inbound);

        Assert.Equal(RunState.MentorMatched, pipeline.RunState);
        pipeline.OnCaptureStopped(SessionId, CaptureEndReason.UserStop);
    }

    /// <summary>
    /// Inside a duty the damage ends the run when it is noticed, as INTERRUPTED at LOW, rather than
    /// hours later when the game closes with a duration stretched to whatever the other connections
    /// were still delivering.
    /// </summary>
    [Fact]
    public void ADamagedGameDirectionInterruptsADutyWhenItIsNoticed()
    {
        using var fixture = new TestDatabase();
        var pipeline = NewPipeline(fixture);
        pipeline.OnCaptureStarted(SessionId);
        pipeline.Accept(PopMessage(10_000));
        pipeline.Accept(ZoneMessage(15_000));
        pipeline.Accept(JobMessage(20_000));
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);

        pipeline.OnDirectionDamaged(SessionId, "synthetic-connection", MessageDirection.Inbound);
        pipeline.Accept(JobMessage(3_600_000));
        pipeline.OnCaptureStopped(SessionId, CaptureEndReason.ProcessExit);

        var run = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Equal(RunResult.Interrupted, run.Result);
        Assert.Equal(DetectionConfidence.Low, run.DetectionConfidence);
        Assert.Equal(5_000, run.DurationMs);
    }

    /// <summary>
    /// Audit 2026-10-03, V2-1. Damage is judged by direction, not only by connection. The match, the
    /// entry and the result all arrive on the zone connection's inbound direction; its outbound
    /// direction delivered nothing this profile parses. Giving that one up - Npcap missed a single
    /// client segment - loses nothing the duty is followed by, so the duty stands and the result that
    /// still arrives on the intact inbound direction completes it. It used to close the run as
    /// INTERRUPTED at LOW, and the result was then ignored.
    /// </summary>
    [Fact]
    public void AGivenUpOutboundDirectionOfTheZoneConnectionLeavesTheDutyToItsResult()
    {
        using var fixture = new TestDatabase();
        var pipeline = NewPipeline(fixture);
        pipeline.OnCaptureStarted(SessionId);
        pipeline.Accept(PopMessage(10_000));
        pipeline.OnDirectionDamaged(SessionId, "synthetic-connection", MessageDirection.Outbound);
        Assert.Equal(RunState.MentorMatched, pipeline.RunState);

        pipeline.Accept(ZoneMessage(15_000));
        pipeline.OnDirectionDamaged(SessionId, "synthetic-connection", MessageDirection.Outbound);
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);

        pipeline.Accept(Message(61443, 75_000, new byte[] { 1, 0, 0, 0 }));

        var run = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Equal(RunResult.Completed, run.Result);
        Assert.False(run.PendingReview);
        Assert.Equal(60_000, run.DurationMs);
    }

    /// <summary>
    /// On a profile that stands the player's request in for the match, the request travels outbound:
    /// that direction did carry a message the profile parses, so giving it up is a gap and the
    /// parked request is let go, exactly as a queue overflow lets it go.
    /// </summary>
    [Fact]
    public void AGivenUpOutboundDirectionThatCarriedTheQueueRequestStillCountsAsAGap()
    {
        using var fixture = new TestDatabase();
        var pipeline = NewPipeline(fixture, selection: MatchSourceSelection(fromQueue: true));
        pipeline.OnCaptureStarted(SessionId);
        pipeline.Accept(PopMessage(10_000) with { Direction = MessageDirection.Outbound });

        pipeline.OnDirectionDamaged(SessionId, "synthetic-connection", MessageDirection.Outbound);
        pipeline.Accept(KnownDutyZoneMessage(15_000));

        Assert.Equal(RunState.Idle, pipeline.RunState);
        Assert.Empty(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
    }

    /// <summary>
    /// The adapter's drop counter covers every program's traffic on the address. A drop that hit a
    /// stream the game decodes leaves a gap that stream cannot fill and is reported as a damaged
    /// direction; on its own the counter says nothing about the run.
    /// </summary>
    [Fact]
    public void AnAdapterDropOnItsOwnLeavesTheRunAlone()
    {
        using var fixture = new TestDatabase();
        var pipeline = NewPipeline(fixture);
        pipeline.OnCaptureStarted(SessionId);
        pipeline.Accept(PopMessage(10_000));

        pipeline.OnCaptureHealth(Health() with { AdapterDropped = 40 });

        Assert.Equal(RunState.MentorMatched, pipeline.RunState);
        pipeline.OnCaptureStopped(SessionId, CaptureEndReason.UserStop);
    }

    /// <summary>
    /// A capture stopped by an error stopped watching while the player could still enter the duty:
    /// a run that had not entered yet is cancelled at LOW and waits for the player, like a lost
    /// connection. A stop the player asked for stays the confident cancellation it always was.
    /// </summary>
    [Theory]
    [InlineData(CaptureEndReason.Error, true)]
    [InlineData(CaptureEndReason.UserStop, false)]
    public void ACaptureStoppedByAnErrorWhileMatchedEndsPendingReview(CaptureEndReason reason, bool pending)
    {
        using var fixture = new TestDatabase();
        var pipeline = NewPipeline(fixture);
        pipeline.OnCaptureStarted(SessionId);
        pipeline.Accept(PopMessage(10_000));

        pipeline.OnCaptureStopped(SessionId, reason);

        var run = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Equal(RunResult.CancelledBeforeEntry, run.Result);
        Assert.Equal(DetectionConfidence.Low, run.DetectionConfidence);
        Assert.Equal(pending, run.PendingReview);
    }

    private static Protocol.Calibration.CaptureSessionHealth Health(long damagedDirections = 0) =>
        new(SessionId, Capture.CaptureSilentReason.None, 0, 0, DamagedGameDirections: damagedDirections);

    private static DecodedMessage JobMessage(long monoMs) =>
        Message(61444, monoMs, new byte[] { 19, 0, 0, 0 });

    // -------------------------------------------------- the job across a retried client ----

    [Theory]
    [InlineData(111, 0, 0, true)]
    [InlineData(222, 0, 0, false)]
    [InlineData(111, 0, 1, false)]
    [InlineData(111, null, null, false)]
    [InlineData(111, null, 0, false)]
    [InlineData(111, 0, null, false)]
    public void ARecordedRunInheritsTheJobOnlyWhenRetryingTheSameClient(
        int nextPid, int? firstStartOffset, int? nextStartOffset, bool preservesJob)
    {
        using var db = new TestDatabase();
        var selection = SyntheticProfile.Select();
        var pipeline = new LiveProtocolPipeline(
            db.Database, db.Clock, new LiveEventBus(db.Clock), _ => selection);
        var first = db.OpenCaptureSession(Region.Cn, null, ProfileStatus.Unverified);
        pipeline.Refresh(Game(db, 111, firstStartOffset));
        pipeline.OnCaptureStarted(first);
        pipeline.Accept(Message(db, first, 61444, 1, new byte[] { 19, 0, 0, 0 }));
        pipeline.OnCaptureStopped(first, CaptureEndReason.UserStop);

        // Job recognition is optional. Without that rule, an inherited job would otherwise
        // silently become the new client's job for every record it produces.
        selection = selection with
        {
            Profile = selection.Profile! with
            {
                Messages = selection.Profile!.Messages.Where(message => message.Name != "PLAYER_JOB").ToArray(),
            },
        };
        var second = db.OpenCaptureSession(Region.Cn, null, ProfileStatus.Unverified);
        pipeline.Refresh(Game(db, nextPid, nextStartOffset));
        pipeline.OnCaptureStarted(second);
        pipeline.Accept(Message(db, second, 61444, 1, new byte[] { 24, 0, 0, 0 }));
        CompleteRun(db, pipeline, second);
        pipeline.OnCaptureStopped(second, CaptureEndReason.UserStop);

        var run = Assert.Single(new RunRepository(db.Database).Query(null, null, 1, 50).Items);
        Assert.Equal(second, run.CaptureSessionId);
        Assert.Equal(RunResult.Completed, run.Result);
        Assert.Equal(preservesJob ? 19 : (int?)null, run.JobId);
        Assert.Equal(preservesJob ? Role.Tank : Role.Unknown, run.Role);
    }

    private static GameProcessDetection Game(TestDatabase db, int pid, int? startOffset) => new(
        true, pid, "ffxiv_dx11", startOffset is { } offset ? db.Clock.UtcNow.AddSeconds(offset) : null,
        Region.Cn, "synthetic", 2, null, Array.Empty<UserText>());

    private static DecodedMessage Message(TestDatabase db, string session, ushort opcode, long milliseconds, byte[] payload) =>
        new(session, MessageDirection.Inbound, db.Clock.UtcNow.AddMilliseconds(milliseconds),
            TimeSpan.FromMilliseconds(milliseconds), milliseconds, 61440, opcode, payload, "synthetic");

    private static void CompleteRun(TestDatabase db, LiveProtocolPipeline pipeline, string session)
    {
        var pop = new byte[8];
        BinaryPrimitives.WriteUInt16LittleEndian(pop, 42);
        BinaryPrimitives.WriteUInt32LittleEndian(pop.AsSpan(4), 900_001);
        pipeline.Accept(Message(db, session, 61441, 1_000, pop));
        var zone = new byte[16];
        BinaryPrimitives.WriteUInt32LittleEndian(zone, 800_001);
        BinaryPrimitives.WriteUInt32LittleEndian(zone.AsSpan(4), 900_001);
        BinaryPrimitives.WriteUInt32LittleEndian(zone.AsSpan(8), 1);
        zone[12] = 1;
        pipeline.Accept(Message(db, session, 61442, 2_000, zone));
        pipeline.Accept(Message(db, session, 61443, 3_000, new byte[] { 1, 0, 0, 0 }));
    }

    // ----------------------------------------- automatic changes within one millisecond ----
    // How capture stores an automatically recorded run: automatic changes that all fall in one millisecond still
    // each publish the updated row and the statistics, an unchanged duplicate publishes nothing, and the stored
    // row stays at revision 1.

    [Fact]
    public async Task AutomaticChangesInOneMillisecondStillPublishUpdatedRowsAndStatistics()
    {
        using var db = new TestDatabase();
        _ = db.Settings();
        var sessionId = db.OpenCaptureSession(Region.Cn, null, ProfileStatus.Unverified);
        var selection = SyntheticProfile.Select();
        var bus = new LiveEventBus(db.Clock);
        var pipeline = new LiveProtocolPipeline(db.Database, db.Clock, bus, _ => selection);
        pipeline.OnCaptureStarted(sessionId);
        var pop = new byte[8];
        BinaryPrimitives.WriteUInt16LittleEndian(pop, 42);
        BinaryPrimitives.WriteUInt32LittleEndian(pop.AsSpan(4), 900_001);
        var zone = new byte[16];
        BinaryPrimitives.WriteUInt32LittleEndian(zone, 800_001);
        BinaryPrimitives.WriteUInt32LittleEndian(zone.AsSpan(4), 900_001);
        zone[12] = 1;
        DecodedMessage Message(ushort opcode, long epoch, byte[] payload) => new(
            sessionId, MessageDirection.Inbound, db.Clock.UtcNow, TimeSpan.FromMilliseconds(epoch),
            epoch, 61440, opcode, payload, "review-connection");
        pipeline.Accept(Message(61441, 0, pop));
        pipeline.Accept(Message(61442, 1, zone));
        var job = Message(61444, 2, new byte[] { 19, 0, 0, 0 });
        pipeline.Accept(job);
        pipeline.Accept(job); // An unchanged duplicate must not emit another row update.
        pipeline.Accept(Message(61443, 3, new byte[] { 1, 0, 0, 0 }));

        using var subscription = bus.Subscribe(Guid.NewGuid().ToString("D"));
        var kinds = new List<string?>();
        while (await subscription.ReadAsync(TimeSpan.FromMilliseconds(10), CancellationToken.None) is { } row)
            kinds.Add(row["kind"]?.GetValue<string>());

        Assert.Equal(3, kinds.Count(kind => kind == "run_updated"));
        Assert.Equal(4, kinds.Count(kind => kind == "stats_invalidated"));
        Assert.Equal(1, kinds.Count(kind => kind == "run_finished"));
        var stored = Assert.Single(new RunRepository(db.Database).Query(null, null, 1, 50).Items);
        Assert.Equal(1, stored.Revision);
        Assert.Equal(db.Clock.UtcNow, stored.UpdatedAtUtc);
        Assert.Equal(RunResult.Completed, stored.Result);
    }
}
