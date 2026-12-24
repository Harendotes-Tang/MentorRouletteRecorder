using static MentorRecorder.Collector.UnitTests.CommunityTestData;
using System.Net;
using System.Text;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Community;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Speech;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.UnitTests;

public sealed class CommunityLibraryTests
{
    private const string NoteId = "3bdf068a-1753-4c27-b9de-adfae2d048f8";
    private const string MacroId = "241ff32e-2e0f-4730-9f70-558a9308297b";

    // likes.json is read at main on every refresh, also when the snapshot is unchanged. Its counts
    // decorate the first page for listed entries only; a broken file shows none and a failed
    // download keeps the last ones, and neither changes the library's status.
    [Fact]
    public async Task RefreshReadsLikesBesideTheSnapshotWithoutDependingOnThem()
    {
        using var fixture = new TestDatabase();
        var settings = new SettingsRepository(fixture.Database, fixture.Clock);
        var withdrawn = Published(Draft(MacroId, "macro", "/p Gone"), 2);
        withdrawn["status"] = "withdrawn";
        var (index, bytes) = Publication(1, Published(Draft(NoteId, "reminder", "Liked text"), 1), withdrawn);
        var clock = new TestTime();
        JsonObject Like(int count, long comment) => new() { ["count"] = count, ["issue"] = 53, ["comment"] = comment };
        string Likes(int count) => new JsonObject { ["schema_version"] = 1, ["likes"] = new JsonObject
            { [NoteId] = Like(count, 2_400_000_101L), [MacroId] = Like(4, 2_400_000_102L) } }.ToJsonString();
        object served = Likes(12);
        var library = new CommunityLibrary(new CommunityRepository(fixture.Database), settings, (_, file, _, _, _, _) =>
        {
            if (file != "likes.json")
                return Task.FromResult<byte[]?>(file == "index.json" ? index : bytes);
            if (served is Exception error)
                throw error;
            if (served is CancellationTokenSource stop)
                stop.Cancel();
            return served is CancellationTokenSource cancelled ? Task.FromCanceled<byte[]?>(cancelled.Token)
                : Task.FromResult(served is string text ? Encoding.UTF8.GetBytes(text) : null);
        }, clock, killSwitch: () => false);
        JsonNode? LikesOf(JsonObject result) => result["likes"];
        async Task<JsonObject> Refresh(object reply, CancellationToken token = default)
        {
            served = reply;
            clock.Now = clock.Now.AddMinutes(5);
            var result = await library.RefreshAsync(token);
            Assert.Equal("ready", Status(result));
            return result;
        }

        library.SetOnline(true);
        var first = await Refresh(Likes(12));
        Assert.Equal($$$"""{"{{{NoteId}}}":{"count":12,"issue":53,"comment":2400000101}}""", LikesOf(first)!.ToJsonString());
        Assert.Equal(13, LikesOf(await Refresh(Likes(13)))![NoteId]!["count"]!.GetValue<int>());
        Assert.Equal(13, LikesOf(await Refresh(new HttpRequestException()))![NoteId]!["count"]!.GetValue<int>());
        // Cancelled while likes.json downloads, the refresh still ends "ready" and keeps the counts.
        using var cancel = new CancellationTokenSource();
        Assert.Equal(13, LikesOf(await Refresh(cancel, cancel.Token))![NoteId]!["count"]!.GetValue<int>());
        Assert.Empty(LikesOf(await Refresh("""{"schema_version":1,"likes":{"x":{}}}"""))!.AsObject());
        await Assert.ThrowsAsync<InvalidOperationException>(() => Refresh(new InvalidOperationException("unexpected transport failure")));
        Assert.Empty(LikesOf(await Refresh(Likes(-1)))!.AsObject());
        Assert.Equal(7, LikesOf(await Refresh(Likes(7)))![NoteId]!["count"]!.GetValue<int>());
        Assert.Empty(LikesOf(await Refresh(new object()))!.AsObject());
        Assert.Null(library.Browse(offset: 40)["likes"]);
    }

    [Fact]
    public async Task NativeLikesRequireTheVerifiedCommentAndSetOnlyThisAccountsReaction()
    {
        using var fixture = new TestDatabase();
        const long comment = 2_400_000_101L;
        const string client = "publicClientId", access = "ghu_fixture";
        // A new Issue revised the same entry. Its like comment still belongs to the original Issue, #53.
        var revised = Published(Draft(NoteId, "reminder", "Edited text"), 2);
        revised["issue"] = 64;
        var (index, bytes) = Publication(2, revised);
        var likes = Encoding.UTF8.GetBytes(new JsonObject { ["schema_version"] = 1, ["likes"] = new JsonObject
            { [NoteId] = new JsonObject { ["count"] = 3, ["issue"] = 53, ["comment"] = comment } } }.ToJsonString());
        var clock = new TestTime();
        var library = new CommunityLibrary(new CommunityRepository(fixture.Database),
            new SettingsRepository(fixture.Database, fixture.Clock), (_, file, _, _, _, _) =>
                Task.FromResult<byte[]?>(file == "index.json" ? index : file == "likes.json" ? likes : bytes),
            clock, killSwitch: () => false);
        library.SetOnline(true);
        Assert.Equal("ready", Status(await library.RefreshAsync(default)));

        var protector = new TestProtector();
        var directory = Path.GetDirectoryName(fixture.Path)!;
        var tokens = new SpeechKeyStore(directory, protector, "community-github.bin");
        var remoteComment = new JsonObject
        {
            ["id"] = comment, ["issue_url"] = CommunityHttp.Api + "/issues/53",
            ["user"] = new JsonObject { ["login"] = "github-actions[bot]" },
            ["body"] = $"<!-- mr-community-like:{NoteId} -->\n点赞", ["node_id"] = "IC_test-001",
        };
        var reactions = new List<string>();
        var liked = false;
        var others = 3;
        var throttle = true;
        var network = 0;
        var writing = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var finishWrite = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var github = new CommunityGithub(directory, client, timeProvider: clock, protector: protector,
            actionsToken: "github_pat_fixture", transport: async (method, url, token, body, ct) =>
            {
                ++network;
                Assert.Equal(access, token);
                if (method == HttpMethod.Get)
                {
                    Assert.Equal(CommunityHttp.Api + "/issues/comments/2400000101", url);
                    if (throttle) throw new CommunityHttp.RateLimited(clock.Now.AddMinutes(2));
                    return remoteComment;
                }
                Assert.Equal(HttpMethod.Post, method);
                Assert.Equal(CommunityHttp.GraphQl, url);
                using var content = body!;
                var payload = JsonNode.Parse(await content.ReadAsStringAsync(ct))!;
                Assert.Equal("IC_test-001", payload["variables"]!["id"]!.GetValue<string>());
                var query = payload["query"]!.GetValue<string>();
                Assert.Contains("viewerHasReacted", query);
                var field = query.Contains("addReaction") ? "addReaction" :
                    query.Contains("removeReaction") ? "removeReaction" : "node";
                reactions.Add(field);
                if (field != "node")
                {
                    Assert.Contains("content: THUMBS_UP", query);
                    if (field == "addReaction" && !liked && !writing.Task.IsCompleted)
                    {
                        writing.SetResult();
                        await finishWrite.Task.WaitAsync(ct);
                    }
                    liked = field == "addReaction";
                }
                return new JsonObject { ["data"] = new JsonObject { [field] = new JsonObject
                {
                    ["reactionGroups"] = new JsonArray(new JsonObject
                    {
                        ["content"] = "THUMBS_UP", ["viewerHasReacted"] = liked,
                        ["reactors"] = new JsonObject { ["totalCount"] = others + (liked ? 1 : 0) },
                    }),
                } } };
            });

        Task<JsonObject> Request(bool? desired = null)
        {
            var payload = new JsonObject { ["id"] = NoteId };
            if (desired is { } target) payload["liked"] = target;
            return github.RequestAsync(desired is null ? "like_state" : "like_set", payload, default, library);
        }
        void Check(JsonObject result, bool expected, int count)
        {
            Assert.Equal("like_ready", Status(result));
            Assert.Equal(expected, result["liked"]!.GetValue<bool>());
            Assert.Equal(count, result["count"]!.GetValue<int>());
            Assert.Equal(comment, result["comment"]!.GetValue<long>());
        }

        Assert.Equal("signed_out", Status(await Request(true)));
        Assert.Equal(0, network);
        tokens.Write(client, $$"""{"access":"{{access}}","expires":{{clock.Now.AddDays(1).ToUnixTimeSeconds()}}}""");
        Assert.Equal("like_rate_limited", Status(await Request(true)));
        throttle = false;
        Assert.Equal("like_rate_limited", Status(await Request()));
        Assert.Equal(1, network);
        clock.Now = clock.Now.AddMinutes(3);
        Check(await Request(), false, 3);
        var adding = Request(true);
        await writing.Task.WaitAsync(TimeSpan.FromSeconds(5));
        try
        {
            Assert.Equal("auth_busy", Status(await Request(false)));
            ++others;
        }
        finally { finishWrite.TrySetResult(); }
        Check(await adding, true, 5);
        Check(await Request(true), true, 5);
        Check(await Request(false), false, 4);
        Check(await Request(false), false, 4);
        remoteComment["issue_url"] = CommunityHttp.Api + "/issues/64";
        Assert.Equal("like_unavailable", Status(await Request(true)));
        remoteComment["issue_url"] = CommunityHttp.Api + "/issues/53";
        remoteComment["body"] = "<!-- mr-community-like:different-entry -->";
        Assert.Equal("like_unavailable", Status(await Request(true)));
        Assert.Equal(["node", "addReaction", "addReaction", "removeReaction", "removeReaction"], reactions);
        // Consent can be withdrawn while the refresh response is in flight. The next
        // transport call would start a new comment lookup after the switch was turned off.
        tokens.Write(client, """{"access":"expired","refresh":"test","expires":0}""");
        var refreshCalls = 0;
        github = new CommunityGithub(directory, client, timeProvider: clock, protector: protector,
            transport: (method, url, token, body, ct) =>
            {
                ++refreshCalls;
                Assert.Equal(HttpMethod.Post, method);
                Assert.IsType<FormUrlEncodedContent>(body);
                Assert.Null(token);
                body?.Dispose();
                library.SetOnline(false);
                return Task.FromResult(new JsonObject { ["access_token"] = access });
            });
        protector.OnRead = () => library.SetOnline(false);
        Assert.Equal("offline", Status(await Request(true)));
        Assert.Equal(0, refreshCalls);
        protector.OnRead = null;
        library.SetOnline(true);
        Assert.Equal("offline", Status(await Request(true)));
        Assert.Equal(1, refreshCalls);
        Assert.Equal("offline", Status(await Request(true)));
        Assert.Equal(1, refreshCalls);
    }

    [Fact]
    public async Task RefreshNeverRollsBackToAnOlderGenerationAndTellsTheSourceWhichRepliesAreUsable()
    {
        using var fixture = new TestDatabase();
        var repository = new CommunityRepository(fixture.Database);
        var settings = new SettingsRepository(fixture.Database, fixture.Clock);
        var clock = new TestTime();
        var newer = Publication(2, Published(Draft(NoteId, "reminder", "Newer text"), 2));
        var older = Publication(1, Published(Draft(NoteId, "reminder", "Older text"), 1));
        var served = newer;
        var refused = new List<string>();
        var library = new CommunityLibrary(repository, settings, (_, file, _, accept, _, _) =>
        {
            if (file == "likes.json")
                return Task.FromResult<byte[]?>(null);
            var bytes = file == "index.json" ? served.Index : served.Bytes;
            Assert.Equal(served == newer || file != "index.json", accept(bytes));
            if (accept("<html>not yet mirrored</html>"u8.ToArray()))
                refused.Add(file);
            return Task.FromResult<byte[]?>(bytes);
        }, clock, killSwitch: () => false);
        library.SetOnline(true);
        Assert.Equal("ready", Status(await library.RefreshAsync(CancellationToken.None)));
        served = older;
        clock.Now = clock.Now.AddMinutes(5);
        var result = await library.RefreshAsync(CancellationToken.None);
        Assert.Equal("stale_mirror", Status(result));
        Assert.Equal(2, result["generation"]!.GetValue<int>());
        Assert.Equal("Newer text", result["entries"]![0]!["body"]!.GetValue<string>());
        Assert.Empty(refused);
    }

    [Theory]
    [InlineData("index.json")]
    [InlineData("snapshot.json")]
    [InlineData("likes.json")]
    public async Task DisablingOnlineRevokesRefreshAndKeepsTheLastCache(string delayedFile)
    {
        using var fixture = new TestDatabase();
        var repository = new CommunityRepository(fixture.Database);
        Cache(repository, 1);
        var next = Publication(2);
        var held = new TaskCompletionSource<byte[]?>(TaskCreationOptions.RunContinuationsAsynchronously);
        var entered = new TaskCompletionSource<CancellationToken>(TaskCreationOptions.RunContinuationsAsynchronously);
        var requests = new List<string>();
        using var library = new CommunityLibrary(repository, new SettingsRepository(fixture.Database, fixture.Clock),
            (_, file, _, _, token, _) =>
            {
                requests.Add(file);
                if (file != delayedFile)
                    return Task.FromResult(file == "index.json" ? next.Index : file == "snapshot.json" ? next.Bytes : null);
                entered.SetResult(token);
                return held.Task;
            }, killSwitch: () => false);
        library.SetOnline(true);
        var refresh = library.RefreshAsync(default);
        var token = await entered.Task.WaitAsync(TimeSpan.FromSeconds(5));

        library.SetOnline(false);
        var cancellationRequested = token.IsCancellationRequested;
        held.SetResult(delayedFile == "index.json" ? next.Index : delayedFile == "snapshot.json" ? next.Bytes : null);
        var result = await refresh.WaitAsync(TimeSpan.FromSeconds(5));

        Assert.True(cancellationRequested);
        Assert.Equal("offline", Status(result));
        Assert.False(result["online"]!.GetValue<bool>());
        Assert.Equal(1, result["generation"]!.GetValue<int>());
        Assert.Equal(1, CommunityLibrary.ReadPointer(repository.ReadCache()!.Value.Index).Generation);
        if (delayedFile == "index.json")
            Assert.DoesNotContain("snapshot.json", requests);
    }

    [Fact]
    public async Task ReenablingOnlineCanRefreshBeforeARevokedSnapshotArrives()
    {
        using var fixture = new TestDatabase();
        var repository = new CommunityRepository(fixture.Database);
        Cache(repository, 1);
        var stale = Publication(2);
        var current = Publication(3);
        var held = new TaskCompletionSource<byte[]?>(TaskCreationOptions.RunContinuationsAsynchronously);
        var entered = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var fresh = false;
        using var library = new CommunityLibrary(repository, new SettingsRepository(fixture.Database, fixture.Clock),
            (_, file, _, _, _, _) =>
            {
                if (file == "likes.json")
                    return Task.FromResult<byte[]?>(null);
                if (file == "index.json")
                    return Task.FromResult<byte[]?>(fresh ? current.Index : stale.Index);
                if (fresh)
                    return Task.FromResult<byte[]?>(current.Bytes);
                entered.SetResult();
                return held.Task;
            }, new TestTime(), killSwitch: () => false);

        library.SetOnline(true);
        var obsolete = library.RefreshAsync(default);
        await entered.Task.WaitAsync(TimeSpan.FromSeconds(5));
        library.SetOnline(false);
        library.SetOnline(true);
        fresh = true;
        var latest = await library.RefreshAsync(default).WaitAsync(TimeSpan.FromSeconds(5));
        held.SetResult(stale.Bytes);
        await obsolete.WaitAsync(TimeSpan.FromSeconds(5));

        Assert.Equal("ready", Status(latest));
        Assert.Equal(3, CommunityLibrary.ReadPointer(repository.ReadCache()!.Value.Index).Generation);
        Assert.Equal("ready", Status(library.Browse()));
        Assert.Equal(3, library.Current()?.Generation);
    }

    [Fact]
    public async Task DisposingOnlineRefreshIgnoresALateResponseAfterTheDatabaseCloses()
    {
        using var fixture = new TestDatabase();
        var next = Publication(1);
        var held = new TaskCompletionSource<byte[]?>(TaskCreationOptions.RunContinuationsAsynchronously);
        var entered = new TaskCompletionSource<CancellationToken>(TaskCreationOptions.RunContinuationsAsynchronously);
        using var library = new CommunityLibrary(new CommunityRepository(fixture.Database),
            new SettingsRepository(fixture.Database, fixture.Clock), (_, file, _, _, token, _) =>
            {
                if (file != "index.json")
                    return Task.FromResult<byte[]?>(null);
                entered.SetResult(token);
                return held.Task;
            }, killSwitch: () => false);
        library.SetOnline(true);
        var refresh = library.RefreshAsync(default);
        var token = await entered.Task.WaitAsync(TimeSpan.FromSeconds(5));

        library.Dispose();
        fixture.Database.Dispose();
        held.SetResult(next.Index);

        Assert.True(token.IsCancellationRequested);
        Assert.Equal("offline", Status(await refresh.WaitAsync(TimeSpan.FromSeconds(5))));
    }

    /// <summary>
    /// Review 2026-12-16, D: the community client had a handler of its own, without the connect timeout, the cap on
    /// response headers or the bounded connection lifetime of the shared calibration client's, and sent to whatever
    /// address it was handed. It now uses that hardened handler and asks only https addresses on its own fixed hosts.
    /// Hosts are built from the client's constants, so this file names none.
    /// </summary>
    [Fact]
    public void TheCommunityClientUsesTheHardenedHandlerAndAsksOnlyItsOwnHttpsHosts()
    {
        using var handler = CommunityHttp.CreateHandler();
        Assert.False(handler.AllowAutoRedirect);
        Assert.False(handler.UseCookies);
        Assert.True(handler.UseProxy);
        Assert.Null(handler.Credentials);
        Assert.Null(handler.DefaultProxyCredentials);
        Assert.False(handler.PreAuthenticate);
        Assert.Equal(DecompressionMethods.None, handler.AutomaticDecompression);
        Assert.Equal(CommunityHttp.RequestTimeout, handler.ConnectTimeout);
        Assert.Equal(64, handler.MaxResponseHeadersLength);
        Assert.Equal(TimeSpan.FromMinutes(2), handler.PooledConnectionLifetime);

        foreach (var url in new[]
                 {
                     CommunityHttp.Api + "/issues/1", CommunityHttp.GraphQl, CommunityHttp.Github + "/",
                     CommunityHttp.RawRoot + "0123/community/v1/index.json", CommunityHttp.MirrorRoot + "community/v1/index.json?ref=main",
                 })
            Assert.True(CommunityHttp.IsAllowedAddress(url), url);
        var api = new Uri(CommunityHttp.Api);
        foreach (var url in new[]
                 {
                     new UriBuilder(api) { Scheme = Uri.UriSchemeHttp, Port = -1 }.Uri.AbsoluteUri,
                     new UriBuilder(api) { Port = 8443 }.Uri.AbsoluteUri,
                     new UriBuilder(api) { UserName = "user" }.Uri.AbsoluteUri,
                     new UriBuilder(api) { Host = api.Host + ".example.com" }.Uri.AbsoluteUri,
                     "https://example.com/issues/1",
                     "issues/1",
                 })
            Assert.False(CommunityHttp.IsAllowedAddress(url), url);
    }

    [Theory]
    [InlineData(Region.Cn, "cn")]
    [InlineData(Region.Global, "global")]
    [InlineData(Region.Tc, "tc")]
    public async Task MentorPoolUsesOnlyThePublishedRegionalPathAndGatesTheSend(Region region, string file)
    {
        Assert.Equal($"mentor-pool/v1/{file}.json", CommunityHttp.MentorPoolPath(region));
        Assert.Throws<ArgumentOutOfRangeException>(() => CommunityHttp.MentorPoolPath(Region.Unknown));
        using var revoked = new CancellationTokenSource();
        var attempts = 0;
        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => CommunityHttp.GetMentorPoolAsync(
            region, _ => true, revoked.Token, _ =>
            {
                attempts++;
                revoked.Cancel();
                return Task.FromCanceled<byte[]?>(revoked.Token);
            }));
        Assert.Equal(1, attempts);
    }

    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public async Task MentorPoolWaitsForThePrimaryEvenIfAMirrorHasAValidOlderTable(bool primaryAvailable)
    {
        var primary = new TaskCompletionSource<byte[]?>(TaskCreationOptions.RunContinuationsAsynchronously);
        var paths = new List<string>();
        byte[] oldTable = [1];
        byte[] newTable = [2];
        var read = CommunityHttp.GetMentorPoolAsync(Region.Cn, (uri, _) =>
        {
            paths.Add(uri);
            return paths.Count == 1 ? primary.Task : Task.FromResult<byte[]?>(oldTable);
        }, TimeSpan.Zero, CancellationToken.None, _ => true, send => send());
        Assert.Equal([CommunityHttp.RawRoot + "main/mentor-pool/v1/cn.json",
                      CommunityHttp.MirrorRoot + "mentor-pool/v1/cn.json?ref=main"], paths);
        Assert.False(read.IsCompleted);
        primary.SetResult(primaryAvailable ? newTable : null);
        Assert.Same(primaryAvailable ? newTable : oldTable, await read);
    }

    [Fact]
    public async Task PublicationFetchDoesNotAskTheMirrorAfterRevocation()
    {
        using var cancellation = new CancellationTokenSource();
        var requests = 0;
        var refresh = CommunityHttp.GetPublicationAsync("main", "index.json", (_, _) =>
        {
            ++requests;
            cancellation.Cancel();
            return Task.FromResult<byte[]?>(null);
        }, TimeSpan.FromMinutes(1), cancellation.Token);

        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => refresh);
        Assert.Equal(1, requests);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task RevokingLibraryPermissionPreventsASelectedMirrorFromSending(bool githubIsSlow)
    {
        using var fixture = new TestDatabase();
        var github = new TaskCompletionSource<byte[]?>(TaskCreationOptions.RunContinuationsAsynchronously);
        var mirrorSelected = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var releaseMirror = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var requests = new List<string>();
        if (!githubIsSlow)
            github.SetResult(null);

        using var library = new CommunityLibrary(new CommunityRepository(fixture.Database),
            new SettingsRepository(fixture.Database, fixture.Clock), (revision, file, _, accept, token, start) =>
            {
                if (file == "likes.json")
                    return Task.FromResult<byte[]?>(null);

                var starts = 0;
                async Task<byte[]?> Start(Func<Task<byte[]?>> send)
                {
                    if (++starts == 2)
                    {
                        mirrorSelected.SetResult();
                        await releaseMirror.Task;
                    }
                    return await start(send);
                }

                return CommunityHttp.GetPublicationAsync(revision, file, (url, _) =>
                {
                    requests.Add(url);
                    return github.Task;
                }, githubIsSlow ? TimeSpan.Zero : TimeSpan.FromMinutes(1), token, accept, Start);
            }, killSwitch: () => false);

        library.SetOnline(true);
        var refresh = library.RefreshAsync(default);
        try
        {
            await mirrorSelected.Task.WaitAsync(TimeSpan.FromSeconds(5));
            library.SetOnline(false);
            releaseMirror.SetResult();

            Assert.Equal("offline", Status(await refresh.WaitAsync(TimeSpan.FromSeconds(5))));
            Assert.StartsWith(CommunityHttp.RawRoot, Assert.Single(requests), StringComparison.Ordinal);
        }
        finally
        {
            releaseMirror.TrySetResult();
            github.TrySetResult(null);
        }
    }

    [Fact]
    public async Task MaintainerReviewDispatchesTheExpectedRevisionAndReadsTheSpecificRun()
    {
        using var fixture = new TestDatabase();
        var library = ReviewLibrary(fixture);
        var calls = 0;
        const string workflow = ".github/workflows/publish-community-content.yml";
        const string credential = "github_pat_fixture";
        const long runId = 5_000_000_012;
        var github = new CommunityGithub(Path.GetDirectoryName(fixture.Path)!, clientId: "",
            actionsToken: credential, transport: async (method, url, token, body, ct) =>
            {
                Assert.Equal(credential, token);
                ++calls;
                if (method == HttpMethod.Get)
                {
                    Assert.Equal(CommunityHttp.ActionsApi + "/runs/" + runId, url);
                    Assert.Null(body);
                    return new JsonObject { ["id"] = runId, ["path"] = workflow,
                        ["status"] = "completed", ["conclusion"] = "success" };
                }

                Assert.Equal(HttpMethod.Post, method);
                Assert.Equal(CommunityHttp.ActionsApi + "/workflows/publish-community-content.yml/dispatches", url);
                var request = JsonNode.Parse(await body!.ReadAsStringAsync(ct))!.AsObject();
                body.Dispose();
                Assert.Equal("main", request["ref"]!.GetValue<string>());
                Assert.True(JsonNode.DeepEquals(request["inputs"], new JsonObject
                {
                    ["content_id"] = NoteId, ["revision"] = "3", ["status"] = "verified",
                }));
                return new JsonObject { ["workflow_run_id"] = runId };
            });
        Assert.Equal("review_ready", Status(await github.RequestAsync("review_info", new(), default)));
        Assert.Equal("review_stale", Status(await github.RequestAsync("review_dispatch", ReviewPayload(2), default, library)));
        Assert.Equal("review_invalid", Status(await github.RequestAsync("review_dispatch", ReviewPayload(3, "withdrawn"), default, library)));
        Assert.Equal("review_invalid", Status(await github.RequestAsync("review_dispatch", ReviewPayload(3, "community"), default, library)));
        Assert.Equal(0, calls);

        var queued = await github.RequestAsync("review_dispatch", ReviewPayload(3), default, library);
        Assert.Equal("review_queued", Status(queued));
        Assert.Equal(runId, queued["workflow_run_id"]!.GetValue<long>());
        Assert.Equal("community", library.ReviewStatus(NoteId, 3));
        Assert.Equal("review_succeeded", Status(await github.RequestAsync("review_run",
            new JsonObject { ["workflow_run_id"] = runId }, default)));
        Assert.Equal(2, calls);
        Assert.Equal("community", library.ReviewStatus(NoteId, 3));
    }

    [Theory]
    [InlineData("", 0, "review_unconfigured")]
    [InlineData("ghp_wrong_scope", 0, "review_unconfigured")]
    [InlineData("github_pat_fixture", 403, "review_denied")]
    [InlineData("github_pat_fixture", 422, "review_invalid")]
    [InlineData("github_pat_fixture", 0, "review_unconfirmed")]
    public async Task ReviewDistinguishesMissingPermissionFromAnUnconfirmedDispatch(string token, int code, string expected)
    {
        using var fixture = new TestDatabase();
        var calls = 0;
        var github = new CommunityGithub(Path.GetDirectoryName(fixture.Path)!, clientId: "publicClientId",
            actionsToken: token, transport: (_, _, _, body, _) =>
            {
                body?.Dispose();
                ++calls;
                var statusCode = code == 0 ? (HttpStatusCode?)null : (HttpStatusCode)code;
                return Task.FromException<JsonObject>(new HttpRequestException(null, null, statusCode));
            });
        Assert.Equal(expected, Status(await github.RequestAsync("review_dispatch", ReviewPayload(3), default,
            ReviewLibrary(fixture))));
        Assert.Equal(expected == "review_unconfigured" ? 0 : 1, calls);
    }

    // MR_DISABLE_DUTY_COMMUNITY reads like the other kill switches: any value except empty, 0 or false
    // (case-insensitive, surrounding blanks ignored) stops the community requests; it once accepted only "1".
    [Theory]
    [InlineData(null, false)]
    [InlineData("", false)]
    [InlineData("  ", false)]
    [InlineData("0", false)]
    [InlineData("false", false)]
    [InlineData(" FALSE ", false)]
    [InlineData("1", true)]
    [InlineData("true", true)]
    [InlineData("yes", true)]
    [InlineData(" 2 ", true)]
    public void CommunityKillSwitchAcceptsTheSameValuesAsTheOtherKillSwitches(string? value, bool expected)
    {
        Assert.Equal(expected, CommunityLibrary.KillSwitchSet(name =>
            name == "MR_DISABLE_DUTY_COMMUNITY" ? value : null));
        Assert.Equal(expected, Protocol.Sharing.SharedCalibrationClient.IsDisabled(value));
    }

    [Theory]
    [InlineData("in_progress", null, "review_pending")]
    [InlineData("completed", "failure", "review_failed")]
    [InlineData("missing", null, "review_unavailable")]
    public async Task ReviewRunDistinguishesIncompleteAndFailedWorkflows(string state, string? conclusion, string expected)
    {
        using var fixture = new TestDatabase();
        var github = new CommunityGithub(Path.GetDirectoryName(fixture.Path)!, actionsToken: "github_pat_fixture",
            transport: (_, _, _, _, _) => state == "missing"
                ? Task.FromException<JsonObject>(new HttpRequestException(null, null, HttpStatusCode.NotFound))
                : Task.FromResult(new JsonObject
                {
                    ["id"] = 5_000_000_012L, ["path"] = ".github/workflows/publish-community-content.yml",
                    ["status"] = state, ["conclusion"] = conclusion,
                }));
        Assert.Equal(expected, Status(await github.RequestAsync("review_run",
            new JsonObject { ["workflow_run_id"] = 5_000_000_012L }, default)));
    }

    [Fact]
    public async Task ForcedReviewRefreshChecksAgainAfterARecentSuccessfulFetch()
    {
        using var fixture = new TestDatabase();
        var repository = new CommunityRepository(fixture.Database);
        var note = Published(Draft(NoteId, "reminder", "Review me"), 3);
        note["status"] = "community";
        var served = Publication(1, note);
        var library = new CommunityLibrary(repository, new SettingsRepository(fixture.Database, fixture.Clock),
            (_, file, _, _, _, _) => Task.FromResult(file == "likes.json" ? null :
                file == "index.json" ? served.Index : served.Bytes), new TestTime(), killSwitch: () => false);
        library.SetOnline(true);
        await library.RefreshAsync(default);
        note["revision"] = 4;
        note["status"] = "verified";
        served = Publication(2, note);
        await library.RefreshAsync(default);
        Assert.Equal("community", library.ReviewStatus(NoteId, 3));
        await library.RefreshAsync(default, force: true);
        Assert.Null(library.ReviewStatus(NoteId, 3));
        Assert.Equal("verified", library.ReviewStatus(NoteId, 4));
    }

    private static CommunityLibrary ReviewLibrary(TestDatabase fixture)
    {
        var repository = new CommunityRepository(fixture.Database);
        var note = Published(Draft(NoteId, "reminder", "Review me"), 3);
        note["status"] = "community";
        Cache(repository, 1, note);
        var library = new CommunityLibrary(repository, new SettingsRepository(fixture.Database, fixture.Clock),
            killSwitch: () => false);
        library.SetOnline(true);
        return library;
    }

    private static JsonObject ReviewPayload(int revision, string target = "verified") =>
        new() { ["id"] = NoteId, ["revision"] = revision, ["target_status"] = target };

    [Fact]
    public void CommunityJsonReaderRejectsTextThatIsNotUtf8()
    {
        var latin1 = Encoding.Latin1.GetBytes("""{"title":"café"}""");
        Assert.Throws<System.Text.Json.JsonException>(() => CommunityContent.ParseObject(latin1));
    }

    [Theory]
    [InlineData("older")]
    [InlineData("conflicting")]
    [InlineData("empty")]
    public async Task RefreshWaitsForTheOtherSourceWhenTheFirstIndexCannotAdvanceTheCache(string first)
    {
        using var fixture = new TestDatabase();
        var repository = new CommunityRepository(fixture.Database);
        Cache(repository, 2);
        var newer = Publication(3);
        var firstIndex = first switch
        {
            "older" => Publication(1).Index,
            "conflicting" => Publication(2, Published(Draft(NoteId, "reminder", "Conflicting text"), 1)).Index,
            _ => """{"schema_version":1,"generation":0,"snapshot_commit":null,"snapshot_sha256":null}"""u8.ToArray(),
        };
        var requests = 0;
        var library = new CommunityLibrary(repository, new SettingsRepository(fixture.Database, fixture.Clock),
            (revision, file, _, accept, token, start) => file == "index.json"
                ? CommunityHttp.GetPublicationAsync(revision, file,
                    (_, _) => Task.FromResult<byte[]?>(++requests == 1 ? firstIndex : newer.Index),
                    TimeSpan.FromMinutes(1), token, accept, start)
                : Task.FromResult<byte[]?>(file == "snapshot.json" ? newer.Bytes : null), killSwitch: () => false);

        library.SetOnline(true);
        var result = await library.RefreshAsync(CancellationToken.None);
        Assert.Equal(2, requests);
        Assert.Equal("ready", Status(result));
        Assert.Equal(3, result["generation"]!.GetValue<int>());
    }

    private static string Status(JsonObject result) => result["status"]!.GetValue<string>();
}
