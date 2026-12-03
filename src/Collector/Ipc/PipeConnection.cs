using System.Diagnostics;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;

namespace MentorRecorder.Collector.Ipc;

/// <summary>
/// Serves one connected client: read a frame, answer it, repeat.
///
/// Errors fall into two kinds. A framing error is fatal to the connection, because the byte
/// stream can no longer be resynchronised. Everything else -- bad JSON, an unknown message
/// type, a business refusal, an unexpected exception -- becomes one error envelope and the
/// connection carries on. The one other close is not an error of the request: a peer that
/// already has <see cref="MaxDeferredResponses"/> deferred requests unanswered and sends another
/// is disconnected without a reply (see there).
///
/// <c>SubscribeLiveEvents</c> is the one message that changes the shape of the connection:
/// after the acknowledgement, a background pump pushes event frames while the read loop keeps
/// answering ordinary requests. Exactly one pump is allowed per connection, because each owns
/// a bounded channel and receives a deep clone of every event published, under the bus's lock;
/// unbounded pumps would let one client slow every publisher in the process, the capture
/// thread included (review finding M2). A client that wants a different filter opens a new
/// connection.
/// </summary>
public sealed class PipeConnection
{
    /// <summary>Heartbeat cadence used when the client does not ask for one.</summary>
    public const int DefaultHeartbeatMs = 5000;

    /// <summary>Live subscriptions one connection may hold at a time.</summary>
    public const int MaxLiveSubscriptions = 1;

    /// <summary>
    /// Deferred requests one connection may have unanswered - still being worked on, or answered and
    /// not yet written. Service admission limits do not cover replies queued behind a peer that keeps
    /// sending but never reads. A request past this limit closes the connection, which also cancels
    /// every outstanding reply: the last defence against a peer that never reads.
    ///
    /// Some kinds count together as one slot (<see cref="GroupOf"/>). All of a connection's unanswered
    /// <c>CheckUpdateNow</c>: they wait on the same update check
    /// (<see cref="Update.UpdateCheckService.CheckNowIfAllowedAsync"/> joins the one in flight; audit 2026-10-20,
    /// G-1). All of its whole-file jobs (<see cref="MessageDispatcher.FileJobMessageTypes"/>): they run one at a
    /// time on one slot (audit 2026-11-26, RB-2). These two groups are held to this same limit among their own
    /// members. All of its <c>DutyCommunity</c> requests, its batch changes over a staged selection and its
    /// region-move previews over a staged selection: nothing else bounds how many of these a client sends,
    /// so each kind has a small limit of its own (<see cref="MaxCommunityRequests"/>,
    /// <see cref="MaxStagedBatches"/>, <see cref="MaxStagedRegionPreviews"/>), and one more of that kind is
    /// refused with the retryable <c>ERR_DB_BUSY</c> instead of closing the connection (audit 2026-12-02,
    /// G2-2 / G1-1).
    ///
    /// The most a legitimate peer holds at once: four sentences (one being spoken and three queued; a fifth is
    /// refused at once), the integrity check, an import, a history selection being frozen, and one slot each
    /// for the update check, the file jobs, 提醒与宏, staged batches and the staged preview - twelve. Every other
    /// deferred refusal (a second integrity check, import or freeze) is answered at once and leaves its slot
    /// as soon as the peer reads it; the limit leaves room for those.
    /// </summary>
    public const int MaxDeferredResponses = 16;

    /// <summary>
    /// Unanswered <c>DutyCommunity</c> requests one connection may hold; one more is refused, not queued. The
    /// 提醒与宏 dialog keeps a few network requests in flight (the shared library, likes, a submission's state,
    /// the sign-in); this is twice what opening it twice at once sends.
    /// </summary>
    public const int MaxCommunityRequests = 8;

    /// <summary>
    /// Unanswered batch changes over a staged selection one connection may hold; one more is refused, not queued
    /// behind them on the database. Room for one batch and the retry of it the Desktop sends after its own timeout.
    /// </summary>
    public const int MaxStagedBatches = 2;

    /// <summary>
    /// Unanswered region-move previews over a staged selection one connection may hold. A preview closed before it
    /// answered keeps running; a newer one is refused until it ends, instead of queueing behind it on the
    /// database (the Desktop ignores the older answer).
    /// </summary>
    public const int MaxStagedRegionPreviews = 1;

    private const string UpdateCheckMessageType = "CheckUpdateNow";

    /// <summary>Longest event type name a subscription filter accepts.</summary>
    private const int MaxEventTypeLength = 64;

    private static readonly string ZeroUuid = Guid.Empty.ToString("D");

    private readonly Stream _stream;
    private readonly MessageDispatcher _dispatcher;
    private readonly Action<string, Exception?>? _log;

    /// <summary>Creates a connection handler.</summary>
    /// <param name="stream">Connected duplex stream.</param>
    /// <param name="dispatcher">Dispatcher answering requests.</param>
    /// <param name="log">Optional diagnostic sink; never receives payloads.</param>
    public PipeConnection(Stream stream, MessageDispatcher dispatcher, Action<string, Exception?>? log = null)
    {
        ArgumentNullException.ThrowIfNull(stream);
        ArgumentNullException.ThrowIfNull(dispatcher);
        _stream = stream;
        _dispatcher = dispatcher;
        _log = log;
    }

    /// <summary>Serves requests until the peer disconnects or the token fires.</summary>
    /// <param name="cancellationToken">Cancels the connection.</param>
    public async Task ServeAsync(CancellationToken cancellationToken)
    {
        var channel = new FrameChannel(_stream);
        var subscriptions = new List<Task>();
        var deferred = new Deferred();
        using var connectionScope = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);

        try
        {
            while (!connectionScope.IsCancellationRequested)
            {
                byte[]? body;
                try
                {
                    body = await channel.ReadFrameAsync(connectionScope.Token).ConfigureAwait(false);
                }
                catch (CollectorException framing)
                {
                    // Oversized frame: answer once, then close. There is no way to find the
                    // next frame boundary in a stream we no longer trust.
                    await TrySendAsync(
                        channel,
                        IpcEnvelope.Failure(ZeroUuid, IpcEnvelope.ErrorMessageType, framing),
                        connectionScope.Token).ConfigureAwait(false);
                    _log?.Invoke("closing connection after a framing error", null);
                    return;
                }

                if (body is null)
                {
                    return;
                }

                var response = Handle(channel, body, subscriptions, deferred, connectionScope);
                if (response is not null)
                {
                    await TrySendAsync(channel, response, connectionScope.Token).ConfigureAwait(false);
                }
            }
        }
        finally
        {
            await connectionScope.CancelAsync().ConfigureAwait(false);
            if (deferred.CutAtLimit)
            {
                // No reply is written once the connection is cancelled, so the pipe has nothing left to
                // carry: close it now, and the peer sees the disconnect at once instead of a silent pipe
                // until the slowest deferred task returns (audit 2026-12-02, I5-2). The tasks themselves
                // still run to their end below, so an admitted change commits or rolls back whole and
                // its receipt answers the retry.
                await CloseStreamAsync().ConfigureAwait(false);
            }

            if (subscriptions.Count > 0 || deferred.Any)
            {
                await Task.WhenAll(subscriptions.Concat(deferred.All)).ConfigureAwait(false);
            }
        }
    }

    /// <summary>
    /// Answers one decoded frame. Deliberately synchronous: dispatching is pure CPU plus
    /// SQLite, and starting a subscription only hands a pump task to the caller, so there is
    /// nothing here to await.
    /// </summary>
    private JsonObject? Handle(
        FrameChannel channel,
        byte[] body,
        List<Task> subscriptions,
        Deferred deferred,
        CancellationTokenSource connectionScope)
    {
        IpcRequest request;
        try
        {
            request = IpcEnvelope.ParseRequest(body);
        }
        catch (CollectorException ex)
        {
            // Answer against the id the client actually sent when it can still be read, so a
            // rejected request completes on the client instead of timing out.
            return IpcEnvelope.Failure(
                IpcEnvelope.TryPeekRequestId(body) ?? ZeroUuid, IpcEnvelope.ErrorMessageType, ex);
        }

        // A request that only reads waits briefly for the database here on the read loop: a staged batch,
        // a region-move preview, an import or a purge holds it for seconds, and a request waiting behind
        // it would hold every status poll behind itself too. Such a request is refused with the
        // retryable ERR_DB_BUSY instead, and the Desktop asks again (audit 2026-12-02, G2-1). Every
        // other request waits as it always did: a refusal part-way through one that changes something
        // would lose the rest of it (MessageDispatcher.ReadOnlyMessageTypes; RV-C1, RV-C2).
        using var boundedWaits = MessageDispatcher.ReadOnlyMessageTypes.Contains(request.MessageType)
            ? _dispatcher.Host.Database.BoundGateWaits()
            : (Storage.SqliteDatabase.GateWaitScope?)null;
        try
        {
            if (string.Equals(request.MessageType, "SubscribeLiveEvents", StringComparison.Ordinal))
            {
                var acknowledgement = StartSubscription(channel, request, subscriptions, connectionScope);
                return IpcEnvelope.Success(request.RequestId, request.MessageType, acknowledgement);
            }

            if (MessageDispatcher.ShouldDefer(request))
            {
                // Answered later, on its own, so a sentence waiting for the speech service does not
                // hold up the status polls behind it on this same connection. Finished answers are
                // dropped here; the rest are awaited when the connection closes.
                deferred.DropFinished();
                var group = GroupOf(request.MessageType);
                var members = group is { } kind ? deferred.Members(kind.Name) : null;
                if (group is { RefuseOverLimit: true } limited && members!.Count >= limited.Limit)
                {
                    // A kind nothing else bounds: one more of it is refused, and this connection stays.
                    return IpcEnvelope.Failure(request.RequestId, request.MessageType,
                        new CollectorException(ErrorCodes.DbBusy, CollectorTexts.IpcSameKindBusy(), retryable: true));
                }

                var full = members is { Count: > 0 }
                    ? members.Count >= group!.Value.Limit
                    : deferred.Slots >= MaxDeferredResponses;
                if (full)
                {
                    // Do not enqueue even a refusal: it would wait behind the same blocked
                    // writer. Disconnect before dispatching this request; previously admitted
                    // mutations retain their normal transaction and durable-retry semantics.
                    _log?.Invoke("closing connection after reaching the deferred response limit", null);
                    deferred.CutAtLimit = true;
                    connectionScope.Cancel();
                    return null;
                }

                (members ?? deferred.Requests).Add(RespondLaterAsync(channel, request, connectionScope.Token));
                return null;
            }

            var payload = _dispatcher.Dispatch(request);
            return IpcEnvelope.Success(request.RequestId, request.MessageType, payload);
        }
        catch (CollectorException ex)
        {
            var messageType = MessageDispatcher.KnownMessageTypes.Contains(request.MessageType)
                ? request.MessageType
                : IpcEnvelope.ErrorMessageType;
            return IpcEnvelope.Failure(request.RequestId, messageType, ex);
        }
        catch (Exception ex)
        {
            // Never let one bad message end the connection, and never leak a stack trace to
            // the client: the details go to the local log only.
            _log?.Invoke("unhandled error while dispatching a message", ex);
            return IpcEnvelope.Failure(
                request.RequestId,
                IpcEnvelope.ErrorMessageType,
                new CollectorException(ErrorCodes.Internal, CollectorTexts.IpcInternalError()));
        }
    }

    /// <summary>
    /// The kinds of deferred request that hold one slot together (<see cref="MaxDeferredResponses"/>): their
    /// group, how many of them the connection may hold, and whether one more is refused (otherwise it
    /// closes the connection). Null for a kind whose every request holds a slot of its own.
    /// </summary>
    /// <param name="messageType">A deferred request's message type (<see cref="MessageDispatcher.ShouldDefer"/>).</param>
    private static DeferredGroup? GroupOf(string messageType) => messageType switch
    {
        UpdateCheckMessageType => new DeferredGroup("update", MaxDeferredResponses, RefuseOverLimit: false),
        _ when MessageDispatcher.FileJobMessageTypes.Contains(messageType) =>
            new DeferredGroup("file", MaxDeferredResponses, RefuseOverLimit: false),
        "DutyCommunity" => new DeferredGroup("community", MaxCommunityRequests, RefuseOverLimit: true),
        // Deferred only with a staged selection, so these are the staged forms.
        "BatchMutateRuns" => new DeferredGroup("batch", MaxStagedBatches, RefuseOverLimit: true),
        "PreviewRunRegionMigration" => new DeferredGroup("preview", MaxStagedRegionPreviews, RefuseOverLimit: true),
        _ => null,
    };

    private readonly record struct DeferredGroup(string Name, int Limit, bool RefuseOverLimit);

    /// <summary>A connection's deferred answers still outstanding: one slot each, or grouped (<see cref="GroupOf"/>).</summary>
    private sealed class Deferred
    {
        private readonly Dictionary<string, List<Task>> _groups = new(StringComparer.Ordinal);

        public List<Task> Requests { get; } = new();

        /// <summary>The connection was closed at <see cref="MaxDeferredResponses"/>.</summary>
        public bool CutAtLimit { get; set; }

        /// <summary>Slots held: one per ungrouped request, one per group with any member.</summary>
        public int Slots => Requests.Count + _groups.Values.Count(group => group.Count > 0);

        public bool Any => Requests.Count > 0 || _groups.Values.Any(group => group.Count > 0);

        public IEnumerable<Task> All => Requests.Concat(_groups.Values.SelectMany(group => group));

        public List<Task> Members(string group)
        {
            if (!_groups.TryGetValue(group, out var members))
            {
                members = new List<Task>();
                _groups.Add(group, members);
            }

            return members;
        }

        public void DropFinished()
        {
            Requests.RemoveAll(task => task.IsCompleted);
            foreach (var group in _groups.Values)
            {
                group.RemoveAll(task => task.IsCompleted);
            }
        }
    }

    private async Task CloseStreamAsync()
    {
        try
        {
            await _stream.DisposeAsync().ConfigureAwait(false);
        }
        catch (Exception ex) when (ex is IOException or ObjectDisposedException)
        {
            _log?.Invoke("the pipe could not be closed at once", null);
        }
    }

    private async Task RespondLaterAsync(FrameChannel channel, IpcRequest request, CancellationToken cancellationToken)
    {
        JsonObject envelope;
        try
        {
            var payload = await _dispatcher.DispatchAsync(request, cancellationToken).ConfigureAwait(false);
            envelope = IpcEnvelope.Success(request.RequestId, request.MessageType, payload);
        }
        catch (CollectorException ex)
        {
            envelope = IpcEnvelope.Failure(request.RequestId, request.MessageType, ex);
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            return;
        }
        catch (Exception ex)
        {
            _log?.Invoke("unhandled error while answering a deferred message", ex);
            envelope = IpcEnvelope.Failure(
                request.RequestId,
                IpcEnvelope.ErrorMessageType,
                new CollectorException(ErrorCodes.Internal, CollectorTexts.IpcInternalError()));
        }

        if (!cancellationToken.IsCancellationRequested)
        {
            await TrySendAsync(channel, envelope, cancellationToken).ConfigureAwait(false);
        }
    }

    private JsonObject StartSubscription(
        FrameChannel channel,
        IpcRequest request,
        List<Task> subscriptions,
        CancellationTokenSource connectionScope)
    {
        var reader = new PayloadReader(request.Payload);
        reader.RejectUnknown("event_types", "heartbeat_interval_ms");
        var eventTypes = reader.StringArray("event_types", 16, MaxEventTypeLength);
        var heartbeat = reader.Int("heartbeat_interval_ms", 1000, 60000) ?? DefaultHeartbeatMs;

        // Pumps that have already ended are not subscriptions any more; dropping them here is
        // what keeps a long-lived connection that reconnects its stream from accumulating
        // finished tasks.
        subscriptions.RemoveAll(task => task.IsCompleted);
        if (subscriptions.Count >= MaxLiveSubscriptions)
        {
            throw CollectorException.BadRequest(
                CollectorTexts.IpcAlreadySubscribed(), "message_type");
        }

        var subscriptionId = Guid.NewGuid().ToString("D");
        var subscription = _dispatcher.Host.LiveEvents.Subscribe(subscriptionId);
        subscriptions.Add(PumpAsync(
            channel,
            request.RequestId,
            subscription,
            eventTypes.Count == 0 ? null : new HashSet<string>(eventTypes, StringComparer.Ordinal),
            TimeSpan.FromMilliseconds(heartbeat),
            connectionScope.Token));

        return new JsonObject
        {
            ["subscription_id"] = subscriptionId,
            ["heartbeat_interval_ms"] = heartbeat,
        };
    }

    private async Task PumpAsync(
        FrameChannel channel,
        string subscriptionRequestId,
        LiveEventSubscription subscription,
        IReadOnlySet<string>? eventTypes,
        TimeSpan heartbeatInterval,
        CancellationToken cancellationToken)
    {
        try
        {
            var sinceDelivery = Stopwatch.StartNew();
            while (!cancellationToken.IsCancellationRequested)
            {
                var remaining = heartbeatInterval - sinceDelivery.Elapsed;
                if (remaining <= TimeSpan.Zero)
                {
                    if (subscription.IsClosed)
                    {
                        return;
                    }

                    // Only delivered events reset the deadline. Continuous traffic excluded
                    // by event_types must not starve the client's heartbeat. Publishing keeps
                    // one sequence space for every subscriber.
                    _dispatcher.Host.LiveEvents.PublishHeartbeat();
                    sinceDelivery.Restart();
                    remaining = heartbeatInterval;
                }

                var liveEvent = await subscription
                    .ReadAsync(remaining, cancellationToken)
                    .ConfigureAwait(false);

                if (liveEvent is null)
                {
                    if (subscription.IsClosed)
                    {
                        return;
                    }

                    continue;
                }

                // event_types filters what the client asked to see. Heartbeat is exempt: its
                // whole job is to prove the subscription is alive, and a filter that silenced
                // it would make an idle stream indistinguishable from a dead one.
                if (eventTypes is not null &&
                    liveEvent["event_type"]?.GetValue<string>() is { } eventType &&
                    !string.Equals(eventType, "Heartbeat", StringComparison.Ordinal) &&
                    !eventTypes.Contains(eventType))
                {
                    continue;
                }

                await channel
                    .WriteAsync(IpcEnvelope.Event(subscriptionRequestId, liveEvent), cancellationToken)
                    .ConfigureAwait(false);
                sinceDelivery.Restart();
            }
        }
        catch (OperationCanceledException)
        {
            // The connection is closing. A stop is not a failure.
        }
        catch (Exception ex)
        {
            _log?.Invoke("live event pump stopped", ex);
        }
        finally
        {
            subscription.Dispose();
        }
    }

    private async Task TrySendAsync(FrameChannel channel, JsonObject envelope, CancellationToken cancellationToken)
    {
        try
        {
            try
            {
                await channel.WriteAsync(envelope, cancellationToken).ConfigureAwait(false);
            }
            catch (CollectorException ex) when (ex.Code == ErrorCodes.Internal)
            {
                // FrameChannel encodes and checks the complete body before writing any
                // bytes. A local response overflow therefore leaves framing intact: return
                // one bounded failure with the same correlation id, then serve the next ask.
                _log?.Invoke("response exceeded the frame limit", ex);
                var refusal = new CollectorException(
                    ErrorCodes.Internal,
                    CollectorTexts.IpcResponseTooLarge(),
                    ex.Details);
                await channel.WriteAsync(
                    IpcEnvelope.Failure(
                        envelope["request_id"]!.GetValue<string>(),
                        envelope["message_type"]!.GetValue<string>(),
                        refusal),
                    cancellationToken).ConfigureAwait(false);
            }
        }
        catch (Exception ex) when (ex is IOException or ObjectDisposedException or OperationCanceledException)
        {
            _log?.Invoke("peer disconnected before the response could be written", null);
        }
    }
}
