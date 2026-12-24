using System.Text;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Community;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Reference;

namespace MentorRecorder.Collector.UnitTests;

public sealed class MentorPoolServiceTests
{
    private static JsonObject Table(Region region, long generation = 1, params int[] ids) => new()
    {
        ["schema_version"] = 1,
        ["region"] = EnumWire<Region>.Format(region),
        ["generation"] = generation,
        ["game_version"] = "7.5",
        ["provenance"] = new JsonObject { ["source"] = "fixture" },
        ["duties"] = new JsonArray(ids.Select(id => (JsonNode)new JsonObject
            { ["content_id"] = id, ["name"] = $"副本 {id}" }).ToArray()),
    };

    private static byte[] Bytes(JsonObject table) => Encoding.UTF8.GetBytes(table.ToJsonString());
    private static byte[] Bundle(Region region) => Bytes(Table(region, 1, 1, 2));
    private static string Field(JsonObject response, string name) => response[name]!.GetValue<string>();
    private static int[] Ids(JsonObject response) =>
        response["duties"]!.AsArray().Select(d => d!["content_id"]!.GetValue<int>()).ToArray();
    private static Task Finish(MentorPoolService service, Region region = Region.Cn) =>
        service.Pending(region).WaitAsync(TimeSpan.FromSeconds(10));

    [Theory]
    [InlineData(Region.Cn)]
    [InlineData(Region.Tc)]
    [InlineData(Region.Global)]
    public void AllRegionalBundlesAreReadableWithoutConsent(Region region)
    {
        using var db = new TestDatabase();
        using var pool = new MentorPoolService(db.Settings(), db.Clock, killSwitch: () => false);
        var view = pool.Handle(region, "browse");
        Assert.Equal("ask", Field(view, "consent"));
        Assert.Equal("bundled", Field(view, "source"));
        Assert.Equal(EnumWire<Region>.Format(region), Field(view, "region"));
        Assert.NotEmpty(Ids(view));
    }

    [Fact]
    public void ConsentAndKillSwitchAreIndependentOfTheOtherDownloadSettings()
    {
        using var db = new TestDatabase();
        var settings = db.Settings();
        settings.SetSetting("community.online_enabled", "true");
        var disabled = false;
        using (var pool = new MentorPoolService(settings, db.Clock, bundle: Bundle, killSwitch: () => disabled))
        {
            var initial = pool.Pending(Region.Cn);
            pool.Observe(Region.Cn, "a");
            Assert.Equal("blocked", Field(pool.Handle(Region.Cn, "refresh"), "status"));
            Assert.Equal("ask", Field(pool.Handle(Region.Cn, "browse"), "consent"));
            disabled = true;
            Assert.Equal("blocked", Field(pool.Handle(Region.Cn, "enable"), "status"));
            Assert.Equal("ask", Field(pool.Handle(Region.Cn, "browse"), "consent"));
            Assert.Equal("disabled", Field(pool.Handle(Region.Tc, "disable"), "consent"));
            Assert.Same(initial, pool.Pending(Region.Cn));
        }
        using var reopened = new MentorPoolService(settings, db.Clock, bundle: Bundle, killSwitch: () => false);
        var startup = reopened.Pending(Region.Cn);
        reopened.Observe(Region.Cn, "b");
        Assert.Equal("disabled", Field(reopened.Handle(Region.Cn, "browse"), "consent"));
        Assert.Equal(new[] { 1, 2 }, Ids(reopened.Handle(Region.Cn, "refresh")));
        Assert.Same(startup, reopened.Pending(Region.Cn));
    }

    [Theory]
    [InlineData("enable")]
    [InlineData("disable")]
    public async Task BusyDatabaseRefusesConsentChangesBeforeAnySideEffects(string action)
    {
        using var db = new TestDatabase();
        var settings = db.Settings();
        var sends = 0;
        using var pool = new MentorPoolService(settings, db.Clock, (_, _, _, _) =>
        {
            Interlocked.Increment(ref sends);
            return Task.FromResult<byte[]?>(null);
        }, Bundle, () => false);
        await using (var blocker = new DatabaseBlocker(db.Database))
        {
            await blocker.Entered.WaitAsync(TimeSpan.FromSeconds(10));
            var request = Task.Run(() => pool.Handle(Region.Cn, action));
            var refusal = await Assert.ThrowsAsync<CollectorException>(() => request.WaitAsync(TimeSpan.FromSeconds(6)));
            Assert.Equal(ErrorCodes.DbBusy, refusal.Code);
            Assert.True(refusal.Retryable);
            Assert.False(blocker.Finished);
        }

        // 解锁后再轮询，原请求不能在后台补写授权或触发下载。
        pool.Observe(Region.Cn, "next-build");
        Assert.Equal("ask", Field(pool.Handle(Region.Cn, "browse"), "consent"));
        await Finish(pool);
        Assert.Equal(0, sends);
        Assert.Null(settings.GetSetting("mentor_pool.online_enabled"));
    }

    [Fact]
    public async Task ReplacementRemovesOldMembersAndSurvivesRestartWithoutMixingRegions()
    {
        using var db = new TestDatabase();
        int calls = 0;
        Task<byte[]?> Fetch(Region region, Func<byte[], bool> accept, CancellationToken token,
            CommunityHttp.StartPublicationRequest start)
        {
            ++calls;
            var next = Bytes(Table(region, 2, 2, region == Region.Cn ? 3 : 7));
            Assert.True(accept(next));
            return Task.FromResult<byte[]?>(next);
        }
        using (var pool = new MentorPoolService(db.Settings(), db.Clock, Fetch, Bundle, () => false))
        {
            pool.Observe(Region.Cn, "a");
            Assert.Equal("refreshing", Field(pool.Handle(Region.Cn, "enable"), "status"));
            await Finish(pool);
            var reply = pool.Handle(Region.Cn, "browse");
            Assert.Equal("ready", Field(reply, "status"));
            Assert.Equal("cache", Field(reply, "source"));
            Assert.Equal(new[] { 2, 3 }, Ids(reply));
            reply["duties"]!.AsArray().Clear();
            Assert.Equal(new[] { 2, 3 }, Ids(pool.Handle(Region.Cn, "browse")));
            Assert.Equal("refreshing", Field(pool.Handle(Region.Global, "browse"), "status"));
            await Finish(pool, Region.Global);
            Assert.Equal(new[] { 2, 7 }, Ids(pool.Handle(Region.Global, "browse")));
        }
        db.Reopen();
        using var next = new MentorPoolService(db.Settings(), db.Clock, Fetch, Bundle, () => false);
        next.Observe(Region.Cn, "a");
        Assert.Equal("enabled", Field(next.Handle(Region.Cn, "browse"), "consent"));
        Assert.Equal(new[] { 2, 3 }, Ids(next.Handle(Region.Cn, "browse")));
        await Finish(next);
        Assert.Equal(2, calls);
        next.Observe(Region.Cn, "b");
        await Finish(next);
        Assert.Equal(3, calls);
        db.Clock.UtcNow += TimeSpan.FromHours(24);
        next.Observe(Region.Cn, "b");
        await Finish(next);
        Assert.Equal(4, calls);
    }

    [Fact]
    public void ANewerBundleWinsAndDamagedLocalDataIsIsolatedToItsOwnRegion()
    {
        using var db = new TestDatabase();
        var settings = db.Settings();
        settings.SetSetting("mentor_pool.cache.CN", Table(Region.Cn, 2, 9).ToJsonString());
        settings.SetSetting("mentor_pool.cache.TC", Table(Region.Cn, 7, 10).ToJsonString());
        settings.SetSetting("mentor_pool.cache.GLOBAL", "not json");
        settings.SetSetting("mentor_pool.attempt.GLOBAL", "not json");
        using var pool = new MentorPoolService(settings, db.Clock, killSwitch: () => false,
            bundle: region => region == Region.Tc ? null : Bytes(Table(region, 3, 11)));
        Assert.Equal(new[] { 11 }, Ids(pool.Handle(Region.Cn, "browse")));
        Assert.Equal(new[] { 11 }, Ids(pool.Handle(Region.Global, "browse")));
        var empty = pool.Handle(Region.Tc, "browse");
        Assert.Equal("none", Field(empty, "source"));
        Assert.Equal(0, empty["generation"]!.GetValue<long>());
        Assert.Empty(Ids(empty));
    }

    [Fact]
    public async Task MissingSuccessfulGenerationIsCheckedAgainOnTheNextLaunch()
    {
        using var db = new TestDatabase();
        var settings = db.Settings();
        var calls = 0;
        MentorPoolService Open() => new(settings, db.Clock, (_, _, _, _) =>
        {
            ++calls;
            return Task.FromResult<byte[]?>(Bytes(Table(Region.Cn, 2, 5)));
        }, Bundle, () => false);
        using (var first = Open())
        {
            first.Handle(Region.Cn, "enable");
            await Finish(first);
        }
        settings.SetSetting("mentor_pool.cache.CN", "{}");
        using var reopened = Open();
        var initial = reopened.Handle(Region.Cn, "browse");
        Assert.Equal("bundled", Field(initial, "source"));
        Assert.Equal("refreshing", Field(initial, "status"));
        await Finish(reopened);
        Assert.Equal(2, calls);
        Assert.Equal(new[] { 5 }, Ids(reopened.Handle(Region.Cn, "browse")));
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task ADelayedMirrorCannotStartAfterRevocationOrShutdown(bool shutdown)
    {
        using var db = new TestDatabase();
        var sent = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var resume = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        int sends = 0;
        Task<byte[]?> Send()
        {
            ++sends;
            return Task.FromResult<byte[]?>(null);
        }
        using var pool = new MentorPoolService(db.Settings(), db.Clock, async (_, _, _, start) =>
        {
            await start(Send);
            sent.SetResult();
            await resume.Task;
            return await start(Send);
        }, Bundle, () => false);
        pool.Handle(Region.Cn, "enable");
        await sent.Task.WaitAsync(TimeSpan.FromSeconds(10));
        if (shutdown) pool.Dispose();
        else pool.Handle(Region.Global, "disable");
        resume.SetResult();
        await Finish(pool);
        Assert.Equal(1, sends);
        Assert.Null(db.Settings().GetSetting("mentor_pool.cache.CN"));
    }

    [Fact]
    public async Task InvalidMirrorRepliesAndOlderOrConflictingGenerationsNeverReplaceLastGoodData()
    {
        using var db = new TestDatabase();
        byte[]? payload = Bytes(Table(Region.Cn, 3, 4, 5));
        bool accepted = false;
        using var pool = new MentorPoolService(db.Settings(), db.Clock, (_, accept, _, _) =>
        {
            accepted = payload is not null && accept(payload);
            // An HTTP fallback can return rejected bytes if neither mirror was usable.
            return Task.FromResult(payload);
        }, Bundle, () => false);
        pool.Handle(Region.Cn, "enable");
        await Finish(pool);
        Assert.True(accepted);
        var malformed = Table(Region.Cn, 4, 1);
        malformed["duties"]![0]!["name"] = "line\nbreak";
        var invalid = new byte[]?[]
        {
            null, "[]"u8.ToArray(), "{\"a\":1,\"a\":2}"u8.ToArray(), new byte[256 * 1024 + 1],
            Bytes(Table(Region.Tc, 4, 6)), Bytes(Table(Region.Cn, 2, 6)), Bytes(Table(Region.Cn, 3, 6)),
            Bytes(Table(Region.Cn, 4)), Bytes(Table(Region.Cn, 4, 7, 7)), Bytes(Table(Region.Cn, 4, 7, 6)),
            Bytes(Table(Region.Cn, 4, 0)), Bytes(malformed),
        };
        foreach (var body in invalid)
        {
            payload = body;
            pool.Handle(Region.Cn, "refresh");
            await Finish(pool);
            Assert.False(accepted);
            var reply = pool.Handle(Region.Cn, "browse");
            Assert.Equal("failed", Field(reply, "status"));
            Assert.Equal(new[] { 4, 5 }, Ids(reply));
        }
    }

    [Fact]
    public async Task FailedRequestsAreThrottledButManualAndNewVersionChecksAreImmediate()
    {
        using var db = new TestDatabase();
        int calls = 0;
        using var pool = new MentorPoolService(db.Settings(), db.Clock, (_, _, _, _) =>
        {
            ++calls;
            throw new HttpRequestException();
        }, Bundle, () => false);
        pool.Observe(Region.Cn, "a");
        pool.Handle(Region.Cn, "enable");
        await Finish(pool);
        for (int i = 0; i < 20; i++) pool.Observe(Region.Cn, "a");
        pool.Observe(Region.Unknown, "b");
        await Finish(pool);
        Assert.Equal(1, calls);
        pool.Handle(Region.Cn, "refresh");
        await Finish(pool);
        Assert.Equal(2, calls);
        pool.Observe(Region.Cn, "b");
        await Finish(pool);
        Assert.Equal(3, calls);
        db.Clock.UtcNow += TimeSpan.FromMinutes(30);
        pool.Observe(Region.Cn, "b");
        await Finish(pool);
        Assert.Equal(4, calls);
        Assert.Equal("bundled", Field(pool.Handle(Region.Cn, "browse"), "source"));
    }

    [Fact]
    public async Task RequestsCoalesceAndRevokedReplyCannotOverwriteANewerSession()
    {
        using var db = new TestDatabase();
        var started = new TaskCompletionSource<CancellationToken>(TaskCreationOptions.RunContinuationsAsynchronously);
        var late = new TaskCompletionSource<byte[]?>(TaskCreationOptions.RunContinuationsAsynchronously);
        int calls = 0;
        using var pool = new MentorPoolService(db.Settings(), db.Clock, (_, _, token, start) =>
        {
            if (Interlocked.Increment(ref calls) == 1)
            {
                started.SetResult(token);
                return late.Task;
            }
            return Task.FromResult<byte[]?>(Bytes(Table(Region.Cn, 2, 6)));
        }, Bundle, () => false);
        pool.Handle(Region.Cn, "enable");
        var first = pool.Pending(Region.Cn);
        var token = await started.Task.WaitAsync(TimeSpan.FromSeconds(10));
        pool.Observe(Region.Cn, "a");
        Assert.Equal("refreshing", Field(pool.Handle(Region.Cn, "refresh"), "status"));
        Assert.Same(first, pool.Pending(Region.Cn));
        Assert.Equal(1, calls);
        pool.Handle(Region.Tc, "disable");
        Assert.True(token.IsCancellationRequested);
        pool.Handle(Region.Cn, "enable");
        await Finish(pool);
        late.SetResult(Bytes(Table(Region.Cn, 3, 7)));
        await first.WaitAsync(TimeSpan.FromSeconds(10));
        Assert.Equal(new[] { 6 }, Ids(pool.Handle(Region.Cn, "browse")));
        Assert.Equal(2, calls);
    }
}
