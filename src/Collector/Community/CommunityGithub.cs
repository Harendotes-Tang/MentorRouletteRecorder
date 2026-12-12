using System.Globalization;
using System.Net;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Speech;

namespace MentorRecorder.Collector.Community;

internal sealed class CommunityGithub(string dataDirectory, string? clientId = null,
    Func<HttpMethod, string, string?, HttpContent?, CancellationToken, Task<JsonObject>>? transport = null,
    TimeProvider? timeProvider = null, ISecretProtector? protector = null, string? actionsToken = null)
{
    private const string DeviceUrl = CommunityHttp.Github + "/login/device";
    private const string TokenUrl = CommunityHttp.Github + "/login/oauth/access_token";
    private const string Grant = "urn:ietf:params:oauth:grant-type:device_code";
    private const string IssueUrl = CommunityHttp.Api + "/issues";
    private const string ReactionGroups =
        "reactionGroups { content viewerHasReacted reactors(first: 1) { totalCount } }";
    private const string ReviewWorkflow = "publish-community-content.yml";
    private const long MaxRunId = 9_007_199_254_740_991;
    private const string ActionsTokenVariable = "MENTORRECORDER_COMMUNITY_ACTIONS_TOKEN";
    internal const string IssueMarker = "<!-- mentor-recorder:community-content:v1 -->";
    private readonly SpeechKeyStore _tokens = new(dataDirectory,
        protector ?? DpapiProtector.ForPurpose("MentorRecorder.community-github.v1"), "community-github.bin");
    private readonly object _gate = new();
    private readonly string? _clientId = clientId ?? ConfiguredClientId();
    private readonly string? _actionsToken = ConfiguredActionsToken(actionsToken);
    private readonly Func<HttpMethod, string, string?, HttpContent?, CancellationToken, Task<JsonObject>> _transport =
        transport ?? CommunityHttp.GithubAsync;
    private readonly TimeProvider _clock = timeProvider ?? TimeProvider.System;
    private ActiveRequest? _active;
    private DeviceGrant? _grant;
    private JsonObject? _account;
    private DateTimeOffset _likeRetryAt;
    private CommunityLibrary.RequestRecord? _lastRequest;

    internal bool Configured => _clientId is not null;
    internal bool ReviewConfigured => _actionsToken is not null;

    internal async Task<JsonObject> RequestAsync(string action, JsonObject payload, CancellationToken cancellationToken,
        CommunityLibrary? library = null)
    {
        if (transport is null && CommunityLibrary.KillSwitchSet(Environment.GetEnvironmentVariable)
            && action is not ("cancel" or "sign_out"))
            return Result("offline");
        cancellationToken.ThrowIfCancellationRequested();
        if (action == "review_info")
            return Result(ReviewConfigured ? "review_ready" : "review_unconfigured");
        ActiveRequest request;
        lock (_gate)
        {
            if (action is "cancel" or "sign_out")
                return EndAuthorization(action == "sign_out");
            if (_active is not null)
                return Result("auth_busy");
            request = _active = new(action);
            if (action == "sign_in")
                _grant = null;
        }
        string? outcome = null;
        try
        {
            var result = await RunAsync(action, payload, request, cancellationToken, library).ConfigureAwait(false);
            outcome = result["status"]?.GetValue<string>();
            return result;
        }
        catch (FormatException error)
        {
            outcome = error.Message;
            throw;
        }
        finally
        {
            lock (_gate)
            {
                if (ReferenceEquals(_active, request))
                    _active = null;
            }
            // Only a request that reached the network is reported (docs/privacy-boundary.md §8.7).
            if (request.SentAt is { } at)
                Volatile.Write(ref _lastRequest, new CommunityLibrary.RequestRecord(at,
                    outcome ?? (cancellationToken.IsCancellationRequested ? "cancelled" : "failed")));
        }
    }

    /// <summary>The most recent request of this kind that was sent, for the diagnostics report.</summary>
    internal CommunityLibrary.RequestRecord? LastRequest => Volatile.Read(ref _lastRequest);

    private async Task<JsonObject> RunAsync(string action, JsonObject payload, ActiveRequest request,
        CancellationToken cancellationToken, CommunityLibrary? library)
    {
        if (action is "review_dispatch" or "review_run")
            return await ReviewAsync(action, payload, library, request, cancellationToken).ConfigureAwait(false);

        try
        {
            if (action == "issue_status")
                return await IssueStatusAsync(request, CommunityContent.Integer(payload, "issue"), cancellationToken)
                    .ConfigureAwait(false);
            if (_clientId is null)
                return Result("app_not_configured");

            return action switch
            {
                "sign_in" => await StartAsync(request, cancellationToken).ConfigureAwait(false),
                "poll" => await PollAsync(request, cancellationToken).ConfigureAwait(false),
                "account" => await AccountAsync(request, cancellationToken).ConfigureAwait(false),
                "submit" => await SubmitAsync(payload, request, cancellationToken).ConfigureAwait(false),
                "like_state" or "like_set" => await LikeAsync(action, payload, library, request, cancellationToken)
                    .ConfigureAwait(false),
                _ => throw new FormatException("invalid_action"),
            };
        }
        catch (CommunityHttp.RateLimited error) when (action is "like_state" or "like_set")
        {
            _likeRetryAt = error.RetryAt;
            return Result("like_rate_limited");
        }
        catch (Exception error) when (action == "submit" && request.Posted &&
            error is (FormatException or System.Text.Json.JsonException))
        {
            // GitHub may have created the Issue even when its reply cannot identify it.
            return Result("submit_unconfirmed");
        }
        catch (Exception error) when (error is HttpRequestException or IOException or UnauthorizedAccessException
            or System.Security.Cryptography.CryptographicException ||
            error is OperationCanceledException && !cancellationToken.IsCancellationRequested)
        {
            lock (_gate)
            {
                if (request.Superseded && action is ("sign_in" or "poll" or "account"))
                    return Result("cancelled");
                if (!request.Superseded && error is HttpRequestException { StatusCode: HttpStatusCode.Unauthorized })
                {
                    if (action is "account" or "submit" or "like_state" or "like_set")
                        return ClearAccount();
                    if (action == "poll")
                    {
                        _grant = null;
                        return Result("authorization_denied");
                    }
                }
            }
            // A submission that failed before its issue was posted (the token refresh or the
            // account lookup) created nothing on GitHub; one that failed after may have.
            if (action == "submit")
                return Result(request.Posted ? "submit_unconfirmed" : "submit_not_sent");
            if (action == "like_set" && request.Posted)
                return Result("like_unconfirmed");
            return Result("temporarily_unavailable");
        }
    }

    /// <summary>Reads or sets the signed-in player's reaction on the verified publication comment.</summary>
    private async Task<JsonObject> LikeAsync(string action, JsonObject payload, CommunityLibrary? library,
        ActiveRequest request, CancellationToken token)
    {
        var id = CommunityContent.String(payload, "id", 36);
        if (!CommunityContent.IsId(id))
            throw new FormatException("invalid_id");
        bool? desired = action == "like_set" ? CommunityContent.Boolean(payload, "liked") : null;
        if (library?.Online != true)
            return Result("offline");
        if (_clock.GetUtcNow() < _likeRetryAt)
            return Result("like_rate_limited");
        if (library.PublishedLike(id) is not { } like)
            return Result("like_unavailable");
        var target = new LikeTarget(library, id, like);
        var access = await AccessAsync(request, token, target).ConfigureAwait(false);
        if (access is null)
            return Result(library.Online ? "signed_out" : "offline");

        JsonObject comment;
        try
        {
            Task<JsonObject>? lookup;
            lock (_gate)
            {
                if (request.Superseded)
                    return Result("signed_out");
                lookup = target.Start(() => Send(request, HttpMethod.Get,
                    IssueUrl + "/comments/" + like.Comment.ToString(CultureInfo.InvariantCulture), access, null, token));
            }
            if (lookup is null)
                return Result(library.Online ? "like_unavailable" : "offline");
            comment = await lookup.ConfigureAwait(false);
        }
        catch (HttpRequestException error) when (error.StatusCode is HttpStatusCode.NotFound or HttpStatusCode.Gone)
        {
            return Result("like_unavailable");
        }
        var expectedIssue = IssueUrl + "/" + like.Issue.ToString(CultureInfo.InvariantCulture);
        if (CommunityContent.Integer64(comment, "id") != like.Comment ||
            CommunityContent.String(comment, "issue_url", 200) != expectedIssue ||
            comment["user"] is not JsonObject author ||
            CommunityContent.String(author, "login", 64) != "github-actions[bot]" ||
            CommunityContent.String(comment, "body", 4096, multiline: true, legacy: true)
                .Split('\n', 2)[0].TrimEnd('\r') != $"<!-- mr-community-like:{id} -->")
            return Result("like_unavailable");
        var node = CommunityContent.String(comment, "node_id", 100);
        if (node.Length == 0 || !node.All(c => char.IsAsciiLetterOrDigit(c) || c is '_' or '-' or '='))
            return Result("like_unavailable");

        var field = desired switch { true => "addReaction", false => "removeReaction", null => "node" };
        var query = desired is null
            ? "query($id: ID!) { node(id: $id) { ... on IssueComment { " + ReactionGroups + " } } }"
            : "mutation($id: ID!) { " + field + "(input: {subjectId: $id, content: THUMBS_UP}) { " + ReactionGroups + " } }";
        Task<JsonObject>? pending;
        lock (_gate)
        {
            if (request.Superseded)
                return Result("signed_out");
            pending = target.Start(() =>
            {
                request.Posted = desired is not null;
                return Send(request, HttpMethod.Post, CommunityHttp.GraphQl, access, CommunityHttp.Json(new JsonObject
                {
                    ["query"] = query,
                    ["variables"] = new JsonObject { ["id"] = node },
                }), token);
            });
        }
        if (pending is null)
            return Result(library.Online ? "like_unavailable" : "offline");
        try
        {
            var reply = await pending.ConfigureAwait(false);
            if (request.Superseded)
                return Result("signed_out");
            if (reply["errors"] is JsonArray errors && errors.OfType<JsonObject>().Any(error =>
                error["type"] is JsonValue type && type.TryGetValue<string>(out var name) && name == "RATE_LIMITED"))
            {
                _likeRetryAt = _clock.GetUtcNow().AddMinutes(1);
                return Result("like_rate_limited");
            }
            return ParseLike(reply, field, like.Comment, desired);
        }
        catch (Exception error) when (error is System.Text.Json.JsonException or FormatException)
        {
            return Result(desired is null ? "temporarily_unavailable" : "like_unconfirmed");
        }
    }

    private static JsonObject ParseLike(JsonObject reply, string field, long comment, bool? desired)
    {
        var failure = desired is null ? "temporarily_unavailable" : "like_unconfirmed";
        if (reply["errors"] is JsonArray { Count: > 0 } || reply["data"] is not JsonObject data ||
            data[field] is not JsonObject subject || subject["reactionGroups"] is not JsonArray groups)
            return Result(failure);
        var thumbs = groups.OfType<JsonObject>().FirstOrDefault(group =>
            group["content"] is JsonValue value && value.TryGetValue<string>(out var name) && name == "THUMBS_UP");
        var count = 0;
        var liked = false;
        if (thumbs is not null && (thumbs["reactors"] is not JsonObject reactors ||
            reactors["totalCount"] is not JsonValue total || !total.TryGetValue<int>(out count) || count < 0 ||
            thumbs["viewerHasReacted"] is not JsonValue viewer || !viewer.TryGetValue<bool>(out liked)))
            return Result(failure);
        if (desired is bool target && liked != target)
            return Result(failure);
        return new JsonObject
        {
            ["status"] = "like_ready", ["liked"] = liked,
            ["count"] = Math.Min(count, CommunityLibrary.MaxLikeCount), ["comment"] = comment,
        };
    }

    /// <summary>Runs the fixed public repository's review workflow with the separate Actions credential.</summary>
    private async Task<JsonObject> ReviewAsync(string action, JsonObject payload, CommunityLibrary? library,
        ActiveRequest request, CancellationToken cancellationToken)
    {
        if (_actionsToken is null)
            return Result("review_unconfigured");

        try
        {
            if (action == "review_run")
            {
                var runId = CommunityContent.Integer64(payload, "workflow_run_id");
                if (runId is <= 0 or > MaxRunId)
                    throw new FormatException("invalid_workflow_run_id");
                var run = await Send(request, HttpMethod.Get,
                    CommunityHttp.ActionsApi + "/runs/" + runId.ToString(CultureInfo.InvariantCulture),
                    _actionsToken, null, cancellationToken).ConfigureAwait(false);
                if (CommunityContent.Integer64(run, "id") != runId ||
                    CommunityContent.String(run, "path", 160) != ".github/workflows/" + ReviewWorkflow)
                    return Result("review_unavailable");
                if (CommunityContent.String(run, "status", 32) != "completed")
                    return Result("review_pending");
                return Result(CommunityContent.String(run, "conclusion", 32) == "success"
                    ? "review_succeeded" : "review_failed");
            }

            var id = CommunityContent.String(payload, "id", 36);
            var revision = CommunityContent.Integer(payload, "revision");
            var target = CommunityContent.String(payload, "target_status", 12);
            if (!CommunityContent.IsId(id) || revision < 1 || target is not ("community" or "verified"))
                return Result("review_invalid");
            if (library?.Online != true)
                return Result("offline");
            var current = library.ReviewStatus(id, revision);
            if (current is null)
                return Result("review_stale");
            if (current is not ("community" or "verified") || current == target)
                return Result("review_invalid");

            var dispatch = await Send(request, HttpMethod.Post,
                CommunityHttp.ActionsApi + "/workflows/" + ReviewWorkflow + "/dispatches", _actionsToken,
                CommunityHttp.Json(new JsonObject
                {
                    ["ref"] = "main",
                    ["inputs"] = new JsonObject
                    {
                        ["content_id"] = id, ["revision"] = revision.ToString(CultureInfo.InvariantCulture),
                        ["status"] = target,
                    },
                }), cancellationToken).ConfigureAwait(false);
            var acceptedRun = CommunityContent.Integer64(dispatch, "workflow_run_id");
            return acceptedRun is > 0 and <= MaxRunId
                ? new JsonObject { ["status"] = "review_queued", ["workflow_run_id"] = acceptedRun }
                : Result("review_unconfirmed");
        }
        catch (HttpRequestException error) when (action == "review_run" && error.StatusCode == HttpStatusCode.NotFound)
        {
            // The dispatch may already have returned the run ID while Actions is still exposing it.
            return Result("review_unavailable");
        }
        catch (HttpRequestException error) when (error.StatusCode is HttpStatusCode.Unauthorized or
            HttpStatusCode.Forbidden or HttpStatusCode.NotFound)
        {
            return Result("review_denied");
        }
        catch (HttpRequestException error) when (error.StatusCode is HttpStatusCode.BadRequest or
            HttpStatusCode.UnprocessableEntity)
        {
            return Result("review_invalid");
        }
        catch (Exception error) when (error is HttpRequestException or IOException ||
            (request.SentAt is not null && error is (FormatException or System.Text.Json.JsonException)) ||
            (error is OperationCanceledException && !cancellationToken.IsCancellationRequested))
        {
            return Result(action == "review_dispatch" && request.SentAt is not null
                ? "review_unconfirmed" : "review_unavailable");
        }
    }

    private static string? ConfiguredActionsToken(string? supplied)
    {
        var token = supplied ?? Environment.GetEnvironmentVariable(ActionsTokenVariable);
        return token is { Length: > 11 and <= 256 } && token.StartsWith("github_pat_", StringComparison.Ordinal)
            && token.All(c => char.IsAsciiLetterOrDigit(c) || c == '_') ? token : null;
    }

    // Called under _gate. A superseded auth request can finish its network call independently
    // of a new authorization, but only the current request may publish its result.
    private JsonObject EndAuthorization(bool signOut)
    {
        _grant = null;
        if (_active is { } request && (signOut || request.Action is ("sign_in" or "poll")))
        {
            request.Superseded = true;
            if (request.Action is "sign_in" or "poll" or "account")
                _active = null;
        }
        return signOut ? ClearAccount() : Result("cancelled");
    }

    private JsonObject ClearAccount()
    {
        _account = null;
        try
        {
            _tokens.Clear();
            return Result("signed_out");
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            return Result("temporarily_unavailable");
        }
    }

    private async Task<JsonObject> StartAsync(ActiveRequest request, CancellationToken token)
    {
        var response = await FormAsync(request, DeviceUrl + "/code", token).ConfigureAwait(false);
        lock (_gate)
        {
            if (request.Superseded)
                return Result("cancelled");
            token.ThrowIfCancellationRequested();
            var interval = Math.Clamp(CommunityContent.Integer(response, "interval"), 5, 120);
            var expiresIn = Math.Clamp(CommunityContent.Integer(response, "expires_in"), 1, 1800);
            var now = _clock.GetUtcNow();
            _grant = new(CommunityContent.String(response, "device_code", 512),
                CommunityContent.String(response, "user_code", 32), now.AddSeconds(expiresIn), now.AddSeconds(interval), interval);
            return GrantState(_grant);
        }
    }

    private async Task<JsonObject> PollAsync(ActiveRequest request, CancellationToken token)
    {
        DeviceGrant grant;
        DateTimeOffset now;
        lock (_gate)
        {
            if (request.Superseded)
                return Result("cancelled");
            if (_grant is null)
                return Result("signed_out");
            now = _clock.GetUtcNow();
            var expired = _grant.PendingCredentials is { } pending
                ? pending.Expires <= now.ToUnixTimeSeconds()
                : now >= _grant.Expires;
            if (expired)
            {
                _grant = null;
                return Result("device_expired");
            }
            if (now < _grant.NextPoll)
                return GrantState(_grant);
            grant = _grant = _grant with { NextPoll = now.AddSeconds(_grant.Interval) };
        }

        var credentials = grant.PendingCredentials;
        if (credentials is null)
        {
            var response = await FormAsync(request, TokenUrl, token, ("grant_type", Grant), ("device_code", grant.Code))
                .ConfigureAwait(false);
            lock (_gate)
            {
                if (request.Superseded)
                    return Result("cancelled");
                token.ThrowIfCancellationRequested();
                var error = response["error"]?.GetValue<string>();
                if (error == "authorization_pending")
                    return GrantState(grant);
                if (error == "slow_down")
                {
                    _grant = grant with { Interval = grant.Interval + 5, NextPoll = now.AddSeconds(grant.Interval + 5) };
                    return GrantState(_grant);
                }
                if (error is not null)
                {
                    _grant = null;
                    return Result(error == "expired_token" ? "device_expired" : "authorization_denied");
                }
                // GitHub has consumed the device code. A retry can read /user again using this
                // provisional in-memory token, as long as this authorization is still current.
                credentials = ParseToken(response);
                _grant = grant with { PendingCredentials = credentials };
            }
        }

        var account = await FetchAccountAsync(request, credentials.Access, token).ConfigureAwait(false);
        lock (_gate)
        {
            if (request.Superseded)
                return Result("cancelled");
            token.ThrowIfCancellationRequested();
            SaveToken(credentials);
            _account = account;
            _grant = null;
            return SignedIn(account);
        }
    }

    private async Task<JsonObject> AccountAsync(ActiveRequest request, CancellationToken token)
    {
        var access = await AccessAsync(request, token).ConfigureAwait(false);
        lock (_gate)
        {
            if (request.Superseded)
                return Result("cancelled");
            if (access is null)
                return Result("signed_out");
            if (_account is not null)
                return SignedIn(_account);
        }

        var account = await FetchAccountAsync(request, access, token).ConfigureAwait(false);
        lock (_gate)
        {
            if (request.Superseded)
                return Result("cancelled");
            _account = account;
            return SignedIn(account);
        }
    }

    private async Task<JsonObject> FetchAccountAsync(ActiveRequest request, string access, CancellationToken token)
    {
        var user = await Send(request, HttpMethod.Get, "https://api.github.com/user", access, null, token)
            .ConfigureAwait(false);
        return new JsonObject
        {
            ["login"] = CommunityContent.String(user, "login", 39),
            ["id"] = CommunityContent.Integer64(user, "id"),
        };
    }

    private async Task<JsonObject> SubmitAsync(JsonObject payload, ActiveRequest request, CancellationToken token)
    {
        var body = BuildIssueBody(payload);
        var access = await AccessAsync(request, token).ConfigureAwait(false);
        bool known;
        lock (_gate)
        {
            if (request.Superseded || access is null)
                return Result("signed_out");
            known = _account is not null;
        }
        // After a Collector restart the stored token is valid but the account is not yet known.
        var fetched = known ? null : await FetchAccountAsync(request, access, token).ConfigureAwait(false);
        Task<JsonObject> submission;
        lock (_gate)
        {
            if (request.Superseded)
                return Result("signed_out");
            _account ??= fetched;
            if (_account is null)
                return Result("signed_out");
            if (CommunityContent.Integer64(payload, "author_id") != CommunityContent.Integer64(_account, "id"))
                return Result("account_changed");
            request.Posted = true;
            submission = Send(request, HttpMethod.Post, IssueUrl, access, CommunityHttp.Json(new JsonObject
            {
                ["title"] = "MentorRecorder community contribution",
                ["body"] = body,
            }), token);
        }
        var issue = await submission.ConfigureAwait(false);
        var number = CommunityContent.Integer(issue, "number");
        return number > 0 ? new JsonObject { ["status"] = "submitted", ["issue"] = number }
            : Result("submit_unconfirmed");
    }

    internal static string BuildIssueBody(JsonObject payload)
    {
        var license = CommunityContent.String(payload, "license", 20);
        if (!CommunityContent.IsLicense(license) || !CommunityContent.Boolean(payload, "consent") ||
            payload["items"] is not JsonArray items || items.Count is < 1 or > CommunityContent.MaxBatch)
            throw new FormatException("invalid_submission");
        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var item in items)
        {
            if (item is not JsonObject draft)
                throw new FormatException("invalid_content");
            CommunityContent.Validate(draft);
            if (!seen.Add(draft["id"]!.GetValue<string>()))
                throw new FormatException("duplicate_id");
        }
        var bases = CommunityWorkspace.Object(payload, "base_revisions");
        foreach (var basis in bases)
        {
            if (!seen.Contains(basis.Key) || CommunityContent.Integer(bases, basis.Key) < 1)
                throw new FormatException("invalid_source_revision");
        }
        var body = IssueBlock(new JsonObject
        {
            ["schema_version"] = 1,
            ["license"] = license,
            ["consent"] = true,
            ["items"] = items.DeepClone(),
            ["base_revisions"] = bases.DeepClone(),
        });
        if (body.Length > CommunityContent.MaxSubmissionBytes)
            throw new FormatException("submission_size");
        return body;
    }

    /// <summary>
    /// The Issue block in which an author withdraws published entries (Withdrawal in
    /// contracts/community-content-v1.schema.json): 1 to 20 stable IDs, each once. The workflow
    /// marks them withdrawn when the Issue's GitHub account published every one of them.
    /// </summary>
    internal static string BuildWithdrawalBody(JsonObject payload)
    {
        if (payload["withdraw"] is not JsonArray ids || ids.Count is < 1 or > CommunityContent.MaxBatch)
            throw new FormatException("invalid_withdrawal");
        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var node in ids)
        {
            if (node is not JsonValue value || !value.TryGetValue<string>(out var id) || !CommunityContent.IsId(id) ||
                !seen.Add(id))
                throw new FormatException("invalid_withdrawal");
        }
        return IssueBlock(new JsonObject { ["schema_version"] = 1, ["withdraw"] = ids.DeepClone() });
    }

    // Compact JSON with an ASCII-escaped representation prevents embedded newlines/fences
    // from altering the structural framing. GitHub takes the issue author from its session.
    private static string IssueBlock(JsonObject data) => IssueMarker + "\n\n```json\n" + data.ToJsonString() + "\n```";

    private async Task<JsonObject> IssueStatusAsync(ActiveRequest request, int issue, CancellationToken token)
    {
        if (issue < 1)
            throw new FormatException("invalid_issue");
        var record = await Send(request, HttpMethod.Get,
            IssueUrl + "/" + issue.ToString(CultureInfo.InvariantCulture), null, null, token).ConfigureAwait(false);
        if (record["body"] is not JsonValue body || !body.TryGetValue<string>(out var issueBody) ||
            !issueBody.Contains(IssueMarker, StringComparison.Ordinal))
            return Result("invalid_issue");
        var labels = record["labels"]?.AsArray().Select(label => label?["name"]?.GetValue<string>()).ToHashSet();
        var status = labels switch
        {
            not null when labels.Contains("community-failed") || labels.Contains("community-classification") => "processing_failed",
            // Every item repeated text already in the library, so nothing new was published.
            not null when labels.Contains("community-duplicate") => "duplicate",
            // An author's withdrawal went through: its entries are marked withdrawn.
            not null when labels.Contains("community-withdrawn") => "withdrawn",
            not null when labels.Contains("community-published") => "published",
            _ when record["state"]?.GetValue<string>() == "closed" => "closed",
            _ => "processing",
        };
        return new JsonObject { ["status"] = status, ["issue"] = issue };
    }

    private sealed record LikeTarget(CommunityLibrary Library, string Id, CommunityLibrary.Like Comment)
    {
        internal Task<JsonObject>? Start(Func<Task<JsonObject>> send) => Library.StartLikeRequest(Id, Comment, send);
    }

    private async Task<string?> AccessAsync(ActiveRequest request, CancellationToken token, LikeTarget? like = null)
    {
        string? stored;
        lock (_gate)
        {
            if (request.Superseded)
                return null;
            stored = _tokens.Read(_clientId);
        }
        if (stored is null || JsonNode.Parse(stored) is not JsonObject saved)
            return null;
        if (saved["expires"]!.GetValue<long>() > _clock.GetUtcNow().ToUnixTimeSeconds() + 60)
            return CommunityContent.String(saved, "access", 1024);
        if (saved["refresh"]?.GetValue<string>() is not { Length: > 0 } refresh)
            return null;
        Task<JsonObject> Refresh() =>
            FormAsync(request, TokenUrl, token, ("grant_type", "refresh_token"), ("refresh_token", refresh));
        Task<JsonObject>? pending;
        lock (_gate)
        {
            if (request.Superseded)
                return null;
            pending = like is null ? Refresh() : like.Start(Refresh);
        }
        if (pending is null)
            return null;
        var response = await pending.ConfigureAwait(false);
        lock (_gate)
        {
            if (request.Superseded)
                return null;
            if (response["error"] is not null)
            {
                _tokens.Clear();
                _account = null;
                return null;
            }
            var credentials = ParseToken(response);
            SaveToken(credentials);
            return credentials.Access;
        }
    }

    private Credentials ParseToken(JsonObject response)
    {
        var access = CommunityContent.String(response, "access_token", 1024);
        var expires = response["expires_in"]?.GetValue<int>() ?? int.MaxValue;
        var refresh = response["refresh_token"] is null ? "" : CommunityContent.String(response, "refresh_token", 1024);
        return new(access, refresh, _clock.GetUtcNow().AddSeconds(expires).ToUnixTimeSeconds());
    }

    private void SaveToken(Credentials credentials) => _tokens.Write(_clientId!, new JsonObject
    {
        ["access"] = credentials.Access,
        ["refresh"] = credentials.Refresh,
        ["expires"] = credentials.Expires,
    }.ToJsonString());

    private Task<JsonObject> FormAsync(ActiveRequest request, string url, CancellationToken token,
        params (string Key, string Value)[] parts)
    {
        var fields = parts.Select(part => KeyValuePair.Create(part.Key, part.Value)).Prepend(KeyValuePair.Create("client_id", _clientId!));
        return Send(request, HttpMethod.Post, url, null, new FormUrlEncodedContent(fields), token);
    }

    // Every GitHub request goes through here, so the request knows that and when it was sent.
    private Task<JsonObject> Send(ActiveRequest request, HttpMethod method, string url, string? access,
        HttpContent? content, CancellationToken token)
    {
        request.SentAt = _clock.GetUtcNow();
        return _transport(method, url, access, content, token);
    }

    private static string? ConfiguredClientId()
    {
        var value = Environment.GetEnvironmentVariable("MENTORRECORDER_COMMUNITY_CLIENT_ID");
        return value is { Length: >= 10 and <= 64 } && value.All(char.IsAsciiLetterOrDigit) ? value : null;
    }

    private static JsonObject GrantState(DeviceGrant grant) => new()
    {
        ["status"] = "authorizing",
        ["user_code"] = grant.UserCode,
        ["interval"] = grant.Interval,
    };

    private static JsonObject Result(string status) => new() { ["status"] = status };

    private static JsonObject SignedIn(JsonObject account) => new()
    {
        ["status"] = "signed_in",
        ["account"] = account.DeepClone(),
    };

    private sealed class ActiveRequest(string action)
    {
        internal string Action { get; } = action;
        internal bool Superseded { get; set; }
        // When this request last reached the network, and whether its issue POST has started.
        internal DateTimeOffset? SentAt { get; set; }
        internal bool Posted { get; set; }
    }

    private sealed record Credentials(string Access, string Refresh, long Expires);
    private sealed record DeviceGrant(string Code, string UserCode, DateTimeOffset Expires, DateTimeOffset NextPoll, int Interval)
    {
        internal Credentials? PendingCredentials { get; init; }
    }
}
