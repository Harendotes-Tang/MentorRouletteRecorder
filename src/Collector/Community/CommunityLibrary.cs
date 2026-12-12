using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.Community;

internal sealed class CommunityLibrary(CommunityRepository repository, SettingsRepository settings,
    CommunityHttp.PublicationFetcher? fetch = null,
    TimeProvider? timeProvider = null, Func<bool>? killSwitch = null) : IDisposable
{
    private const string Enabled = "community.online_enabled";
    internal const int MaxLikesBytes = 65_536;
    internal const int MaxLikeCount = 1_000_000;
    // The largest integer a JSON number carries exactly to the Desktop's QML.
    private const long MaxComment = 9_007_199_254_740_991;
    private readonly CommunityHttp.PublicationFetcher _fetch = fetch ?? CommunityHttp.GetPublicationAsync;
    private readonly TimeProvider _timeProvider = timeProvider ?? TimeProvider.System;
    // MR_DISABLE_DUTY_COMMUNITY by default; tests that fake the fetch pass their own.
    private readonly Func<bool> _killSwitch = killSwitch ?? (() => KillSwitchSet(Environment.GetEnvironmentVariable));
    // Serializes revocation against starting a fetch or accepting its result.
    private readonly object _gate = new();
    private Refresh? _activeRefresh;
    private Publication? _cache;
    // The 👍 counts read with the last refresh (community/v1/likes.json); memory only, so a
    // restarted app shows none until the library is refreshed again.
    private IReadOnlyDictionary<string, Like> _likes = new Dictionary<string, Like>(StringComparer.Ordinal);
    private bool _loaded;
    private bool _disposed;
    private DateTimeOffset _nextRefresh;
    private string _lastStatus = "not_refreshed";
    // Replaced as a whole (one reference write), so a report read on another thread never sees
    // the time of one request with the outcome of another.
    private RequestRecord? _lastRequest;

    /// <summary>Environment variable that stops every community request of this process (<see cref="KillSwitchSet"/>).</summary>
    internal const string DisableVariable = "MR_DISABLE_DUTY_COMMUNITY";

    /// <summary>
    /// True when <see cref="DisableVariable"/> is set to anything except empty, <c>0</c> or <c>false</c>, read the
    /// same way as the other kill switches (<see cref="Protocol.Sharing.SharedCalibrationClient.IsDisabled"/>).
    /// </summary>
    /// <param name="readEnvironment">Reads an environment variable; null when unset.</param>
    internal static bool KillSwitchSet(Func<string, string?> readEnvironment) =>
        Protocol.Sharing.SharedCalibrationClient.IsDisabled(readEnvironment(DisableVariable));

    internal bool Online
    {
        get
        {
            lock (_gate)
                return !_disposed && !_killSwitch() && settings.GetSetting(Enabled) == "true";
        }
    }

    internal void SetOnline(bool enabled)
    {
        lock (_gate)
        {
            ObjectDisposedException.ThrowIf(_disposed, this);
            settings.SetSetting(Enabled, enabled ? "true" : "false");
            if (!enabled)
                RevokeRefresh();
        }
    }

    internal JsonObject Browse(int offset = 0)
    {
        lock (_gate)
            return Response(Online ? _lastStatus : "offline", offset);
    }

    public void Dispose()
    {
        lock (_gate)
        {
            // A transport may finish later; the revoked refresh can no longer access the database.
            _disposed = true;
            RevokeRefresh();
        }
    }

    // Called under _gate. The refresh disposes both sources after cancellation callbacks finish.
    private void RevokeRefresh()
    {
        if (_activeRefresh is not { } refresh)
            return;
        _activeRefresh = null;
        _nextRefresh = default;
        refresh.Cancellation = Task.WhenAll(refresh.Source.CancelAsync(), refresh.LikesSource.CancelAsync());
        if (refresh.SentAt is { } at)
            RecordRequest(new(at, "cancelled"));
    }

    private bool CanContinue(Refresh refresh) => ReferenceEquals(_activeRefresh, refresh) && Online;

    private JsonObject UnavailableRefresh() => Response(Online ? "not_refreshed" : "offline");

    internal async Task<JsonObject> RefreshAsync(CancellationToken cancellationToken, bool force = false)
    {
        Refresh refresh;
        DateTimeOffset now;
        lock (_gate)
        {
            if (!Online)
                return Response("offline");
            cancellationToken.ThrowIfCancellationRequested();
            if (_activeRefresh is not null)
                return Response("refreshing");
            now = _timeProvider.GetUtcNow();
            if (!force && now < _nextRefresh)
                return Response(_lastStatus);
            refresh = _activeRefresh = new(cancellationToken);
            _nextRefresh = now.AddSeconds(30);
        }

        using var source = refresh.Source;
        var token = source.Token;
        string? outcome = null;
        using var likesSource = refresh.LikesSource;
        Task<IReadOnlyDictionary<string, Like>?>? likes = null;
        JsonObject Finish(string status)
        {
            lock (_gate)
            {
                if (!CanContinue(refresh))
                    return UnavailableRefresh();
                outcome = _lastStatus = status;
                return Response(status);
            }
        }
        async Task<JsonObject> Ready((byte[] Index, byte[] Bytes, Publication Result)? snapshot = null)
        {
            // Only a refresh that reached the library keeps the counts it read.
            var read = await likes!.ConfigureAwait(false);
            lock (_gate)
            {
                if (!CanContinue(refresh))
                    return UnavailableRefresh();
                if (snapshot is { } data)
                {
                    repository.SaveCache(data.Index, data.Bytes);
                    _cache = data.Result;
                    _loaded = true;
                }
                if (read is not null)
                    _likes = read;
                _nextRefresh = now.AddMinutes(2);
                outcome = _lastStatus = "ready";
                return Response(outcome);
            }
        }
        try
        {
            // An unusable reply from one source (a mirror that has not synchronised yet answering
            // with a placeholder, say) does not decide while the other can still deliver the file.
            Publication? previous;
            Task<byte[]?> pending;
            lock (_gate)
            {
                if (!CanContinue(refresh))
                    return UnavailableRefresh();
                token.ThrowIfCancellationRequested();
                previous = ReadCache();
                refresh.SentAt = _timeProvider.GetUtcNow();
                pending = FetchPublicationAsync(refresh, "main", "index.json", 4096,
                    bytes => Usable(() => ReadPointer(bytes), pointer => PointerProblem(pointer, previous) is null), token);
                // likes.json sits at main beside the index, so it is read at the same time.
                likes = FetchLikesAsync(refresh, likesSource.Token);
            }
            var index = await pending.ConfigureAwait(false);
            if (index is null)
                return Finish("not_deployed");
            var pointer = ReadPointer(index);
            if (PointerProblem(pointer, previous) is { } problem)
                return Finish(problem);
            if (previous?.Generation == pointer.Generation)
                return await Ready().ConfigureAwait(false);

            lock (_gate)
            {
                if (!CanContinue(refresh))
                    return UnavailableRefresh();
                token.ThrowIfCancellationRequested();
                refresh.SentAt = _timeProvider.GetUtcNow();
                pending = FetchPublicationAsync(refresh, pointer.Commit!, "snapshot.json", CommunityContent.MaxSnapshotBytes,
                    bytes => Usable(() => ReadPublication(pointer, bytes)), token);
            }
            var bundle = await pending.ConfigureAwait(false);
            return bundle is null
                ? Finish("temporarily_unavailable")
                : await Ready((index, bundle, ReadPublication(pointer, bundle))).ConfigureAwait(false);
        }
        catch (Exception error) when (error is JsonException or FormatException)
        {
            return Finish("invalid_index");
        }
        catch (Exception error) when (error is HttpRequestException or IOException ||
                                      error is OperationCanceledException && !cancellationToken.IsCancellationRequested)
        {
            return Finish("temporarily_unavailable");
        }
        finally
        {
            try
            {
                if (likes is not null)
                {
                    await likesSource.CancelAsync().ConfigureAwait(false);
                    await likes.ConfigureAwait(false);
                }
            }
            finally
            {
                Task cancellation;
                lock (_gate)
                {
                    if (ReferenceEquals(_activeRefresh, refresh))
                    {
                        _activeRefresh = null;
                        if (refresh.SentAt is { } at)
                            RecordRequest(new(at, outcome ?? (token.IsCancellationRequested || !Online ? "cancelled" : "failed")));
                    }
                    cancellation = refresh.Cancellation;
                }
                await cancellation.ConfigureAwait(false);
            }
        }
    }

    private sealed class Refresh(CancellationToken cancellationToken)
    {
        internal CancellationTokenSource Source { get; } = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        internal CancellationTokenSource LikesSource { get; } = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        internal DateTimeOffset? SentAt { get; set; }
        internal Task Cancellation { get; set; } = Task.CompletedTask;
    }

    private Task<byte[]?> FetchPublicationAsync(Refresh refresh, string revision, string file, int maxBytes,
        Func<byte[], bool> accept, CancellationToken cancellationToken) =>
        _fetch(revision, file, maxBytes, accept, cancellationToken, send =>
        {
            lock (_gate)
            {
                // The mirror can start on a later continuation. Recheck consent at the transport boundary.
                if (!CanContinue(refresh))
                    throw new OperationCanceledException(cancellationToken);
                cancellationToken.ThrowIfCancellationRequested();
                return send();
            }
        });

    /// <summary>
    /// The 👍 counts the publishing workflow writes beside the snapshot. They change without a
    /// new snapshot, so they are read at main on every refresh, from the same hosts and in the same
    /// way. They only decorate the list and never decide a refresh: a missing or unreadable file
    /// gives no counts (an empty set), a download that fails or is cancelled keeps the counts read
    /// before (null).
    /// </summary>
    private async Task<IReadOnlyDictionary<string, Like>?> FetchLikesAsync(Refresh refresh, CancellationToken cancellationToken)
    {
        try
        {
            cancellationToken.ThrowIfCancellationRequested();
            var bytes = await FetchPublicationAsync(refresh, "main", "likes.json", MaxLikesBytes,
                data => Usable(() => ReadLikes(data)), cancellationToken).ConfigureAwait(false);
            return bytes is null ? new Dictionary<string, Like>(StringComparer.Ordinal) : ReadLikes(bytes);
        }
        catch (Exception error) when (error is JsonException or FormatException)
        {
            return new Dictionary<string, Like>(StringComparer.Ordinal);
        }
        catch (Exception error) when (error is HttpRequestException or IOException or OperationCanceledException)
        {
            return null;
        }
    }

    /// <summary>
    /// <c>{"schema_version": 1, "likes": {ID: {"count", "issue", "comment"}}}</c>: per entry, the
    /// number of 👍 on the comment the workflow posted for it, and where that comment is.
    /// </summary>
    internal static IReadOnlyDictionary<string, Like> ReadLikes(byte[] data)
    {
        if (data.Length > MaxLikesBytes)
            throw new FormatException("likes_limit");
        var root = CommunityContent.ParseObject(data);
        if (root.Count != 2 || CommunityContent.Integer(root, "schema_version") != 1 ||
            root["likes"] is not JsonObject entries || entries.Count > CommunityContent.MaxEntries)
            throw new FormatException("invalid_likes");
        var likes = new Dictionary<string, Like>(StringComparer.Ordinal);
        foreach (var (id, node) in entries)
        {
            if (!CommunityContent.IsId(id) || node is not JsonObject like || like.Count != 3)
                throw new FormatException("invalid_likes");
            var count = CommunityContent.Integer(like, "count");
            var issue = CommunityContent.Integer(like, "issue");
            var comment = CommunityContent.Integer64(like, "comment");
            if (count is < 0 or > MaxLikeCount || issue < 1 || comment is < 1 or > MaxComment)
                throw new FormatException("invalid_likes");
            likes.Add(id, new(count, issue, comment));
        }
        return likes;
    }

    internal Publication? Current() => ReadCache();

    /// <summary>
    /// Records a community request this process sent (the library fetch here; the GitHub
    /// sign-in, submission and issue-status requests through CommunityHandlers). The report
    /// states the most recently sent one.
    /// </summary>
    internal void RecordRequest(RequestRecord? record)
    {
        if (record is null)
            return;
        RequestRecord? seen;
        do
        {
            seen = Volatile.Read(ref _lastRequest);
            if (seen is not null && seen.At > record.At)
                return;
        }
        while (!ReferenceEquals(Interlocked.CompareExchange(ref _lastRequest, record, seen), seen));
    }

    internal Capture.DutyCommunityDiagnostics Diagnostics()
    {
        lock (_gate)
        {
            var last = Volatile.Read(ref _lastRequest);
            return new(!_disposed && settings.GetSetting(Enabled) == "true", _killSwitch(), last?.At, last?.Outcome);
        }
    }

    /// <summary>Returns a review candidate's status only if the cached revision still matches.</summary>
    internal string? ReviewStatus(string id, int revision)
    {
        var cache = ReadCache();
        return cache is not null && cache.Entries.TryGetValue(id, out var entry) &&
            CommunityContent.Integer(entry, "revision") == revision
            ? CommunityContent.String(entry, "status", 12) : null;
    }

    /// <summary>Resolves the current published entry to its workflow-owned like comment.</summary>
    // Serialize admission with SetOnline(false), but never hold the switch while
    // waiting for the response. A refreshed snapshot can also move the like target.
    internal Task<JsonObject>? StartLikeRequest(string id, Like expected, Func<Task<JsonObject>> send)
    {
        lock (_gate)
        {
            if (!Online || PublishedLike(id) is not { } current ||
                current.Issue != expected.Issue || current.Comment != expected.Comment)
                return null;
            return send();
        }
    }

    internal Like? PublishedLike(string id)
    {
        lock (_gate)
        {
            var cache = ReadCache();
            // The publisher keeps the original like comment when a later Issue revises the entry.
            return cache is not null && cache.Entries.TryGetValue(id, out var entry) &&
                CommunityContent.String(entry, "status", 12) != "withdrawn" &&
                _likes.TryGetValue(id, out var like) ? like : null;
        }
    }

    private JsonObject Response(string status, int offset = 0)
    {
        var cache = ReadCache();
        var entries = new JsonArray(cache?.Entries.Values.Skip(offset).Take(CommunityContent.PageSize)
            .Select(entry => entry.DeepClone()).ToArray() ?? []);
        var response = new JsonObject
        {
            ["status"] = status,
            ["online"] = Online,
            ["cached"] = cache is not null,
            ["entries"] = entries,
            ["next"] = entries.Count == CommunityContent.PageSize ? offset + entries.Count : null,
            ["generation"] = cache?.Generation ?? 0,
        };
        // The counts of the whole library ride on the first page only.
        if (offset == 0)
            response["likes"] = LikesOf(cache);
        return response;
    }

    /// <summary>The counts of entries this library lists: none for withdrawn or unknown IDs.</summary>
    private JsonObject LikesOf(Publication? cache)
    {
        IReadOnlyDictionary<string, Like> likes;
        lock (_gate)
            likes = _likes;
        var listed = new JsonObject();
        if (cache is null)
            return listed;
        foreach (var (id, like) in likes.OrderBy(pair => pair.Key, StringComparer.Ordinal))
        {
            if (cache.Entries.TryGetValue(id, out var entry) && entry["status"]?.GetValue<string>() != "withdrawn")
                listed[id] = new JsonObject { ["count"] = like.Count, ["issue"] = like.Issue, ["comment"] = like.Comment };
        }
        return listed;
    }

    private Publication? ReadCache()
    {
        lock (_gate)
        {
            if (_loaded || _disposed)
                return _cache;
            _loaded = true;
            if (repository.ReadCache() is not { } bytes)
                return null;
            try
            {
                _cache = ReadPublication(ReadPointer(bytes.Index), bytes.Snapshot);
            }
            catch (Exception error) when (error is JsonException or FormatException)
            {
                // A damaged local copy is discarded in memory until an explicit successful refresh.
            }
            return _cache;
        }
    }

    internal static PublicationPointer ReadPointer(byte[] data)
    {
        if (data.Length > 4096)
            throw new FormatException("index_limit");
        var index = CommunityContent.ParseObject(data);
        if (index.Count != 4 || CommunityContent.Integer(index, "schema_version") != 1 ||
            !index.ContainsKey("snapshot_commit") || !index.ContainsKey("snapshot_sha256"))
            throw new FormatException("invalid_index");
        var generation = CommunityContent.Integer(index, "generation");
        if (generation == 0 && index["snapshot_commit"] is null && index["snapshot_sha256"] is null)
            return new(null, "", 0);
        var commit = CommunityContent.String(index, "snapshot_commit", 40);
        var hash = CommunityContent.String(index, "snapshot_sha256", 64);
        if (generation < 1 || !IsLowerHex(commit, 40) || !IsLowerHex(hash, 64))
            throw new FormatException("invalid_index");
        return new(commit, hash, generation);
    }

    internal static Publication ReadPublication(PublicationPointer pointer, byte[] bytes)
    {
        if (pointer.Commit is null || bytes.Length > CommunityContent.MaxSnapshotBytes ||
            !Convert.ToHexString(SHA256.HashData(bytes)).Equals(pointer.Hash, StringComparison.OrdinalIgnoreCase))
            throw new FormatException("invalid_hash");
        var snapshot = CommunityContent.ParseObject(bytes);
        if (snapshot.Count != 3 || CommunityContent.Integer(snapshot, "schema_version") != 1 ||
            CommunityContent.Integer(snapshot, "generation") != pointer.Generation ||
            snapshot["entries"] is not JsonArray entries || entries.Count > CommunityContent.MaxEntries)
            throw new FormatException("invalid_snapshot");
        var byId = new Dictionary<string, JsonObject>(StringComparer.Ordinal);
        // An entry published before the publisher refused the characters CommunityContent.Refused
        // names stays valid as published, but this client neither shows nor installs it: it is
        // left out and links to it are dropped, as for a withdrawn entry. Any other failure,
        // a wrong hash or a broken link included, still rejects the whole snapshot.
        var skipped = new Dictionary<string, JsonObject>(StringComparer.Ordinal);
        foreach (var node in entries)
        {
            if (node is not JsonObject item)
                throw new FormatException("invalid_content");
            CommunityContent.ValidateAsPublished(item);
            var id = item["id"]!.GetValue<string>();
            var kept = CommunityContent.NewlyRefused(item) is null ? byId : skipped;
            if (byId.ContainsKey(id) || skipped.ContainsKey(id) || !kept.TryAdd(id, item))
                throw new FormatException("duplicate_id");
        }

        JsonObject? Target(JsonNode? link)
        {
            var linkId = link!.GetValue<string>();
            return byId.GetValueOrDefault(linkId) ?? skipped.GetValueOrDefault(linkId);
        }
        foreach (var item in byId.Values.Concat(skipped.Values))
        {
            if (item["links"]!.AsArray().Any(link => Target(link) is not { } target
                  || JsonNode.DeepEquals(item["type"], target["type"])))
                throw new FormatException("invalid_links");
        }
        foreach (var item in byId.Values)
        {
            var links = item["links"]!.AsArray();
            if (links.Any(link => skipped.ContainsKey(link!.GetValue<string>())))
                item["links"] = new JsonArray(links.Where(link => !skipped.ContainsKey(link!.GetValue<string>()))
                    .Select(link => link!.DeepClone()).ToArray());
        }
        return new(pointer.Commit, pointer.Hash, pointer.Generation, byId);
    }

    // A source can win the race with the cached publication or a newer one. If both replies
    // are unusable, the caller applies the same rule to the retained reply for diagnostics.
    private static string? PointerProblem(PublicationPointer pointer, Publication? previous)
    {
        if (pointer.Commit is null)
            return previous is null ? "empty" : "invalid_index";
        if (previous is null)
            return null;
        if (previous.Commit == pointer.Commit && previous.Hash == pointer.Hash)
            return previous.Generation == pointer.Generation ? null : "invalid_index";
        return pointer.Generation > previous.Generation ? null : "stale_mirror";
    }

    private static bool Usable<T>(Func<T> read, Func<T, bool>? accept = null)
    {
        try
        {
            var parsed = read();
            return accept is null || accept(parsed);
        }
        catch (Exception error) when (error is JsonException or FormatException)
        {
            return false;
        }
    }

    private static bool IsLowerHex(string value, int length) =>
        value.Length == length && value.All(c => c is >= '0' and <= '9' or >= 'a' and <= 'f');

    /// <summary>When a community request was sent and how it ended, as a status token.</summary>
    internal sealed record RequestRecord(DateTimeOffset At, string Outcome);
    internal sealed record PublicationPointer(string? Commit, string Hash, int Generation);
    /// <summary>An entry's 👍 count and the Issue comment that collects them.</summary>
    internal sealed record Like(int Count, int Issue, long Comment);
    internal sealed record Publication(string Commit, string Hash, int Generation, Dictionary<string, JsonObject> Entries);
}
