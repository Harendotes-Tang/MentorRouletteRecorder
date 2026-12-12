using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.StateMachine;
using MentorRecorder.Collector.Protocol.Pipeline;
using MentorRecorder.Collector.Storage.Repositories;
using static MentorRecorder.Collector.UnitTests.StateMachineEvents;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>Failures injected after all event work, just before the transaction would commit.</summary>
public sealed class SemanticEventProcessorTests
{
    [Theory]
    [InlineData(1, 0)]
    [InlineData(1, 1)]
    [InlineData(3, 2)]
    [InlineData(3, 3)]
    public void FailedObservationRestoresPreviousJobAndFifoOrder(int capacity, int retained)
    {
        using var fixture = new TestDatabase();
        var fail = false;
        var processor = Processor(fixture, capacity, () =>
        {
            if (fail) throw new InvalidOperationException("failed commit");
        });
        for (var i = 0; i < retained; i++) processor.Accept(Job(i, 19));
        var before = processor.Machine.Checkpoint();

        fail = true;
        processor.Accept(Job(10, 24));
        Assert.NotNull(processor.LastStorageError);
        Assert.Equal(before.LastKnownJobId, processor.Machine.LastKnownJobId);
        Assert.Equal(before.DedupKeys, processor.Machine.Checkpoint().DedupKeys);

        fail = false;
        processor.Accept(Job(10, 24));
        Assert.Null(processor.LastStorageError);
        Assert.Equal(24, processor.Machine.LastKnownJobId);
        Assert.Equal(0, processor.Machine.DuplicateCount);
        Assert.Equal(before.DedupKeys.Append(Job(10, 24).Key.ToCanonicalString()).TakeLast(capacity),
            processor.Machine.Checkpoint().DedupKeys);
    }

    [Fact]
    public void RetryingAReplacementPopPreservesOnlyCommittedRunIdsAndRevisions()
    {
        using var fixture = new TestDatabase();
        var attempts = 0;
        var processor = Processor(fixture, 1, () =>
        {
            if (++attempts == 2)
                throw new CollectorException(ErrorCodes.DbBusy, "busy", retryable: true);
        });
        processor.Accept(Pop(0, 42));
        var first = Assert.Single(processor.TouchedRunIds);
        processor.Accept(Pop(60, 42));

        Assert.Equal(3, attempts);
        Assert.Null(processor.LastStorageError);
        Assert.Equal(2, processor.RunsCreated);
        Assert.Equal(2, processor.RevisionsAppended);
        Assert.Equal(0, processor.Machine.DuplicateCount);
        var runs = new RunRepository(fixture.Database).Query(null, null, 1, 50).Items;
        Assert.Equal(runs.Select(run => run.RunId).Order(), processor.TouchedRunIds.Order());
        Assert.Equal(RunResult.CancelledBeforeEntry, Assert.Single(runs, run => run.RunId == first).Result);
        Assert.Equal(processor.Machine.CurrentRunId, Assert.Single(runs, run => run.RunId != first).RunId);
    }

    [Fact]
    public void DuplicateThatFailedToCommitLeavesPendingRevisionAndRetainedKeyIntact()
    {
        using var fixture = new TestDatabase();
        var fail = true;
        var processor = Processor(fixture, 1, () =>
        {
            if (fail) throw new InvalidOperationException("failed commit");
        });
        var pop = Pop(0, 42);
        fixture.Database.RunInTransaction(tx => processor.Process(pop, tx));
        processor.Accept(pop);
        Assert.NotNull(processor.LastStorageError);
        Assert.Equal(0, processor.Machine.DuplicateCount);
        Assert.Equal(0, processor.RevisionsAppended);

        fail = false;
        processor.Accept(pop);
        Assert.Null(processor.LastStorageError);
        Assert.Equal(1, processor.Machine.DuplicateCount);
        Assert.Equal(1, processor.RevisionsAppended);
        Assert.Equal(1, processor.RunsCreated);
    }

    private static SemanticEventProcessor Processor(TestDatabase fixture, int capacity, Action beforeCommit)
    {
        var session = fixture.OpenCaptureSession(Region.Cn, null, ProfileStatus.Unverified);
        var machine = new MentorRunStateMachine(ProfileBinding.Synthetic("checkpoint", 42),
            new StateMachineOptions { DedupCapacity = capacity });
        return new SemanticEventProcessor(fixture.Database, machine,
            new SemanticEventProcessorOptions(session, Region.Cn, "checkpoint", session), fixture.Clock,
            runInTransaction: work => fixture.Database.RunInTransaction(tx =>
            {
                work(tx);
                beforeCommit();
            }));
    }
}
