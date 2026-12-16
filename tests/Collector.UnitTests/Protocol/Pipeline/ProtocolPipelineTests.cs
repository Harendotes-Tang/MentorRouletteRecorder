using System.Buffers.Binary;
using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Mutations;
using MentorRecorder.Collector.Domain.StateMachine;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Pipeline;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Reference;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Covers the pipeline shared by replay and live capture directly rather than through a fixture:
/// semantic events in, rows out, and the two lifecycle callbacks producing exactly the terminal
/// states docs/state-machine.md prescribes.
///
/// The live bridge over this processor is covered in <see cref="LivePipelineRunTests"/>, and its CN clear signal in
/// <see cref="LivePipelineDutyClearTests"/>.
/// </summary>
public sealed class ProtocolPipelineTests
{
    [Theory]
    [InlineData(false, false)]
    [InlineData(true, false)]
    [InlineData(false, true)]
    public void PermanentlyDeletedActiveRunConsumesLateMessagesWithoutStorageFaultOrRecreation(bool completedBeforePurge, bool automaticExpiry)
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out var machine);
        processor.Accept(Pop(0));
        processor.Accept(Zone(1000));
        var runId = machine.CurrentRunId!;
        if (completedBeforePurge)
        {
            processor.Accept(Result(2000, victory: true));
        }

        var mutations = fixture.Mutations();
        var deleted = mutations.SoftDeleteRun(new RunReasonCommand(Guid.NewGuid().ToString("D"), runId, 1, "不保留当前记录")).Run!;
        if (automaticExpiry)
        {
            fixture.Clock.UtcNow += TimeSpan.FromDays(31);
            using var retention = new Storage.Mutations.HistoryRetentionService(fixture.Database, fixture.Clock);
            Assert.Equal(1, retention.CheckExpired(force: true));
        }
        else
        {
            mutations.BatchMutateRuns(new BatchMutateRunsCommand(Guid.NewGuid().ToString("D"), "purge",
                new[] { new BatchRunTarget(runId, deleted.Revision) }, "永久删除"));
        }

        processor.Accept(Job(3000));
        processor.Accept(Result(4000, victory: true));
        processor.Accept(Pop(5000));
        processor.Accept(Zone(6000));
        processor.Accept(Result(7000, victory: true));
        Assert.Null(processor.LastStorageError);
        Assert.Null(new RunRepository(fixture.Database).Get(runId));
        var next = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.NotEqual(runId, next.RunId);
        Assert.Equal(RunResult.Completed, next.Result);
        using var trail = fixture.Database.CreateCommand();
        trail.CommandText = "SELECT COUNT(*) FROM run_events WHERE run_id=$id;";
        trail.Parameters.AddWithValue("$id", runId);
        Assert.Equal(0L, trail.ExecuteScalar());
    }

    private const string SessionId = "30000000-0000-4000-8000-000000000001";
    private const int MentorRoulette = 42;

    private static readonly DateTimeOffset Start = new(2026, 9, 4, 4, 0, 0, TimeSpan.Zero);

    [Theory]
    [InlineData(2, 1037, "地下灵殿塔姆·塔拉墓园", "四人迷宫")]
    [InlineData(2, null, "地下灵殿塔姆·塔拉墓园", "四人迷宫")]
    [InlineData(42, 214, "完成集团战训练！", "行会令")]
    [InlineData(7_000_001, null, null, null)]
    public void RepeatedPopChangingDutyRefreshesTheStoredIdentity(
        int contentId, int? territoryId, string? dutyName, string? dutyCategory)
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out _);
        Feed(fixture, processor,
            Pop(0) with { ContentId = 4 },
            Pop(10_000) with { ContentId = contentId },
            Zone(20_000) with { ContentId = contentId, TerritoryId = territoryId });

        var run = Assert.Single(Runs(fixture, processor));
        Assert.Equal(contentId, run.ContentId);
        Assert.Equal(territoryId ?? (contentId == 2 ? 1037 : null), run.TerritoryId);
        Assert.Equal(dutyName, run.DutyName);
        Assert.Equal(dutyCategory, run.DutyCategory);
        Assert.Equal(DutySource.ContentId, run.DutySource);
        Assert.NotNull(run.EnteredAtUtc);
    }

    [Fact]
    public void RepeatedPopChangingDutyPreservesManualIdentityCorrection()
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out _);
        Feed(fixture, processor, Pop(0) with { ContentId = 4 });
        CorrectTheDuty(fixture, Assert.Single(Runs(fixture, processor)));
        var corrected = Assert.Single(Runs(fixture, processor));

        Feed(fixture, processor,
            Pop(10_000) with { ContentId = 2 },
            Zone(20_000) with { ContentId = 2, TerritoryId = 1037 });

        var run = Assert.Single(Runs(fixture, processor));
        Assert.Equal(corrected.ContentId, run.ContentId);
        Assert.Equal(corrected.TerritoryId, run.TerritoryId);
        Assert.Equal(corrected.DutyName, run.DutyName);
        Assert.Equal(corrected.DutyCategory, run.DutyCategory);
        Assert.Equal(corrected.DutySource, run.DutySource);
        Assert.NotNull(run.EnteredAtUtc);
    }

    [Fact]
    public void SemanticEventsBecomeACompletedRun()
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out _);

        Feed(fixture, processor,
            Pop(0),
            Zone(5_000),
            Job(6_000),
            Result(125_000, victory: true));

        var run = Assert.Single(Runs(fixture, processor));
        Assert.Equal(RunResult.Completed, run.Result);
        Assert.Equal(120_000, run.DurationMs);
        Assert.Equal(19, run.JobId);
        Assert.Equal(900_001, run.ContentId);
        Assert.Equal(RunSource.AutoNetwork, run.Source);
        Assert.Equal(4, processor.EventsAppended);
        Assert.Equal(1, processor.RevisionsAppended);
    }

    [Fact]
    public void CaptureStoppedInsideADutyProducesInterrupted()
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out _);
        Feed(fixture, processor, Pop(0), Zone(5_000));

        processor.OnCaptureStopped(gameExited: false, Start.AddMilliseconds(60_000), TimeSpan.FromSeconds(60));

        var run = Assert.Single(Runs(fixture, processor));
        Assert.Equal(RunResult.Interrupted, run.Result);
        Assert.Equal(DetectionConfidence.Low, run.DetectionConfidence);
        Assert.Equal(RunState.Interrupted, processor.Machine.State);
        Assert.NotNull(run.EnteredAtUtc);
    }

    [Fact]
    public void ConnectionLostInsideADutyProducesDisconnectedAndNeverLeftOrAbandoned()
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out _);
        Feed(fixture, processor, Pop(0), Zone(5_000));

        processor.OnConnectionLost(Start.AddMilliseconds(70_000), TimeSpan.FromSeconds(70));

        var run = Assert.Single(Runs(fixture, processor));
        Assert.Equal(RunResult.Disconnected, run.Result);
        Assert.NotEqual(RunResult.LeftOrAbandoned, run.Result);
        Assert.Equal(RunState.Disconnected, processor.Machine.State);
    }

    [Fact]
    public void CaptureStoppedBeforeEnteringProducesCancelledAndNoAttempt()
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out _);
        Feed(fixture, processor, Pop(0));

        processor.OnCaptureStopped(gameExited: true, Start.AddMilliseconds(20_000), TimeSpan.FromSeconds(20));

        var run = Assert.Single(Runs(fixture, processor));
        Assert.Equal(RunResult.CancelledBeforeEntry, run.Result);
        Assert.Null(run.EnteredAtUtc);
    }

    [Fact]
    public void DroppedEventsCloseTheRunAsInterrupted()
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out _);
        Feed(fixture, processor, Pop(0), Zone(5_000));

        processor.OnEventsDropped(17, Start.AddMilliseconds(30_000), TimeSpan.FromSeconds(30));

        var run = Assert.Single(Runs(fixture, processor));
        Assert.Equal(RunResult.Interrupted, run.Result);
        Assert.Equal(DetectionConfidence.Low, run.DetectionConfidence);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void DroppedEventsBeforeEntryCloseTheMatchAndRequireFreshEvidence(bool fromQueue)
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out var machine, fromQueue);
        Feed(fixture, processor, BarePop(0));
        if (fromQueue)
        {
            Feed(fixture, processor, new MatchAnnounced
            {
                Key = Key("MATCH_ANNOUNCED", 1_000),
                ObservedAtUtc = Start.AddSeconds(1),
                Mono = TimeSpan.FromSeconds(1),
            });
        }
        Assert.Equal(RunState.MentorMatched, machine.State);
        processor.OnEventsDropped(2, Start.AddSeconds(12), TimeSpan.FromSeconds(12));

        var cancelled = Assert.Single(Runs(fixture, processor));
        Assert.Equal(RunState.CancelledBeforeEntry, machine.State);
        Assert.Equal(RunResult.CancelledBeforeEntry, cancelled.Result);
        Assert.Equal(DetectionConfidence.Low, cancelled.DetectionConfidence);
        Assert.True(cancelled.PendingReview);
        Assert.Null(cancelled.EnteredAtUtc);

        // A zone shortly after the gap and another past the announcement window must not
        // reuse either the old match or the longer-lived queue behind an announcement.
        Feed(fixture, processor,
            Zone(20_000) with { IsDutyInstance = true }, Result(30_000, true),
            BareZone(150_000), Zone(160_000) with { IsDutyInstance = true });
        Assert.Single(Runs(fixture, processor));
        Assert.Equal(RunResult.CancelledBeforeEntry, Runs(fixture, processor)[0].Result);

        Feed(fixture, processor, BarePop(180_000),
            Zone(185_000) with { IsDutyInstance = true }, Result(190_000, true));
        Assert.Equal(2, Runs(fixture, processor).Count);
        Assert.Single(Runs(fixture, processor), run => run.Result == RunResult.Completed);
    }

    /// <summary>
    /// Every game connection closing while matched is the same loss as a sequence gap: the
    /// server-side match does not survive it, so the record closes without an entry and the
    /// zone the player lands in after relogging is not this match's duty.
    /// </summary>
    [Fact]
    public void ConnectionLostBeforeEntryClosesTheMatchAndRequiresFreshEvidence()
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out var machine);
        Feed(fixture, processor, BarePop(0));
        Assert.Equal(RunState.MentorMatched, machine.State);

        processor.OnConnectionLost(Start.AddSeconds(12), TimeSpan.FromSeconds(12));

        var cancelled = Assert.Single(Runs(fixture, processor));
        Assert.Equal(RunState.CancelledBeforeEntry, machine.State);
        Assert.Equal(RunResult.CancelledBeforeEntry, cancelled.Result);
        Assert.Equal(DetectionConfidence.Low, cancelled.DetectionConfidence);
        Assert.True(cancelled.PendingReview);
        Assert.Null(cancelled.EnteredAtUtc);

        Feed(fixture, processor, Zone(20_000) with { IsDutyInstance = true }, Result(30_000, true));
        Assert.Single(Runs(fixture, processor));
        Assert.Equal(RunResult.CancelledBeforeEntry, Runs(fixture, processor)[0].Result);
    }

    [Fact]
    public void LifecycleCallbacksAreDistinctObservationsAndBothGetRecorded()
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out _);
        Feed(fixture, processor, Pop(0), Zone(5_000), Result(60_000, victory: true));

        processor.OnConnectionLost(Start.AddMilliseconds(70_000), TimeSpan.FromSeconds(70));
        processor.OnConnectionLost(Start.AddMilliseconds(80_000), TimeSpan.FromSeconds(80));

        // The run had already completed, so neither drop may revive or reopen it.
        var run = Assert.Single(Runs(fixture, processor));
        Assert.Equal(RunResult.Completed, run.Result);
    }

    /// <summary>
    /// The CN shape: a pop that names no content, an entry marker that names nothing at all,
    /// and a territory announcement just before it. The stored run must still carry a duty
    /// name (docs/state-machine.md 3.11).
    /// </summary>
    [Fact]
    public void ATerritoryAnnouncementNamesTheDutyOfARunThatEnteredBlind()
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out _);

        Feed(fixture, processor, Job(0), BarePop(10_000), Territory(19_950, 1036), BareZone(20_000));

        var run = Assert.Single(Runs(fixture, processor));
        Assert.Equal(1036, run.TerritoryId);
        Assert.Equal("天然要害沙斯塔夏溶洞", run.DutyName);
        Assert.Equal("四人迷宫", run.DutyCategory);
        Assert.Equal(19, run.JobId);
        Assert.Equal("骑士", run.JobName);

        // The name is a local display mapping; the content id behind it is not an observation
        // and must not reach the column duty statistics aggregate on (review finding M-5).
        // DutySource records how the duty was established.
        Assert.Null(run.ContentId);
        Assert.Equal(DutySource.Territory, run.DutySource);
    }

    /// <summary>
    /// Twenty-one CN territories host more than one duty. The record still gets a name, taken
    /// from the lowest content id on that territory, and confidence is not raised by it.
    /// </summary>
    [Fact]
    public void ATerritorySharedBySeveralDutiesResolvesToTheLowestContentId()
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out _);

        Feed(fixture, processor, BarePop(10_000), BareZone(20_000), Territory(21_000, 792));

        var run = Assert.Single(Runs(fixture, processor));
        Assert.Equal(792, run.TerritoryId);
        Assert.Null(run.ContentId);
        Assert.Equal("虚景跳跳乐大挑战", run.DutyName);
        Assert.Equal(DutySource.Territory, run.DutySource);
    }

    [Fact]
    public void ATerritoryTheReferenceFileDoesNotKnowLeavesTheIdAndNoName()
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out _);

        Feed(fixture, processor, BarePop(10_000), Territory(19_950, 7_000_001), BareZone(20_000));

        var run = Assert.Single(Runs(fixture, processor));
        Assert.Equal(7_000_001, run.TerritoryId);
        Assert.Null(run.ContentId);
        Assert.Null(run.DutyName);
    }

    /// <summary>
    /// A user who has already named this duty outranks every automatic inference. The
    /// territory arrives after the correction and must not rewrite any of the duty fields
    /// the correction owns.
    /// </summary>
    [Fact]
    public void AManuallyCorrectedRunKeepsItsDutyFields()
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out _);
        Feed(fixture, processor, BarePop(10_000), BareZone(20_000));
        var stored = Assert.Single(Runs(fixture, processor));
        CorrectTheDuty(fixture, stored);

        Feed(fixture, processor, Territory(21_000, 1036));

        var run = Assert.Single(Runs(fixture, processor));
        Assert.Equal("用户改过的副本", run.DutyName);
        Assert.Equal(12345, run.ContentId);
        Assert.Null(run.TerritoryId);
        Assert.Null(run.DutyCategory);
    }

    /// <summary>
    /// Records a user correction of the duty the way the mutation path does: the row is
    /// rewritten and a USER/CORRECT revision names the changed fields. The revision is what
    /// marks a field as user-owned; writing only the row would leave the automatic path free
    /// to overwrite it.
    /// </summary>
    /// <param name="fixture">Database under test.</param>
    /// <param name="stored">Run as the processor last wrote it.</param>
    private static void CorrectTheDuty(TestDatabase fixture, MentorRun stored)
    {
        var corrected = stored with
        {
            Revision = stored.Revision + 1,
            ManuallyCorrected = true,
            ContentId = 12345,
            DutyName = "用户改过的副本",
        };

        fixture.Database.RunInTransaction(transaction =>
        {
            new RunRepository(fixture.Database).Update(corrected, stored.Revision, transaction);
            new RunRevisionRepository(fixture.Database).Append(new RunRevision
            {
                RevisionId = SemanticEventProcessor.DeterministicId(stored.RunId + ":correction"),
                RunId = stored.RunId,
                Revision = corrected.Revision,
                ChangedAtUtc = Start.AddMilliseconds(20_500),
                ChangeKind = ChangeKind.Correct,
                Actor = RevisionActor.User,
                Reason = "手动填的副本名",
                Changes = new[]
                {
                    new RunFieldChange(RunFields.ContentId, stored.ContentId, corrected.ContentId),
                    new RunFieldChange(RunFields.DutyName, stored.DutyName, corrected.DutyName),
                },
            }, transaction);
        });
    }

    [Fact]
    public void AFailClosedProfileWritesNothingAndOnlyCountsRefusals()
    {
        using var fixture = new TestDatabase();
        EnsureSession(fixture);
        var machine = new MentorRunStateMachine(ProfileBinding.FailClosed);
        var processor = new SemanticEventProcessor(
            fixture.Database,
            machine,
            new SemanticEventProcessorOptions(SessionId, Region.Cn, null, "failclosed"),
            fixture.Clock,
            JobCatalog.Default,
            DutyCatalog.Default);

        Feed(fixture, processor, Pop(0), Zone(5_000), Result(60_000, victory: true));

        Assert.Empty(processor.TouchedRunIds);
        Assert.Equal(0, processor.RunsCreated);
        Assert.Equal(3, machine.ParserErrorCount);
        Assert.Equal(3, new ParserErrorRepository(fixture.Database, fixture.Clock).Count());
    }

    [Fact]
    public void AcceptRollsBackMachineAndDedupState_WhenTheCommitFails()
    {
        using var fixture = new TestDatabase();
        var processor = new SemanticEventProcessor(
            fixture.Database,
            new MentorRunStateMachine(
                ProfileBinding.Synthetic("pipeline-test", MentorRoulette),
                StateMachineOptions.Default,
                () => "rollback-run"),
            new SemanticEventProcessorOptions(SessionId, Region.Cn, "pipeline-test", "rollback"),
            fixture.Clock,
            JobCatalog.Default,
            DutyCatalog.Default);

        processor.Accept(Pop(0));

        // The kind and the message both, so the capture fault text can say what went wrong.
        Assert.StartsWith("SqliteException: ", processor.LastStorageError);
        Assert.Equal(RunState.Idle, processor.Machine.State);
        Assert.Null(processor.Machine.CurrentRunId);
        Assert.Empty(processor.TouchedRunIds);
        Assert.Equal(0, processor.RunsCreated);
        Assert.Equal(0, processor.EventsAppended);
        Assert.Equal(0, processor.RevisionsAppended);

        EnsureSession(fixture);
        processor.Accept(Pop(0));

        var run = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Equal("rollback-run", run.RunId);
        Assert.Equal(RunState.MentorMatched, processor.Machine.State);
        Assert.Null(processor.LastStorageError);
    }

    /// <summary>
    /// A busy database is transient, and the event that hits it is usually the pop: dropping
    /// it means the whole run never exists. One short retry keeps the record.
    /// </summary>
    [Fact]
    public void ABusyCommitIsRetried_AndTheEventSurvives()
    {
        using var fixture = new TestDatabase();
        EnsureSession(fixture);
        var attempts = 0;
        var processor = NewProcessor(fixture, "busy-run", work =>
        {
            attempts++;
            if (attempts == 1)
            {
                throw new CollectorException(
                    ErrorCodes.DbBusy, "数据库正忙，请稍后用相同的请求编号重试。", retryable: true);
            }

            fixture.Database.RunInTransaction(work);
        });

        processor.Accept(Pop(0));

        Assert.Equal(2, attempts);
        Assert.Null(processor.LastStorageError);
        Assert.Equal(RunState.MentorMatched, processor.Machine.State);
        var run = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Equal("busy-run", run.RunId);
        Assert.Equal(1, processor.RunsCreated);
        Assert.Equal(1, processor.EventsAppended);
    }

    [Fact]
    public void APersistentlyBusyCommitIsGivenUpOn_AndTheErrorNamesItself()
    {
        using var fixture = new TestDatabase();
        EnsureSession(fixture);
        var attempts = 0;
        var processor = NewProcessor(fixture, "never-run", _ =>
        {
            attempts++;
            throw new CollectorException(
                ErrorCodes.DbBusy, "数据库正忙，请稍后用相同的请求编号重试。", retryable: true);
        });

        processor.Accept(Pop(0));

        Assert.Equal(3, attempts);
        var error = processor.LastStorageError ?? string.Empty;
        Assert.Contains(ErrorCodes.DbBusy, error, StringComparison.Ordinal);
        Assert.Contains("数据库正忙", error, StringComparison.Ordinal);
        Assert.Equal(RunState.Idle, processor.Machine.State);
        Assert.Empty(processor.TouchedRunIds);
    }

    [Fact]
    public void ProcessingTheSameEventsTwiceWritesNothingTheSecondTime()
    {
        using var fixture = new TestDatabase();
        var first = NewProcessor(fixture, out _);
        Feed(fixture, first, Pop(0), Zone(5_000), Result(60_000, victory: true));

        var second = NewProcessor(fixture, out _);
        Feed(fixture, second, Pop(0), Zone(5_000), Result(60_000, victory: true));

        Assert.Equal(0, second.RunsCreated);
        Assert.Equal(0, second.EventsAppended);
        Assert.Equal(1, second.AlreadyPersistedRuns);
        var run = Assert.Single(Runs(fixture, second));
        Assert.Equal(RunResult.Completed, run.Result);
    }

    /// <summary>
    /// One pop closes the run in flight and opens the next one, so the same observation
    /// belongs to two runs. <c>run_events.event_key</c> is globally unique, so the key must be
    /// run-scoped; an unscoped one drops the second run's opening event and empties its trail.
    /// </summary>
    [Fact]
    public void APopThatRestartsARun_KeepsTheOpeningEventOnBothRuns()
    {
        using var fixture = new TestDatabase();
        var processor = NewProcessor(fixture, out _);

        Feed(fixture, processor, Pop(0), Zone(5_000), Pop(600_000));

        var runs = Runs(fixture, processor);
        Assert.Equal(2, runs.Count);
        Assert.Equal(0, processor.EventsDeduped);

        var events = new RunEventRepository(fixture.Database);
        foreach (var run in runs)
        {
            Assert.Contains(events.ListForRun(run.RunId), item => item.EventType == "CONTENT_FINDER_POP");
        }

        // Scoping is a suffix, so the observation identity the wire reads from the key --
        // direction, opcode, payload digest -- is still the leading part of both rows.
        var keys = runs.SelectMany(run => events.ListForRun(run.RunId))
            .Where(item => item.EventType == "CONTENT_FINDER_POP")
            .Select(item => item.EventKey!)
            .ToArray();
        Assert.Equal(3, keys.Length);
        Assert.Equal(keys.Length, keys.Distinct(StringComparer.Ordinal).Count());
        Assert.All(keys, key => Assert.StartsWith(SessionId + "|ServerToClient|CONTENT_FINDER_POP|", key));
        Assert.All(keys, key => Assert.EndsWith("|run:" + RunIdOf(key, runs), key, StringComparison.Ordinal));

        // The restarting pop is one observation stored twice, so the two rows are the same
        // string up to the scope: nothing but the run may differ.
        var restarting = keys.Where(key => key.Contains("|run:", StringComparison.Ordinal))
            .Select(key => key[..key.LastIndexOf("|run:", StringComparison.Ordinal)])
            .GroupBy(prefix => prefix, StringComparer.Ordinal)
            .Single(group => group.Count() == 2);
        Assert.Equal(2, restarting.Count());

        // The identity the wire reports stays readable off the scoped key: the extra trailing
        // field must not push the leading fields out of the places Parse reads.
        Assert.All(keys, key => Assert.Equal("S2C", EventIdentity.Parse(key).Direction));
    }

    /// <summary>Run whose trail holds the event with this key.</summary>
    /// <param name="key">Stored, run-scoped event key.</param>
    /// <param name="runs">Runs the test produced.</param>
    private static string RunIdOf(string key, IReadOnlyList<MentorRun> runs) =>
        runs.Single(run => key.EndsWith("|run:" + run.RunId, StringComparison.Ordinal)).RunId;

    [Fact]
    public void DeterministicIdIsStableAndUuidShaped()
    {
        var first = SemanticEventProcessor.DeterministicId("seed");
        var second = SemanticEventProcessor.DeterministicId("seed");

        Assert.Equal(first, second);
        Assert.True(Guid.TryParseExact(first, "D", out _));
        Assert.NotEqual(first, SemanticEventProcessor.DeterministicId("other seed"));
    }

    [Fact]
    public void DeferredQueueCreationSurvivesFailedEntryCommitAndKeepsOriginalTimeline()
    {
        using var fixture = new TestDatabase();
        var machine = new MentorRunStateMachine(
            ProfileBinding.Live("queue-test", Region.Cn, ProfileStatus.Verified, MentorRoulette,
                matchFromQueue: true),
            new StateMachineOptions { MatchWindow = TimeSpan.FromHours(1), IsKnownDuty = id => id == 1039 },
            () => "deferred-run");
        var processor = new SemanticEventProcessor(fixture.Database, machine,
            new SemanticEventProcessorOptions(SessionId, Region.Cn, "queue-test", "deferred"), fixture.Clock);
        processor.Accept(BarePop(10_000));
        processor.Accept(Job(15_000));
        processor.Accept(Territory(19_950, 1039));
        Assert.Null(processor.LastStorageError);
        Assert.Equal(0, processor.RunsCreated);

        // The missing capture-session foreign key fails after the pending queue is consumed.
        processor.Accept(BareZone(20_000));
        Assert.NotNull(processor.LastStorageError);
        Assert.Equal(RunState.Idle, machine.State);
        Assert.Empty(processor.TouchedRunIds);
        EnsureSession(fixture);
        processor.Accept(BareZone(20_000));
        Assert.Null(processor.LastStorageError);
        processor.Accept(Result(80_000, victory: true));

        var run = Assert.Single(new RunRepository(fixture.Database).Query(null, null, 1, 50).Items);
        Assert.Equal(Start.AddSeconds(10), run.MatchedAtUtc);
        Assert.Equal(Start.AddSeconds(20), run.EnteredAtUtc);
        Assert.Equal(60_000, run.DurationMs);
        Assert.Equal(19, run.JobId);
        Assert.Equal(1039, run.TerritoryId);
        Assert.NotNull(run.DutyName);
        Assert.Equal(1, processor.RevisionsAppended);
        var trail = new RunEventRepository(fixture.Database).ListForRun(run.RunId);
        Assert.Equal(0, Assert.Single(trail, item => item.EventType == "CONTENT_FINDER_POP").MonotonicOffsetMs);
        Assert.Equal(10_000, Assert.Single(trail, item => item.EventType == "ZONE_INITIALIZATION").MonotonicOffsetMs);
        Assert.Equal(70_000, Assert.Single(trail, item => item.EventType == "DUTY_RESULT").MonotonicOffsetMs);
    }

    /// <summary>
    /// Runs carry a foreign key to their capture session, so the session row has to exist
    /// before the processor writes anything. Live capture (Phase 2) opens it the same way.
    /// </summary>
    private static void EnsureSession(TestDatabase fixture)
    {
        var sessions = new CaptureSessionRepository(fixture.Database);
        if (sessions.Get(SessionId) is not null)
        {
            return;
        }

        fixture.Database.RunInTransaction(transaction => sessions.Insert(new CaptureSession
        {
            CaptureSessionId = SessionId,
            StartedAtUtc = Start,
            CollectorVersion = Program.Version,
            Region = Region.Cn,
            ProtocolProfileId = "pipeline-test",
            ProfileStatus = ProfileStatus.Unverified,
        }, transaction));
    }

    /// <summary>A processor whose commits go through <paramref name="runInTransaction"/>.</summary>
    /// <param name="fixture">Database under test.</param>
    /// <param name="runId">Identifier the machine assigns to the run it opens.</param>
    /// <param name="runInTransaction">Transaction runner standing in for the database.</param>
    private static SemanticEventProcessor NewProcessor(
        TestDatabase fixture, string runId, Action<Action<SqliteTransaction>> runInTransaction) =>
        new(
            fixture.Database,
            new MentorRunStateMachine(
                ProfileBinding.Synthetic("pipeline-test", MentorRoulette),
                StateMachineOptions.Default,
                () => runId),
            new SemanticEventProcessorOptions(SessionId, Region.Cn, "pipeline-test", "retry"),
            fixture.Clock,
            JobCatalog.Default,
            DutyCatalog.Default,
            runInTransaction: runInTransaction);

    private static SemanticEventProcessor NewProcessor(
        TestDatabase fixture, out MentorRunStateMachine machine, bool fromQueue = false)
    {
        EnsureSession(fixture);
        var ordinal = 0;
        machine = new MentorRunStateMachine(
            ProfileBinding.Synthetic("pipeline-test", MentorRoulette) with { MatchFromQueue = fromQueue },
            fromQueue ? StateMachineOptions.Default with
            {
                MatchWindow = TimeSpan.FromHours(1),
                IsKnownDuty = territory => territory == 800_001,
            } : StateMachineOptions.Default,
            () => SemanticEventProcessor.DeterministicId("pipeline:run:" + ordinal++));
        return new SemanticEventProcessor(
            fixture.Database,
            machine,
            new SemanticEventProcessorOptions(SessionId, Region.Cn, "pipeline-test", "pipeline"),
            fixture.Clock,
            JobCatalog.Default,
            DutyCatalog.Default,
            semanticEvent =>
            {
                fixture.Clock.UtcNow = semanticEvent.ObservedAtUtc;
                fixture.Clock.Elapsed = semanticEvent.Mono;
            });
    }

    private static void Feed(
        TestDatabase fixture, SemanticEventProcessor processor, params SemanticEvent[] events)
    {
        fixture.Database.RunInTransaction(transaction =>
        {
            foreach (var semanticEvent in events)
            {
                processor.Process(semanticEvent, transaction);
            }

            processor.AppendPendingRevisions(transaction);
        });
    }

    private static IReadOnlyList<MentorRun> Runs(TestDatabase fixture, SemanticEventProcessor processor)
    {
        var repository = new RunRepository(fixture.Database);
        return processor.TouchedRunIds
            .Select(id => repository.Get(id)!)
            .OrderBy(run => run.CreatedAtUtc)
            .ToArray();
    }

    private static EventKey Key(string kind, long monoMs) =>
        new(SessionId, PacketDirection.ServerToClient, kind, monoMs, null, kind + ":" + monoMs);

    private static ContentFinderPop Pop(long monoMs) => new()
    {
        Key = Key("CONTENT_FINDER_POP", monoMs),
        ObservedAtUtc = Start.AddMilliseconds(monoMs),
        Mono = TimeSpan.FromMilliseconds(monoMs),
        RouletteId = MentorRoulette,
        ContentId = 900_001,
    };

    private static ZoneInitialization Zone(long monoMs) => new()
    {
        Key = Key("ZONE_INITIALIZATION", monoMs),
        ObservedAtUtc = Start.AddMilliseconds(monoMs),
        Mono = TimeSpan.FromMilliseconds(monoMs),
        ContentId = 900_001,
        TerritoryId = 800_001,
    };

    /// <summary>A pop that carries no content id, the way the CN one does.</summary>
    /// <param name="monoMs">Monotonic reading of the observation.</param>
    private static ContentFinderPop BarePop(long monoMs) => new()
    {
        Key = Key("CONTENT_FINDER_POP", monoMs),
        ObservedAtUtc = Start.AddMilliseconds(monoMs),
        Mono = TimeSpan.FromMilliseconds(monoMs),
        RouletteId = MentorRoulette,
    };

    /// <summary>An entry marker with no readable field, the way the CN one is.</summary>
    /// <param name="monoMs">Monotonic reading of the observation.</param>
    private static ZoneInitialization BareZone(long monoMs) => new()
    {
        Key = Key("ZONE_INITIALIZATION", monoMs),
        ObservedAtUtc = Start.AddMilliseconds(monoMs),
        Mono = TimeSpan.FromMilliseconds(monoMs),
    };

    private static TerritoryObserved Territory(long monoMs, int territoryId) => new()
    {
        Key = Key("ZONE_TERRITORY", monoMs),
        ObservedAtUtc = Start.AddMilliseconds(monoMs),
        Mono = TimeSpan.FromMilliseconds(monoMs),
        TerritoryId = territoryId,
    };

    private static PlayerJob Job(long monoMs) => new()
    {
        Key = Key("PLAYER_JOB", monoMs),
        ObservedAtUtc = Start.AddMilliseconds(monoMs),
        Mono = TimeSpan.FromMilliseconds(monoMs),
        JobId = 19,
    };

    private static DutyResult Result(long monoMs, bool victory) => new()
    {
        Key = Key("DUTY_RESULT", monoMs),
        ObservedAtUtc = Start.AddMilliseconds(monoMs),
        Mono = TimeSpan.FromMilliseconds(monoMs),
        Victory = victory,
    };
}
