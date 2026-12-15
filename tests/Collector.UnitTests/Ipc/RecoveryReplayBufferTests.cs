using System.Text.Json.Nodes;
using MentorRecorder.Collector.Ipc;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The replay buffer in <see cref="LiveEventBus"/>.
///
/// The crash recovery pass publishes <c>run_updated</c> and <c>stats_invalidated</c> from
/// inside <c>CollectorHost.Open</c>, which completes before the pipe server is constructed,
/// so the client that needs those events cannot yet be listening. A subscriber that arrives
/// late is owed those events in order, once each, and never more than
/// <see cref="LiveEventBus.ReplayCapacity"/> of them.
/// </summary>
public sealed class RecoveryReplayBufferTests
{
    [Fact]
    public async Task PurgeRemovesBodiesFromReplayAndUnreadQueuesWithoutReorderingOtherEvents()
    {
        var bus = new LiveEventBus(new TestClock(DateTimeOffset.UtcNow));
        var purged = TestDatabase.Run() with { Note = "private body" };
        var kept = TestDatabase.Run();
        using var existing = bus.Subscribe("existing");
        bus.PublishRun(LiveEventKind.RunUpdated, purged);
        bus.PublishStatsInvalidated("keep this hint");
        bus.PublishRun(LiveEventKind.RunUpdated, kept);
        bus.PublishRunFinished(purged, Domain.RunState.InterruptedPendingReview);
        bus.ForgetRuns(new[] { purged.RunId });
        bus.ForgetRuns(new[] { purged.RunId });
        bus.PublishRun(LiveEventKind.RunUpdated, purged);
        bus.PublishRunFinished(purged, Domain.RunState.InterruptedPendingReview);
        bus.PublishState(Domain.RunState.InterruptedPendingReview, purged);
        Assert.Equal(2, bus.ReplayCount);
        using var newcomer = bus.Subscribe("newcomer");
        foreach (var subscription in new[] { existing, newcomer })
        {
            var events = await DrainAsync(subscription, 2);
            Assert.Equal(new long[] { 2, 3 }, events.Select(e => e["sequence"]!.GetValue<long>()));
            Assert.Equal(kept.RunId, events[1]["run"]!["run_id"]!.GetValue<string>());
            Assert.DoesNotContain("private body", string.Join(',', events));
            Assert.Null(await subscription.ReadAsync(TimeSpan.FromMilliseconds(20), CancellationToken.None));
        }
    }

    [Fact]
    public async Task SnapshotPreparedBeforePurgeCannotPublishAfterIt()
    {
        var bus = new LiveEventBus(new TestClock(DateTimeOffset.UtcNow));
        var run = TestDatabase.Run();
        using var ready = new ManualResetEventSlim();
        using var resume = new ManualResetEventSlim();
        var publish = Task.Run(() => bus.Publish(LiveEventKind.RunUpdated, payload =>
        {
            payload["run"] = Wire.Run(run);
            ready.Set();
            Assert.True(resume.Wait(TimeSpan.FromSeconds(10)));
        }));
        try
        {
            Assert.True(ready.Wait(TimeSpan.FromSeconds(10)));
            bus.ForgetRuns(new[] { run.RunId });
        }
        finally { resume.Set(); }
        await publish;
        Assert.Equal(0, bus.ReplayCount);
        using var subscription = bus.Subscribe("waiting");
        var waiting = subscription.ReadAsync(TimeSpan.FromSeconds(2), CancellationToken.None);
        bus.ForgetRuns(new[] { run.RunId });
        bus.PublishStatsInvalidated("still alive");
        Assert.Equal("still alive", (await waiting)!["message"]!.GetValue<string>());
        using var cancelled = new CancellationTokenSource(); cancelled.Cancel();
        Assert.Null(await subscription.ReadAsync(cancelled.Token));
        var closing = subscription.ReadAsync(CancellationToken.None);
        subscription.Dispose();
        Assert.Null(await closing.WaitAsync(TimeSpan.FromSeconds(2)));
    }

    /// <summary>
    /// Review 2026-12-14 item 55. The bus remembers a purged run long enough to refuse a snapshot read before the purge
    /// and published after it, but not for the life of the process: the ids grew with every purge until the Collector
    /// stopped.
    /// </summary>
    [Fact]
    public void PurgedRunsAreRememberedForAWhileNotForTheLifeOfTheProcess()
    {
        var clock = new TestClock(DateTimeOffset.UtcNow);
        var bus = new LiveEventBus(clock);
        var first = TestDatabase.Run();
        var second = TestDatabase.Run();
        bus.ForgetRuns(new[] { first.RunId });

        clock.Elapsed += LiveEventBus.PurgedRunMemory - TimeSpan.FromSeconds(1);
        bus.PublishRun(LiveEventKind.RunUpdated, first);
        Assert.Equal(0, bus.ReplayCount);
        Assert.Equal(1, bus.RememberedPurgeCount);

        clock.Elapsed += TimeSpan.FromSeconds(1);
        bus.ForgetRuns(new[] { second.RunId });
        Assert.Equal(1, bus.RememberedPurgeCount);
        bus.PublishRun(LiveEventKind.RunUpdated, second);
        Assert.Equal(0, bus.ReplayCount);
    }

    [Fact]
    public async Task ASubscriberThatArrivesAfterwardsStillReceivesWhatItMissed()
    {
        var bus = new LiveEventBus(new TestClock(new DateTimeOffset(2026, 9, 4, 7, 0, 0, TimeSpan.Zero)));

        // Published with nobody listening, as the recovery pass does.
        Assert.Equal(0, bus.SubscriberCount);
        bus.PublishStatsInvalidated("恢复了 1 条未完结记录");
        bus.PublishState(Domain.RunState.InterruptedPendingReview);

        using var subscription = bus.Subscribe(Guid.NewGuid().ToString("D"));

        var replayed = await DrainAsync(subscription, 2);
        Assert.Equal(
            new[] { "stats_invalidated", "run_state_changed" },
            replayed.Select(payload => payload["kind"]!.GetValue<string>()));
        Assert.Equal("恢复了 1 条未完结记录", replayed[0]["message"]!.GetValue<string>());
    }

    [Fact]
    public async Task ReplayedEventsComeBeforeLiveOnesAndTheSequenceNeverGoesBackwards()
    {
        var bus = new LiveEventBus(new TestClock(new DateTimeOffset(2026, 9, 4, 7, 0, 0, TimeSpan.Zero)));

        for (var index = 0; index < 3; index++)
        {
            bus.PublishStatsInvalidated("before " + index.ToString(System.Globalization.CultureInfo.InvariantCulture));
        }

        using var subscription = bus.Subscribe(Guid.NewGuid().ToString("D"));

        for (var index = 0; index < 3; index++)
        {
            bus.PublishStatsInvalidated("after " + index.ToString(System.Globalization.CultureInfo.InvariantCulture));
        }

        var received = await DrainAsync(subscription, 6);

        Assert.Equal(
            new[] { "before 0", "before 1", "before 2", "after 0", "after 1", "after 2" },
            received.Select(payload => payload["message"]!.GetValue<string>()));

        // The join between replayed and live events must be seamless: one continuous run of
        // sequence numbers, otherwise a client reads the boundary as a dropped-event gap and
        // re-queries needlessly.
        var sequences = received.Select(payload => payload["sequence"]!.GetValue<long>()).ToArray();
        Assert.Equal(sequences.OrderBy(value => value), sequences);
        Assert.Equal(sequences.Length, sequences.Distinct().Count());
        Assert.Equal(sequences[0] + sequences.Length - 1, sequences[^1]);
    }

    [Fact]
    public async Task TheBufferIsBoundedAndKeepsTheNewestEvents()
    {
        var bus = new LiveEventBus(new TestClock(new DateTimeOffset(2026, 9, 4, 7, 0, 0, TimeSpan.Zero)));
        const int published = LiveEventBus.ReplayCapacity * 3;

        for (var index = 0; index < published; index++)
        {
            bus.PublishStatsInvalidated(index.ToString(System.Globalization.CultureInfo.InvariantCulture));
        }

        Assert.Equal(LiveEventBus.ReplayCapacity, bus.ReplayCount);

        using var subscription = bus.Subscribe(Guid.NewGuid().ToString("D"));
        var received = await DrainAsync(subscription, LiveEventBus.ReplayCapacity);

        // A bounded buffer must drop the oldest, not the newest: the events closest to the
        // present are the ones a client still needs.
        Assert.Equal(
            Enumerable
                .Range(published - LiveEventBus.ReplayCapacity, LiveEventBus.ReplayCapacity)
                .Select(value => value.ToString(System.Globalization.CultureInfo.InvariantCulture)),
            received.Select(payload => payload["message"]!.GetValue<string>()));
    }

    [Fact]
    public async Task OverflowCountsOnlyEvictedEventsForEachSubscriber()
    {
        var bus = new LiveEventBus(new TestClock(DateTimeOffset.UtcNow));
        using var slow = bus.Subscribe("slow");
        using var fast = bus.Subscribe("fast");
        const int overflow = 3;
        for (var i = 0; i < LiveEventBus.SubscriberCapacity + overflow; i++)
        {
            bus.PublishStatsInvalidated(i.ToString());
            Assert.NotNull(await fast.ReadAsync(TimeSpan.FromSeconds(1), CancellationToken.None));
        }
        Assert.Equal(overflow, slow.DroppedCount);
        Assert.Equal(0, fast.DroppedCount);
        var retained = await DrainAsync(slow, LiveEventBus.SubscriberCapacity);
        Assert.Equal(overflow.ToString(), retained[0]["message"]!.GetValue<string>());
        Assert.Equal(LiveEventBus.SubscriberCapacity + overflow - 1,
            int.Parse(retained[^1]["message"]!.GetValue<string>()));
        Assert.Null(await slow.ReadAsync(TimeSpan.FromMilliseconds(20), CancellationToken.None));
        Assert.Equal(overflow, slow.DroppedCount);
    }

    [Fact]
    public async Task EachSubscriberGetsItsOwnCopyOfTheSameRetainedEvent()
    {
        var bus = new LiveEventBus(new TestClock(new DateTimeOffset(2026, 9, 4, 7, 0, 0, TimeSpan.Zero)));
        bus.PublishStatsInvalidated("统计已过期");

        using var first = bus.Subscribe(Guid.NewGuid().ToString("D"));
        using var second = bus.Subscribe(Guid.NewGuid().ToString("D"));

        var fromFirst = Assert.Single(await DrainAsync(first, 1));
        var fromSecond = Assert.Single(await DrainAsync(second, 1));

        // Same event, two independent JSON documents: one subscriber's pump must never be
        // able to mutate what another is about to read.
        Assert.Equal(
            fromFirst["event_id"]!.GetValue<string>(), fromSecond["event_id"]!.GetValue<string>());
        Assert.NotSame(fromFirst, fromSecond);
    }

    [Fact]
    public void DisposingASubscriptionStopsDeliveryButKeepsTheBufferForTheNextOne()
    {
        var bus = new LiveEventBus(new TestClock(new DateTimeOffset(2026, 9, 4, 7, 0, 0, TimeSpan.Zero)));
        bus.PublishStatsInvalidated("统计已过期");

        var subscription = bus.Subscribe(Guid.NewGuid().ToString("D"));
        Assert.Equal(1, bus.SubscriberCount);
        subscription.Dispose();

        Assert.Equal(0, bus.SubscriberCount);
        Assert.Equal(1, bus.ReplayCount);
    }

    private static async Task<List<JsonObject>> DrainAsync(LiveEventSubscription subscription, int expected)
    {
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(10));
        var received = new List<JsonObject>();
        while (received.Count < expected)
        {
            var next = await subscription.ReadAsync(timeout.Token);
            if (next is null)
            {
                break;
            }

            received.Add(next);
        }

        Assert.Equal(expected, received.Count);
        return received;
    }
}
