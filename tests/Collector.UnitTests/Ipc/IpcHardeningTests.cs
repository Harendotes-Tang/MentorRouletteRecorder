using System.Diagnostics;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Ipc;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Load-bearing invariants of the IPC layer: the order live events are handed out in, which
/// answers are deferred, how long a connection may stay silent, and how many full-database
/// scans one client can start at once.
/// </summary>
public sealed class IpcHardeningTests
{
    /// <summary>
    /// Two publishers on two threads must not hand a subscriber sequence numbers out of order.
    ///
    /// The contract defines a gap in <c>sequence</c> as "you fell behind, re-query". A number
    /// that goes <em>backwards</em> is not a gap and has no defined meaning, so the counter
    /// must be incremented under the lock that fans the event out (review finding M1).
    /// </summary>
    [Fact]
    public async Task ConcurrentPublishersHandOutSequenceNumbersInOrder()
    {
        const int perPublisher = 100;
        var bus = new LiveEventBus(SystemClock.Instance);
        using var subscription = bus.Subscribe(Guid.NewGuid().ToString("D"));

        using var start = new Barrier(2);
        var publishers = Enumerable.Range(0, 2).Select(_ => Task.Run(() =>
        {
            start.SignalAndWait();
            for (var i = 0; i < perPublisher; i++)
            {
                bus.Publish(LiveEventKind.StatsInvalidated, payload => payload["message"] = "x");
            }
        })).ToArray();

        await Task.WhenAll(publishers);

        var previous = 0L;
        for (var i = 0; i < 2 * perPublisher; i++)
        {
            var received = await subscription.ReadAsync(TimeSpan.FromSeconds(5), CancellationToken.None);
            Assert.NotNull(received);
            var sequence = received!["sequence"]!.GetValue<long>();
            Assert.True(
                sequence > previous,
                $"sequence {sequence} arrived after {previous}; the fan-out is not ordered");
            previous = sequence;
        }
    }

    /// <summary>
    /// The two ends must agree on which answers take a while.
    ///
    /// Every message type in this set is answered off the connection's read loop because it
    /// waits on something slower than a query, so every one of them also needs a deadline on
    /// the Desktop longer than a status poll's. The two drifted apart once already:
    /// <c>CheckDatabaseIntegrity</c> was deferred here but left on the ordinary 8 s deadline
    /// there, so a large database reported a timeout while the scan was still running and about
    /// to succeed (2026-09-21 review finding 2).
    ///
    /// The Desktop half of this pair is
    /// <c>LifecycleTests::everyAnswerTheCollectorDefersGetsAnExtendedDeadline</c>. Every
    /// entry here has to be given a deadline there as well.
    /// </summary>
    [Fact]
    public void TheMessageTypesAnsweredLaterMatchTheDesktopExtendedDeadlines()
    {
        var path = Path.Combine(AppContext.BaseDirectory, "Fixtures", "ipc-policy", "request-deadlines.json");
        var samples = JsonNode.Parse(File.ReadAllText(path))!.AsArray();
        var deferredTypes = new HashSet<string>(StringComparer.Ordinal);
        foreach (var sample in samples)
        {
            var type = sample!["type"]!.GetValue<string>();
            var request = new IpcRequest(Guid.NewGuid().ToString("D"), type,
                sample["payload"]?.AsObject() ?? new JsonObject());
            Assert.Contains(type, MessageDispatcher.KnownMessageTypes);
            var deferred = MessageDispatcher.ShouldDefer(request);
            Assert.Equal(sample["deferred"]!.GetValue<bool>(), deferred);
            if (deferred) deferredTypes.Add(type);
        }
        Assert.Equal(deferredTypes.OrderBy(type => type, StringComparer.Ordinal),
            MessageDispatcher.AsynchronousMessageTypes.OrderBy(type => type, StringComparer.Ordinal));
    }

    /// <summary>
    /// Audit 2026-11-26, G-1 / Gb-1: the requests that read or write whole files, and a batch change or region-move
    /// preview over a staged selection, are answered off the read loop; the same two requests with an inline,
    /// bounded target list keep receive order, and so does the small profile write of ConfirmCalibration.
    /// </summary>
    [Theory]
    [InlineData("BackupDatabase", "{}", true)]
    [InlineData("ExportDiagnosticsReport", "{}", true)]
    [InlineData("ExportCandidateEvidence", "{}", true)]
    [InlineData("BatchMutateRuns", "{\"selection_id\":\"x\"}", true)]
    [InlineData("PreviewRunRegionMigration", "{\"selection_id\":\"x\"}", true)]
    [InlineData("BatchMutateRuns", "{\"runs\":[]}", false)]
    [InlineData("PreviewRunRegionMigration", "{\"runs\":[]}", false)]
    [InlineData("ConfirmCalibration", "{}", false)]
    public void LongDatabaseAndFileRequestsLeaveTheReadLoop(string messageType, string payload, bool deferred) =>
        Assert.Equal(deferred, MessageDispatcher.ShouldDefer(
            new IpcRequest(Guid.NewGuid().ToString("D"), messageType, JsonNode.Parse(payload)!.AsObject())));

    [Theory]
    [InlineData("{}", true)]
    [InlineData("{\"filter\":{}}", true)]
    [InlineData("{\"selection_id\":\"one\",\"page\":2}", false)]
    [InlineData("{\"selection_id\":\"one\",\"release\":true}", false)]
    public void OnlyCreatingAHistorySnapshotIsDeferred(string payload, bool expected)
    {
        var request = new IpcRequest(Guid.NewGuid().ToString("D"), "QueryHistorySelection",
            JsonNode.Parse(payload)!.AsObject());
        Assert.Equal(expected, MessageDispatcher.ShouldDefer(request));
    }

    /// <summary>
    /// A client that connects and then says nothing used to hold one of the eight pipe
    /// instances for as long as it lived, and a full pipe is deliberately treated as
    /// backpressure rather than a fault, so eight of them locked the real Desktop out in
    /// silence (2026-09-21 review finding 3).
    /// </summary>
    [Fact]
    public async Task AConnectionThatSaysNothingIsClosedWhenTheDeadlinePasses()
    {
        using var peer = new SilentStream();
        var stream = new IdleTimeoutStream(peer, TimeSpan.FromMilliseconds(400));
        var buffer = new byte[64];

        var waited = Stopwatch.StartNew();
        await Assert.ThrowsAsync<IOException>(
            async () => await stream.ReadAsync(buffer, CancellationToken.None));

        // Closed because the deadline passed, not before it: a connection with budget left is
        // never dropped.
        Assert.True(
            waited.Elapsed >= TimeSpan.FromMilliseconds(300),
            $"the read gave up after {waited.ElapsedMilliseconds} ms, before its deadline");
    }

    /// <summary>
    /// A live-events subscriber legitimately sends nothing at all once it is subscribed: the
    /// traffic on its connection is the heartbeat this process writes to it. Dropping such a
    /// connection would disconnect a healthy Desktop, so the deadline measures silence in both
    /// directions and a write refreshes it exactly like an incoming request does.
    /// </summary>
    [Fact]
    public async Task ASubscriberThatOnlyListensIsKeptForAsLongAsTheHeartbeatsFlow()
    {
        using var peer = new SilentStream();
        // The deadline is eight heartbeat intervals: on a loaded build machine one delay of 250 ms
        // has been seen to take longer than 600 ms, which let the old 600 ms deadline pass between
        // two heartbeats and failed the test for a reason that is not the code's.
        var stream = new IdleTimeoutStream(peer, TimeSpan.FromSeconds(2));
        var buffer = new byte[64];
        var reading = stream.ReadAsync(buffer, CancellationToken.None).AsTask();

        // Twelve heartbeats over 3 s -- well past the deadline -- while the client sends nothing.
        for (var i = 0; i < 12; i++)
        {
            await Task.Delay(TimeSpan.FromMilliseconds(250));
            await stream.WriteAsync(new byte[] { 0x01 }, CancellationToken.None);
        }

        Assert.False(reading.IsCompleted);

        // Once the heartbeats stop, and only then, the connection is let go.
        await Assert.ThrowsAsync<IOException>(() => reading);
    }

    /// <summary>
    /// The shipped deadline has to outlast every silence a client is entitled to, or it
    /// disconnects healthy ones: a subscriber may ask for a heartbeat as slow as 60 s, and the
    /// Desktop waits 120 s for an export before giving up on the request itself.
    /// </summary>
    [Fact]
    public void TheShippedIdleDeadlineOutlastsEverySilenceAClientIsEntitledTo()
    {
        Assert.True(PipeServer.DefaultIdleTimeout >= TimeSpan.FromMinutes(3));
    }

    [Fact]
    public async Task ABlockedResponseWriteExpiresWithoutAConcurrentRead()
    {
        using var peer = new BlockedWriteStream();
        var stream = new IdleTimeoutStream(peer, TimeSpan.FromMilliseconds(150));
        using var safety = new CancellationTokenSource(TimeSpan.FromSeconds(5));
        await Assert.ThrowsAsync<IOException>(async () =>
            await stream.WriteAsync(new byte[] { 1 }, safety.Token));
        Assert.False(safety.IsCancellationRequested);
        Assert.Equal(1, peer.WriteAttempts);
        Assert.True(peer.WriteCancelled);
    }

    [Fact]
    public async Task CancellingABlockedWriteKeepsTheCallersCancellation()
    {
        using var peer = new BlockedWriteStream();
        var stream = new IdleTimeoutStream(peer, TimeSpan.FromSeconds(5));
        using var cancellation = new CancellationTokenSource();
        var writing = stream.WriteAsync(new byte[] { 1 }, cancellation.Token).AsTask();
        cancellation.Cancel();
        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => writing);
        Assert.True(peer.WriteCancelled);
    }

    /// <summary>
    /// <c>CheckDatabaseIntegrity</c> reads every page of the database on a connection of its
    /// own. Nothing bounded how many of those ran at once -- neither the dispatcher nor the
    /// connection's deferred list -- while the other costly deferred message has had a queue
    /// and a refusal of its own since it shipped (2026-09-21 review finding 14).
    /// </summary>
    [Fact]
    public async Task ASecondFullDatabaseScanIsRefusedWhileTheFirstIsStillRunning()
    {
        using var database = new TestDatabase();
        using var host = CollectorHost.Open(
            Path.Combine(Path.GetDirectoryName(database.Path)!, "integrity.db"),
            database.Clock,
            capture: InertCapture.Services());
        var dispatcher = new MessageDispatcher(host);

        // Holding the slot is what a scan in flight does. Taking it here needs no database big
        // enough to scan slowly, which keeps the test deterministic.
        Assert.True(dispatcher.TryBeginIntegrityCheck());

        var refusal = await Assert.ThrowsAsync<CollectorException>(
            () => dispatcher.DispatchAsync(IntegrityRequest(), CancellationToken.None));
        Assert.Equal(ErrorCodes.DbBusy, refusal.Code);
        Assert.True(refusal.Retryable);
        Assert.Contains("校验", refusal.Message, StringComparison.Ordinal);

        // Refused rather than queued, so the one that finishes frees the slot for the next ask.
        dispatcher.EndIntegrityCheck();

        var payload = await dispatcher.DispatchAsync(IntegrityRequest(), CancellationToken.None);
        Assert.True(payload["passed"]!.GetValue<bool>());

        // And the scan gives the slot back itself: the next request is not refused for ever.
        Assert.True(dispatcher.TryBeginIntegrityCheck());
        dispatcher.EndIntegrityCheck();
    }

    [Theory]
    [InlineData("abcdef01-2345-4678-9abc-0123456789ab", "ABCDEF01-2345-4678-9ABC-0123456789AB")]
    [InlineData("ABCDEF01-2345-4678-9ABC-0123456789AB", "abcdef01-2345-4678-9abc-0123456789ab")]
    [InlineData("abCDeF01-2345-4678-9AbC-0123456789aB", "ABCDEF01-2345-4678-9ABC-0123456789AB")]
    public void RunIdCaseDoesNotChangeTheTargetOrTheRequestEcho(string stored, string submitted)
    {
        using var database = new TestDatabase();
        database.InsertWithFirstRevision(TestDatabase.Run(stored));
        database.Database.Dispose();
        using var host = CollectorHost.Open(database.Path, database.Clock, InertCapture.Services());
        var dispatcher = new MessageDispatcher(host);
        JsonObject Send(string type, JsonObject payload, string? requestId = null) =>
            dispatcher.Dispatch(new IpcRequest(requestId ?? Guid.NewGuid().ToString("D"), type, payload));

        var page = Send("QueryRuns", new JsonObject
        {
            ["filter"] = new JsonObject { ["run_id"] = new JsonArray(submitted) },
        });
        Assert.Equal(stored, Assert.Single(page["items"]!.AsArray())!["run_id"]!.GetValue<string>());
        var events = Send("GetRunEvents", new JsonObject { ["run_id"] = submitted });
        Assert.Equal(stored, events["run_id"]!.GetValue<string>());
        var reflection = Send("SetRunReflection", new JsonObject
        {
            ["run_id"] = submitted, ["mood"] = "good", ["text"] = "同一条记录",
        });
        Assert.Equal(stored, reflection["run_id"]!.GetValue<string>());
        Assert.Equal("同一条记录", host.Runs.Get(stored)!.Reflection!.Text);

        const string requestId = "789ABCDE-2222-4333-8444-555555555555";
        var correction = new JsonObject
        {
            ["run_id"] = submitted, ["reason"] = "更正结果", ["expected_revision"] = 1L,
            ["changes"] = new JsonObject { ["result"] = "DISCONNECTED" },
        };
        var corrected = Send("CorrectRun", correction, requestId);
        Assert.Equal(stored, corrected["run_id"]!.GetValue<string>());
        Assert.Equal(requestId, IpcEnvelope.Success(requestId, "CorrectRun", corrected)["request_id"]!.GetValue<string>());
        correction["run_id"] = stored;
        Assert.True(Send("CorrectRun", correction, requestId)["idempotent_replay"]!.GetValue<bool>());
        var revisions = Send("GetRunRevisions", new JsonObject { ["run_id"] = submitted });
        Assert.Equal(2, revisions["items"]!.AsArray().Count);

        Send("SoftDeleteRun", new JsonObject
        {
            ["run_id"] = submitted, ["expected_revision"] = 2L, ["reason"] = "误删",
        });
        Assert.True(host.Runs.Get(stored)!.SoftDeleted);
        Send("BatchMutateRuns", new JsonObject
        {
            ["action"] = "restore", ["reason"] = "恢复误删",
            ["runs"] = new JsonArray(new JsonObject { ["run_id"] = submitted, ["expected_revision"] = 3L }),
        });
        Assert.False(host.Runs.Get(stored)!.SoftDeleted);
    }

    [Fact]
    public void ACaseCollisionBetweenLegacyKeysCannotEditEitherRun()
    {
        using var database = new TestDatabase();
        const string lower = "abcdef01-2345-4678-9abc-0123456789ab";
        var upper = lower.ToUpperInvariant();
        database.InsertWithFirstRevision(TestDatabase.Run(lower), TestDatabase.Run(upper));
        database.Database.Dispose();
        using var host = CollectorHost.Open(database.Path, database.Clock, InertCapture.Services());
        var dispatcher = new MessageDispatcher(host);
        var error = Assert.Throws<CollectorException>(() => dispatcher.Dispatch(
            new IpcRequest(Guid.NewGuid().ToString("D"), "SoftDeleteRun", new JsonObject
            {
                ["run_id"] = upper, ["expected_revision"] = 1L, ["reason"] = "删除",
            })));
        Assert.Equal(ErrorCodes.NotFound, error.Code);
        Assert.False(host.Runs.Get(lower)!.SoftDeleted);
        Assert.False(host.Runs.Get(upper)!.SoftDeleted);
    }

    private static IpcRequest IntegrityRequest() =>
        new(Guid.NewGuid().ToString("D"), "CheckDatabaseIntegrity", new JsonObject());

    /// <summary>A peer whose full receive buffer keeps a response write pending.</summary>
    private sealed class BlockedWriteStream : MemoryStream
    {
        public int WriteAttempts { get; private set; }
        public bool WriteCancelled { get; private set; }

        public override async ValueTask WriteAsync(
            ReadOnlyMemory<byte> buffer, CancellationToken cancellationToken = default)
        {
            WriteAttempts++;
            try
            {
                await Task.Delay(Timeout.Infinite, cancellationToken);
            }
            finally
            {
                WriteCancelled = cancellationToken.IsCancellationRequested;
            }
        }
    }

    /// <summary>A peer that connects and then never sends a byte.</summary>
    private sealed class SilentStream : AsyncOnlyStream
    {
        public override bool CanWrite => true;

        public override async ValueTask<int> ReadAsync(
            Memory<byte> buffer, CancellationToken cancellationToken = default)
        {
            await Task.Delay(Timeout.Infinite, cancellationToken);
            return 0;
        }

        public override ValueTask WriteAsync(
            ReadOnlyMemory<byte> buffer, CancellationToken cancellationToken = default) =>
            ValueTask.CompletedTask;
    }
}
