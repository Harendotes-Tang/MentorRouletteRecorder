using System.Collections.Concurrent;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Mutations;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Speech;
using MentorRecorder.Collector.Storage;
using MentorRecorder.Collector.Update;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>不读取响应的客户端不能靠持续发送请求无限保留后台任务与已编码响应。</summary>
public sealed class PipeDeferredResponseBoundsTests
{
    [Fact]
    public async Task NonReadingPeerIsDisconnectedAndOutstandingResponsesAreCancelled()
    {
        using var fixture = new TestDatabase();
        using var host = OpenHost(fixture);
        using var stopping = new CancellationTokenSource();
        using var stream = new DeferredResponseStream(100, blockWrites: true);
        var messages = new ConcurrentQueue<string>();
        var serving = new PipeConnection(stream, new MessageDispatcher(host),
            (message, _) => messages.Enqueue(message)).ServeAsync(stopping.Token);
        try
        {
            await serving.WaitAsync(TimeSpan.FromSeconds(3));
            Assert.Equal(PipeConnection.MaxDeferredResponses + 1, stream.FramesRead);
            // A cancelled semaphore waiter may acquire the gate as the first write unwinds;
            // every such attempt still receives the cancelled connection token.
            Assert.InRange(stream.WriteAttempts, 1, PipeConnection.MaxDeferredResponses);
            Assert.Equal(stream.WriteAttempts, stream.CancelledWrites);
            Assert.Equal(0, stream.CompletedWrites);
            Assert.Contains(messages, message => message.Contains("deferred response limit", StringComparison.Ordinal));
        }
        finally
        {
            await stopping.CancelAsync();
            await serving.WaitAsync(TimeSpan.FromSeconds(3));
        }
    }

    [Fact]
    public async Task CompletedResponsesReleaseCapacityAndAReadablePeerReceivesEveryRefusal()
    {
        using var fixture = new TestDatabase();
        using var host = OpenHost(fixture);
        using var stream = new DeferredResponseStream(100, blockWrites: false);
        await new PipeConnection(stream, new MessageDispatcher(host)).ServeAsync(CancellationToken.None)
            .WaitAsync(TimeSpan.FromSeconds(3));

        Assert.Equal(100, stream.FramesRead);
        Assert.Equal(100, stream.CompletedWrites);
        Assert.Equal(0, stream.CancelledWrites);
        Assert.Equal(100, stream.Responses.Select(reply => reply["request_id"]!.GetValue<string>()).Distinct().Count());
        Assert.All(stream.Responses, reply =>
        {
            Assert.False(reply["ok"]!.GetValue<bool>());
            Assert.Equal(ErrorCodes.BadRequest, reply["error"]!["code"]!.GetValue<string>());
        });
    }

    /// <summary>
    /// Audit 2026-10-20, G-1: the most a well-behaved Desktop has outstanding on one connection - four sentences, the
    /// integrity check, an import and 立即检查 - stays under the limit even while none of the answers can be written yet,
    /// and 立即检查 pressed again while that check runs joins it instead of taking slots of its own. Every request is
    /// answered once the writes go through, and the repeated presses send no second request.
    /// Audit 2026-11-26, RB-2: the daily backup waiting behind two exports for the one whole-file slot takes one slot
    /// between them, and a batch change over a staged selection is admitted on top of all that.
    /// Audit 2026-12-02, G2-2 / G1-1: so are three 提醒与宏 requests, a history selection being frozen and a region-move
    /// preview over a staged selection.
    /// </summary>
    [Fact]
    public async Task ALegitimatePeerIsNeverCutAndRepeatedUpdateChecksJoinTheOneInFlight()
    {
        using var fixture = new TestDatabase();
        var release = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var metadataRequests = 0;
        var updates = new UpdateCheckClient(async (uri, token) =>
        {
            if (uri == UpdateCheckClient.MetadataUri())
            {
                Interlocked.Increment(ref metadataRequests);
            }

            await release.Task.WaitAsync(token);
            return new UpdateTransportResponse(503, uri, null, 0, new MemoryStream());
        }, readEnvironment: _ => null);
        using var host = OpenHost(fixture, updates);
        var requests = Enumerable.Repeat(("SynthesizeSpeech", new JsonObject { ["text"] = "匹配成功" }), 4)
            .Append(("CheckDatabaseIntegrity", new JsonObject()))
            .Append(("PreviewRunImport", new JsonObject { ["unexpected"] = true }))
            .Concat(Enumerable.Repeat(("CheckUpdateNow", new JsonObject()), 4))
            .Append(("ExportCsv", new JsonObject { ["unexpected"] = true }))
            .Append(("ExportJson", new JsonObject { ["unexpected"] = true }))
            .Append(("BackupDatabase", new JsonObject { ["unexpected"] = true }))
            .Append(("BatchMutateRuns", new JsonObject { ["selection_id"] = Guid.NewGuid().ToString("D"), ["unexpected"] = true }))
            .Concat(Enumerable.Range(0, 3).Select(_ => ("DutyCommunity", new JsonObject { ["action"] = "unexpected" })))
            .Append(("QueryHistorySelection", new JsonObject { ["unexpected"] = true }))
            .Append(("PreviewRunRegionMigration", new JsonObject { ["selection_id"] = Guid.NewGuid().ToString("D"), ["unexpected"] = true }))
            .Select(item => (MessageType: item.Item1, Payload: item.Item2))
            .ToArray();
        using var stream = new ScriptedStream(requests, release.Task);
        var messages = new ConcurrentQueue<string>();
        var serving = new PipeConnection(stream, new MessageDispatcher(host),
            (message, _) => messages.Enqueue(message)).ServeAsync(CancellationToken.None);

        await Task.WhenAny(stream.AllRead, serving).WaitAsync(TimeSpan.FromSeconds(10));
        Assert.DoesNotContain(messages, message => message.Contains("deferred response limit", StringComparison.Ordinal));
        Assert.False(serving.IsCompleted);
        Assert.True(stream.AllRead.IsCompleted);

        release.SetResult();
        await serving.WaitAsync(TimeSpan.FromSeconds(30));

        Assert.Equal(
            stream.RequestIds.Order(StringComparer.Ordinal),
            stream.Responses.Select(reply => reply["request_id"]!.GetValue<string>()).Order(StringComparer.Ordinal));
        Assert.All(stream.Responses.Where(reply => reply["message_type"]!.GetValue<string>() == "CheckUpdateNow"),
            reply => Assert.True(reply["ok"]!.GetValue<bool>()));
        Assert.Equal(1, Volatile.Read(ref metadataRequests));
    }

    /// <summary>
    /// Audit 2026-11-26, G-1: a batch change over a staged selection that waits for the database does not hold the
    /// connection. The release of its selection and a version request sent after it on the same connection are
    /// answered first, and the batch still applies to the set it was admitted with once the database is free.
    /// The dashboard can read the committed WAL snapshot. A revision read still needs the writer gate and must
    /// return a retryable busy response after a short wait instead of holding the version request behind it.
    /// </summary>
    [Fact]
    public async Task AStagedBatchWaitingForTheDatabaseDoesNotHoldTheReadLoop()
    {
        using var fixture = new TestDatabase();
        using var host = OpenHost(fixture);
        var (run, selection) = StageOneManualRun(fixture, host);
        var batch = new IpcRequest(Guid.NewGuid().ToString("D"), "BatchMutateRuns", new JsonObject
        {
            ["action"] = "soft_delete", ["selection_id"] = selection, ["reason"] = "批量删除",
        });
        var release = new IpcRequest(Guid.NewGuid().ToString("D"), "QueryHistorySelection",
            new JsonObject { ["selection_id"] = selection, ["release"] = true });
        var dashboard = new IpcRequest(Guid.NewGuid().ToString("D"), "GetDashboardStats", new JsonObject
        {
            ["filter"] = new JsonObject
            {
                ["date_field"] = "entered_at_utc", ["from_utc"] = "2026-08-01T00:00:00.000Z",
                ["include_deleted"] = false, ["to_utc"] = "2026-09-05T00:00:00.000Z",
            },
            ["trend_granularity"] = "week",
        });
        var revisions = new IpcRequest(Guid.NewGuid().ToString("D"), "GetRunRevisions",
            new JsonObject { ["run_id"] = run.RunId });
        var version = new IpcRequest(Guid.NewGuid().ToString("D"), "GetVersion", new JsonObject());

        var blocker = new DatabaseBlocker(host.Database);
        await blocker.Entered.WaitAsync(TimeSpan.FromSeconds(90));
        using var stream = new ScriptedPipePeer(batch, release, dashboard, revisions, version);
        using var lifetime = new CancellationTokenSource();
        var serving = new PipeConnection(stream, new MessageDispatcher(host)).ServeAsync(lifetime.Token);
        try
        {
            var first = await stream.NextWrittenAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(90));
            var second = await stream.NextWrittenAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(90));
            var third = await stream.NextWrittenAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(90));
            Assert.Equal(release.RequestId, first["request_id"]!.GetValue<string>());
            Assert.Equal(dashboard.RequestId, second["request_id"]!.GetValue<string>());
            Assert.True(second["ok"]!.GetValue<bool>(), second.ToJsonString());
            Assert.Equal(1, second["payload"]!["completed_count"]!.GetValue<int>());
            Assert.Equal(revisions.RequestId, third["request_id"]!.GetValue<string>());
            Assert.False(third["ok"]!.GetValue<bool>());
            Assert.Equal(ErrorCodes.DbBusy, third["error"]!["code"]!.GetValue<string>());
            Assert.True(third["error"]!["retryable"]!.GetValue<bool>());
            var fourth = await stream.NextWrittenAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(90));
            Assert.Equal(version.RequestId, fourth["request_id"]!.GetValue<string>());
            Assert.False(blocker.Finished);
        }
        finally
        {
            await blocker.DisposeAsync();
        }

        try
        {
            var applied = await stream.NextWrittenAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(90));
            Assert.Equal(batch.RequestId, applied["request_id"]!.GetValue<string>());
            Assert.True(applied["ok"]!.GetValue<bool>());
            Assert.Equal(1, applied["payload"]!["changed_count"]!.GetValue<int>());
            Assert.True(host.Runs.Get(run.RunId)!.SoftDeleted);
        }
        finally
        {
            await lifetime.CancelAsync();
            try { await serving.WaitAsync(TimeSpan.FromSeconds(30)); }
            catch (OperationCanceledException) { }
        }
    }

    /// <summary>
    /// Re-review 2026-12-02, RV-C1 / RV-C2: only a request that reads is refused after the read loop's short wait. One
    /// that changes something - here a new character profile, whose handler then asks the capture pipeline about the
    /// character logged in - waits for the database as it always did and is answered once the hold ends, so no step
    /// after its change is refused half-way.
    /// </summary>
    [Fact]
    public async Task ARequestThatChangesSomethingWaitsForTheDatabaseInsteadOfBeingRefused()
    {
        using var fixture = new TestDatabase();
        using var host = OpenHost(fixture);
        var create = new IpcRequest(Guid.NewGuid().ToString("D"), "CreateCharacterProfile", new JsonObject
        {
            ["region"] = "CN", ["display_name"] = "合成角色", ["goal_count"] = 2000, ["baseline_completed_count"] = 120,
        });

        var blocker = new DatabaseBlocker(host.Database);
        await blocker.Entered.WaitAsync(TimeSpan.FromSeconds(90));
        using var stream = new ScriptedPipePeer(create);
        using var lifetime = new CancellationTokenSource();
        // On a thread of its own: the read loop now waits for the database, and would wait on this test's thread.
        var serving = Task.Run(() => new PipeConnection(stream, new MessageDispatcher(host)).ServeAsync(lifetime.Token));
        try
        {
            Task<JsonObject> answer;
            try
            {
                answer = stream.NextWrittenAsync().AsTask();
                // Twice the read loop's short wait: a refusal would have been written by now.
                await Task.Delay(2 * SqliteDatabase.ReadLoopGateWaitMs);
                Assert.False(answer.IsCompleted, "the request was answered while the database was still held");
            }
            finally
            {
                await blocker.DisposeAsync();
            }

            var reply = await answer.WaitAsync(TimeSpan.FromSeconds(90));
            Assert.True(reply["ok"]!.GetValue<bool>(), reply.ToJsonString());
            Assert.Contains(reply["payload"]!["profiles"]!.AsArray(),
                profile => profile!["display_name"]!.GetValue<string>() == "合成角色");
        }
        finally
        {
            await lifetime.CancelAsync();
            try { await serving.WaitAsync(TimeSpan.FromSeconds(30)); }
            catch (OperationCanceledException) { }
        }
    }

    /// <summary>
    /// Review 2026-12-16 M4: 提醒与宏, a sentence to speak and 立即检查 are answered off the read loop as a whole, not only
    /// past their first wait for the network: what each reads or writes before that - here the community switch, the
    /// speech settings and the stored check - waits for a long hold of the database on a thread of its own, and the
    /// status poll sent after them on the same connection is answered meanwhile. Each of them is answered once the hold
    /// ends.
    /// </summary>
    [Fact]
    public async Task RequestsAnsweredOffTheReadLoopDoNotHoldAStatusPollBehindTheirDatabaseWait()
    {
        using var fixture = new TestDatabase();
        // Synchronous answers, so 立即检查 reaches its write at once; no kill switch, so the sentence reads its settings.
        var updates = new UpdateCheckClient(
            (uri, _) => Task.FromResult(new UpdateTransportResponse(503, uri, null, 0, new MemoryStream())), readEnvironment: _ => null);
        var speech = new OnlineSpeechClient(
            (_, _) => throw new InvalidOperationException("these tests never reach a speech service"), readEnvironment: _ => null);
        using var host = OpenHost(fixture, updates, speech);
        var community = new IpcRequest(Guid.NewGuid().ToString("D"), "DutyCommunity",
            new JsonObject { ["action"] = "online", ["enabled"] = false });
        var sentence = new IpcRequest(Guid.NewGuid().ToString("D"), "SynthesizeSpeech", new JsonObject { ["text"] = "匹配成功" });
        var check = new IpcRequest(Guid.NewGuid().ToString("D"), "CheckUpdateNow", new JsonObject());
        var status = new IpcRequest(Guid.NewGuid().ToString("D"), "GetStatus", new JsonObject());

        var blocker = new DatabaseBlocker(host.Database);
        await blocker.Entered.WaitAsync(TimeSpan.FromSeconds(90));
        using var stream = new ScriptedPipePeer(community, sentence, check, status);
        using var lifetime = new CancellationTokenSource();
        // On a thread of its own: before the fix the read loop waited for the database on this test's thread.
        var serving = Task.Run(() => new PipeConnection(stream, new MessageDispatcher(host)).ServeAsync(lifetime.Token));
        try
        {
            try
            {
                var first = await stream.NextWrittenAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(90));
                Assert.Equal(status.RequestId, first["request_id"]!.GetValue<string>());
                Assert.True(first["ok"]!.GetValue<bool>() || first["error"]!["code"]!.GetValue<string>() == ErrorCodes.DbBusy,
                    first.ToJsonString());
                Assert.False(blocker.Finished);
            }
            finally
            {
                await blocker.DisposeAsync();
            }

            var answered = new List<string>();
            for (var i = 0; i < 3; i++)
            {
                var reply = await stream.NextWrittenAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(90));
                answered.Add(reply["request_id"]!.GetValue<string>());
            }

            Assert.Equal(
                new[] { community.RequestId, sentence.RequestId, check.RequestId }.Order(StringComparer.Ordinal),
                answered.Order(StringComparer.Ordinal));
        }
        finally
        {
            await lifetime.CancelAsync();
            try { await serving.WaitAsync(TimeSpan.FromSeconds(30)); }
            catch (OperationCanceledException) { }
        }
    }

    /// <summary>
    /// Audit 2026-12-02, G2-2: a region-move preview over a staged selection sent while the previous one still waits for
    /// the database (the dialog was closed and opened again) is refused as busy and retryable, instead of queueing
    /// behind it and counting toward the limit that closes the connection; the connection keeps answering, and the
    /// earlier preview is still answered once the database is free.
    /// </summary>
    [Fact]
    public async Task ASecondStagedPreviewIsRefusedWhileTheFirstWaitsAndTheConnectionStays()
    {
        using var fixture = new TestDatabase();
        using var host = OpenHost(fixture);
        var (_, selection) = StageOneManualRun(fixture, host);
        IpcRequest Preview() => new(Guid.NewGuid().ToString("D"), "PreviewRunRegionMigration", new JsonObject
        {
            ["selection_id"] = selection, ["region"] = "GLOBAL", ["profile_id"] = 4,
        });
        var first = Preview();
        var second = Preview();
        var version = new IpcRequest(Guid.NewGuid().ToString("D"), "GetVersion", new JsonObject());

        var blocker = new DatabaseBlocker(host.Database);
        await blocker.Entered.WaitAsync(TimeSpan.FromSeconds(90));
        using var stream = new ScriptedPipePeer(first, second, version);
        using var lifetime = new CancellationTokenSource();
        var serving = new PipeConnection(stream, new MessageDispatcher(host)).ServeAsync(lifetime.Token);
        try
        {
            try
            {
                var refusal = await stream.NextWrittenAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(90));
                var answered = await stream.NextWrittenAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(90));
                Assert.Equal(second.RequestId, refusal["request_id"]!.GetValue<string>());
                Assert.False(refusal["ok"]!.GetValue<bool>());
                Assert.Equal(ErrorCodes.DbBusy, refusal["error"]!["code"]!.GetValue<string>());
                Assert.True(refusal["error"]!["retryable"]!.GetValue<bool>());
                Assert.Equal("ipc.same_kind_busy", refusal["error"]!["message_ref"]!["key"]!.GetValue<string>());
                Assert.Equal(version.RequestId, answered["request_id"]!.GetValue<string>());
                Assert.False(serving.IsCompleted);
            }
            finally
            {
                await blocker.DisposeAsync();
            }

            var late = await stream.NextWrittenAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(90));
            Assert.Equal(first.RequestId, late["request_id"]!.GetValue<string>());
        }
        finally
        {
            await lifetime.CancelAsync();
            try { await serving.WaitAsync(TimeSpan.FromSeconds(30)); }
            catch (OperationCanceledException) { }
        }
    }

    /// <summary>
    /// Audit 2026-12-02, I5-2: a peer cut at the limit has its pipe closed at once, not only after deferred work that was
    /// admitted before - here a batch change waiting for the database - has ended.
    /// </summary>
    [Fact]
    public async Task APeerCutAtTheLimitIsClosedBeforeItsSlowDeferredWorkEnds()
    {
        using var fixture = new TestDatabase();
        using var host = OpenHost(fixture);
        var (_, selection) = StageOneManualRun(fixture, host);
        var batch = new IpcRequest(Guid.NewGuid().ToString("D"), "BatchMutateRuns", new JsonObject
        {
            ["action"] = "soft_delete", ["selection_id"] = selection, ["reason"] = "批量删除",
        });

        var blocker = new DatabaseBlocker(host.Database);
        await blocker.Entered.WaitAsync(TimeSpan.FromSeconds(90));
        using var stream = new DeferredResponseStream(100, blockWrites: true, first: batch);
        var serving = new PipeConnection(stream, new MessageDispatcher(host)).ServeAsync(CancellationToken.None);
        try
        {
            await stream.Disposed.WaitAsync(TimeSpan.FromSeconds(30));
            Assert.False(blocker.Finished);
        }
        finally
        {
            await blocker.DisposeAsync();
            await serving.WaitAsync(TimeSpan.FromSeconds(30));
        }
    }

    /// <summary>One manual run, staged as a history selection of its own.</summary>
    private static (MentorRun Run, string Selection) StageOneManualRun(TestDatabase fixture, CollectorHost host)
    {
        var run = host.Mutations.CreateManualRun(new CreateManualRunCommand
        {
            RequestId = Guid.NewGuid().ToString("D"), Reason = "补录一次导随", Result = RunResult.Completed, JobId = 19,
            EnteredAtUtc = fixture.Clock.UtcNow.AddHours(-1), EndedAtUtc = fixture.Clock.UtcNow.AddMinutes(-30),
        }).Run!;
        var targets = new[] { new BatchRunTarget(run.RunId, run.Revision) };
        var selection = HistorySelectionStore.Digest(targets);
        host.HistorySelections.Stage(selection, 0, targets, last: true);
        return (run, selection);
    }

    private static CollectorHost OpenHost(
        TestDatabase fixture, UpdateCheckClient? updates = null, OnlineSpeechClient? speech = null) => CollectorHost.Open(
        Path.Combine(Path.GetDirectoryName(fixture.Path)!, "deferred-bounds.db"), fixture.Clock,
        capture: InertCapture.Services(),
        speechClient: speech ?? new OnlineSpeechClient((_, _) => throw new InvalidOperationException("these tests never reach a speech service")),
        updateCheckClient: updates ?? new UpdateCheckClient(
            (_, _) => throw new InvalidOperationException("these tests never reach a release host"), readEnvironment: _ => null));

    /// <summary>
    /// Hands the connection the scripted requests one frame per read, holds every answer until <c>writes</c> completes,
    /// and ends the stream once every request has its answer.
    /// </summary>
    private sealed class ScriptedStream((string MessageType, JsonObject Payload)[] requests, Task writes) : AsyncOnlyStream
    {
        private readonly TaskCompletionSource _answered = new(TaskCreationOptions.RunContinuationsAsynchronously);
        private readonly TaskCompletionSource _allRead = new(TaskCreationOptions.RunContinuationsAsynchronously);
        private readonly List<JsonObject> _responses = new();
        private byte[]? _next;
        private int _nextOffset;
        private int _read;

        public Task AllRead => _allRead.Task;
        public List<string> RequestIds { get; } = new();

        public IReadOnlyList<JsonObject> Responses
        {
            get
            {
                lock (_responses)
                {
                    return _responses.ToArray();
                }
            }
        }

        public override bool CanWrite => true;

        public override async ValueTask<int> ReadAsync(Memory<byte> buffer, CancellationToken cancellationToken = default)
        {
            if (_next is null)
            {
                if (_read == requests.Length)
                {
                    _allRead.TrySetResult();
                    await _answered.Task.WaitAsync(cancellationToken);
                    return 0;
                }

                var requestId = Guid.NewGuid().ToString("D");
                RequestIds.Add(requestId);
                _next = IpcTestFrames.Request(requestId, requests[_read].MessageType, requests[_read].Payload);
                _read++;
            }

            var count = Math.Min(buffer.Length, _next.Length - _nextOffset);
            _next.AsMemory(_nextOffset, count).CopyTo(buffer);
            _nextOffset += count;
            if (_nextOffset == _next.Length) { _next = null; _nextOffset = 0; }
            return count;
        }

        public override async ValueTask WriteAsync(ReadOnlyMemory<byte> buffer, CancellationToken cancellationToken = default)
        {
            await writes.WaitAsync(cancellationToken);
            lock (_responses)
            {
                _responses.Add(IpcTestFrames.Reply(buffer.Span));
                if (_responses.Count == requests.Length)
                {
                    _answered.TrySetResult();
                }
            }
        }

        public override Task FlushAsync(CancellationToken cancellationToken) => Task.CompletedTask;
    }

    /// <summary>
    /// 每次读取恰好提供一帧。异步消息故意使用非法字段，在任何网络调用前形成契约错误；
    /// 生产传输的写入背压由可取消的无限等待模拟，测试不连接命名管道或远端服务。
    /// </summary>
    private sealed class DeferredResponseStream(int requests, bool blockWrites, IpcRequest? first = null) : AsyncOnlyStream
    {
        private readonly TaskCompletionSource _disposed = new(TaskCreationOptions.RunContinuationsAsynchronously);
        private byte[]? _next;
        private int _nextOffset;
        public int FramesRead { get; private set; }

        /// <summary>Completes when the stream is disposed: the connection closed the pipe.</summary>
        public Task Disposed => _disposed.Task;
        public int WriteAttempts { get; private set; }
        public int CompletedWrites { get; private set; }
        public int CancelledWrites { get; private set; }
        public List<JsonObject> Responses { get; } = new();
        public override bool CanWrite => true;

        public override ValueTask<int> ReadAsync(Memory<byte> buffer, CancellationToken cancellationToken = default)
        {
            cancellationToken.ThrowIfCancellationRequested();
            if (_next is null)
            {
                if (FramesRead == requests) return ValueTask.FromResult(0);
                _next = FramesRead == 0 && first is not null
                    ? IpcTestFrames.Request(first.RequestId, first.MessageType, first.Payload)
                    : IpcTestFrames.Request(
                        Guid.NewGuid().ToString("D"), "CheckUpdateNow", new JsonObject { ["unexpected"] = true });
                FramesRead++;
            }
            var count = Math.Min(buffer.Length, _next.Length - _nextOffset);
            _next.AsMemory(_nextOffset, count).CopyTo(buffer);
            _nextOffset += count;
            if (_nextOffset == _next.Length) { _next = null; _nextOffset = 0; }
            return ValueTask.FromResult(count);
        }

        public override async ValueTask WriteAsync(ReadOnlyMemory<byte> buffer, CancellationToken cancellationToken = default)
        {
            WriteAttempts++;
            if (blockWrites)
            {
                try { await Task.Delay(Timeout.Infinite, cancellationToken); }
                catch (OperationCanceledException) { CancelledWrites++; throw; }
            }
            cancellationToken.ThrowIfCancellationRequested();
            Responses.Add(IpcTestFrames.Reply(buffer.Span));
            CompletedWrites++;
        }

        public override Task FlushAsync(CancellationToken cancellationToken) => Task.CompletedTask;

        protected override void Dispose(bool disposing)
        {
            _disposed.TrySetResult();
            base.Dispose(disposing);
        }
    }
}
