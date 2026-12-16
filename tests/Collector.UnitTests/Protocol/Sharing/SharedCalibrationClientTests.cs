using System.Net;
using System.Security.Authentication;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Sharing;
using Outcome = MentorRecorder.Collector.Protocol.Sharing.SharedFetchOutcome;
using Source = MentorRecorder.Collector.Protocol.Sharing.SharedCalibrationSource;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The shared-calibration download client (docs/privacy-boundary.md §8.2, plans/shared-calibration.md
/// §3.3), driven entirely through its injected transport: no test here opens a connection, names the
/// production transport type or writes a host name. Addresses are asserted against the client's own
/// public constants.
/// </summary>
public sealed class SharedCalibrationClientTests
{
    private const string Build = SharedCalibrationIndexTests.Build;

    private sealed record Published(string Sha, string Code, ShareCodePayload Payload);

    private static Published Code(int opcode, string build = Build)
    {
        var payload = ShareCodeTests.Payload(CalibrationMatchSource.Announcement, new ShareCodePop((ushort)opcode, Length: 64)) with
        {
            GameBuild = build,
        };
        return new Published(ShareCode.Sha256(payload), ShareCode.Encode(payload), payload);
    }

    private static byte[] Index(params JsonNode[] entries) => SharedCalibrationIndexTests.Index(entries);

    private static JsonObject Entry(string sha, int submitters = 1, bool revoked = false, string matchSource = "ANNOUNCEMENT") =>
        SharedCalibrationIndexTests.Entry(sha, submitters: submitters, revoked: revoked, matchSource: matchSource);

    private static string Commit => SharedCalibrationIndexTests.Commit();

    private static Uri CodeAt(Source source, string sha) =>
        SharedCalibrationClient.CodeUri(source, Commit, SharedCalibrationIndex.CodePath(Region.Cn, Build, sha));

    private static SharedTransportResponse Status(Uri uri, int status) => new(status, uri, 0, new MemoryStream());

    private static SharedCalibrationClient Client(FakeSharedTransport transport, TimeSpan? timeout = null) =>
        new(transport.Send, timeout ?? TimeSpan.FromSeconds(5), _ => null);

    /// <summary>Answers the index and the given codes from one source.</summary>
    private static FakeSharedTransport Serve(FakeSharedTransport transport, Source source, byte[] index, params Published[] codes)
    {
        transport.Serve(SharedCalibrationClient.IndexUri(source), index);
        foreach (var code in codes)
        {
            transport.Serve(CodeAt(source, code.Sha), Encoding.UTF8.GetBytes(code.Code));
        }

        return transport;
    }

    // ------------------------------------------------------------------------ addresses

    [Fact]
    public void TheSourcesAreOneRepositoryOnFourHostsTriedInAFixedOrder()
    {
        Assert.Equal("Harendotes-Tang", SharedCalibrationClient.Owner);
        Assert.Equal("MentorRecorder-Calibrations", SharedCalibrationClient.Repository);
        Assert.Equal(new[] { Source.GithubRaw, Source.Gitcode, Source.CdnPrimary, Source.CdnFallback }, SharedCalibrationClient.SourceOrder);
        var hosts = SharedCalibrationClient.SourceOrder.Select(SharedCalibrationClient.HostFor).ToArray();
        Assert.Equal(4, hosts.Distinct(StringComparer.OrdinalIgnoreCase).Count());
        Assert.Equal(hosts.Order(), SharedCalibrationClient.AllowedHosts.Order());

        foreach (var source in SharedCalibrationClient.SourceOrder)
        {
            var uri = SharedCalibrationClient.IndexUri(source);
            Assert.Equal(Uri.UriSchemeHttps, uri.Scheme);
            Assert.Equal(SharedCalibrationClient.HostFor(source), uri.Host);
            Assert.True(uri.IsDefaultPort);
            Assert.Equal(source == Source.Gitcode ? "?ref=main" : string.Empty, uri.Query);
            Assert.Equal(string.Empty, uri.Fragment);
            Assert.Equal(string.Empty, uri.UserInfo);
        }

        var repository = SharedCalibrationClient.Owner + "/" + SharedCalibrationClient.Repository;
        Assert.Equal("/" + repository + "/main/index.json", SharedCalibrationClient.IndexUri(Source.GithubRaw).AbsolutePath);
        Assert.Equal("/gh/" + repository + "@main/index.json", SharedCalibrationClient.IndexUri(Source.CdnPrimary).AbsolutePath);
        Assert.Equal("/gh/" + repository + "@main/index.json", SharedCalibrationClient.IndexUri(Source.CdnFallback).AbsolutePath);
    }

    [Fact]
    public void ACodeIsAddressedByCommitNotByBranch()
    {
        var path = SharedCalibrationIndex.CodePath(Region.Cn, Build, SharedCalibrationIndexTests.Sha('a'));
        var repository = SharedCalibrationClient.Owner + "/" + SharedCalibrationClient.Repository;

        Assert.Equal("/" + repository + "/" + Commit + "/" + path, SharedCalibrationClient.CodeUri(Source.GithubRaw, Commit, path).AbsolutePath);
        Assert.Equal("/gh/" + repository + "@" + Commit + "/" + path, SharedCalibrationClient.CodeUri(Source.CdnPrimary, Commit, path).AbsolutePath);
        Assert.Equal(string.Empty, SharedCalibrationClient.CodeUri(Source.CdnFallback, Commit, path).Query);
        Assert.Throws<ArgumentException>(() => SharedCalibrationClient.CodeUri(Source.GithubRaw, "main", path));
        Assert.Throws<ArgumentException>(() => SharedCalibrationClient.CodeUri(Source.GithubRaw, Commit, "../index.json"));
        Assert.Throws<ArgumentException>(() => SharedCalibrationClient.CodeUri(Source.GithubRaw, Commit, path + "?x=1"));
    }

    [Fact]
    public void GitcodeAllowsOnlyTheFixedRawRepositoryAndOnePinnedRef()
    {
        var index = SharedCalibrationClient.IndexUri(Source.Gitcode);
        var path = SharedCalibrationIndex.CodePath(Region.Cn, Build, SharedCalibrationIndexTests.Sha('a'));
        var code = SharedCalibrationClient.CodeUri(Source.Gitcode, Commit, path);
        var prefix = "/api/v5/repos/" + SharedCalibrationClient.Owner + "/" + SharedCalibrationClient.Repository + "/raw/";
        Assert.Equal(prefix + "index.json", index.AbsolutePath);
        Assert.Equal("?ref=main", index.Query);
        Assert.Equal(prefix + path, code.AbsolutePath);
        Assert.Equal("?ref=" + Commit, code.Query);
        Assert.True(SharedCalibrationClient.IsRequestAllowed(index));
        Assert.True(SharedCalibrationClient.IsRequestAllowed(code));

        foreach (var refused in new[]
        {
            new UriBuilder(index) { Query = "" }.Uri,
            new UriBuilder(index) { Query = "ref=main&ref=main" }.Uri,
            new UriBuilder(index) { Query = "ref=main&access_token=secret" }.Uri,
            new UriBuilder(index) { Query = "ref=dev" }.Uri,
            new UriBuilder(index) { Query = "ref=main%26ref=dev" }.Uri,
            new UriBuilder(index) { Fragment = "anchor" }.Uri,
            new UriBuilder(index) { Port = 8443 }.Uri,
            new UriBuilder(index) { UserName = "user" }.Uri,
            new UriBuilder(index) { Scheme = "http", Port = -1 }.Uri,
            new UriBuilder(index) { Host = index.Host + ".invalid" }.Uri,
            new UriBuilder(index) { Path = prefix.Replace(SharedCalibrationClient.Owner, "other", StringComparison.Ordinal) + "index.json" }.Uri,
            new UriBuilder(index) { Path = prefix + "other.json" }.Uri,
            new UriBuilder(code) { Query = "ref=main" }.Uri,
            new UriBuilder(code) { Query = "ref=" + Commit[..7] }.Uri,
            new UriBuilder(code) { Query = "ref=" + new string('a', 64) }.Uri,
            new UriBuilder(code) { Query = "ref=" + Commit + "&x=1" }.Uri,
        })
        {
            Assert.False(SharedCalibrationClient.IsRequestAllowed(refused), refused.AbsoluteUri);
        }

        foreach (var source in SharedCalibrationClient.SourceOrder.Where(source => source != Source.Gitcode))
        {
            Assert.True(SharedCalibrationClient.IsRequestAllowed(SharedCalibrationClient.IndexUri(source)));
            Assert.True(SharedCalibrationClient.IsRequestAllowed(CodeAt(source, SharedCalibrationIndexTests.Sha('a'))));
            Assert.False(SharedCalibrationClient.IsRequestAllowed(new UriBuilder(SharedCalibrationClient.IndexUri(source)) { Query = "ref=main" }.Uri));
        }
    }

    [Theory]
    [InlineData(404)]
    [InlineData(429)]
    [InlineData(503)]
    public async Task GitcodeProvidesTheIndexAndPinnedCodeWhenGithubFails(int status)
    {
        var code = Code(0xF001);
        var revoked = Code(0xF002);
        var transport = new FakeSharedTransport().Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw),
            (uri, _) => Task.FromResult(Status(uri, status)));
        Serve(transport, Source.Gitcode, Index(Entry(code.Sha), Entry(revoked.Sha, revoked: true)), code, revoked);

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(SharedFetchStatus.Ok, result.Status);
        Assert.Equal(new[] { Source.GithubRaw, Source.Gitcode }, result.IndexAttempts.Select(attempt => attempt.Source));
        Assert.Equal(code.Sha, Assert.Single(result.Candidates).CodeSha256);
        Assert.Equal(new[] { revoked.Sha }, result.RevokedCodeSha256s);
        Assert.Equal(new[] { SharedCalibrationClient.IndexUri(Source.GithubRaw), SharedCalibrationClient.IndexUri(Source.Gitcode), CodeAt(Source.Gitcode, code.Sha) }, transport.Requests);
    }

    [Fact]
    public async Task AReadableEmptyGithubIndexDoesNotConsultAStaleMirror()
    {
        var code = Code(0xF001);
        var transport = new FakeSharedTransport().Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), Index());
        Serve(transport, Source.Gitcode, Index(Entry(code.Sha)), code);

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(SharedFetchStatus.NoneForBuild, result.Status);
        Assert.Empty(result.Candidates);
        Assert.Equal(SharedCalibrationClient.IndexUri(Source.GithubRaw), Assert.Single(transport.Requests));
    }

    [Fact]
    public async Task AChangedGitcodePayloadIsRejectedBeforeTryingTheExistingCdn()
    {
        var code = Code(0xF001);
        var impostor = Code(0xF002);
        var transport = new FakeSharedTransport();
        Serve(transport, Source.Gitcode, Index(Entry(code.Sha)));
        transport.Serve(CodeAt(Source.Gitcode, code.Sha), Encoding.UTF8.GetBytes(impostor.Code));
        transport.Serve(CodeAt(Source.CdnPrimary, code.Sha), Encoding.UTF8.GetBytes(code.Code));

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(code.Code, Assert.Single(result.Candidates).Code);
        Assert.Contains(CodeAt(Source.CdnPrimary, code.Sha), transport.Requests);
        Assert.DoesNotContain(SharedCalibrationClient.IndexUri(Source.CdnPrimary), transport.Requests);
    }

    [Fact]
    public async Task CancellationBetweenSourcesSendsNoMirrorRequestEvenIfTheTransportIgnoresCancellation()
    {
        using var cancel = new CancellationTokenSource();
        var transport = new FakeSharedTransport().Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), (uri, _) =>
        {
            cancel.Cancel();
            return Task.FromResult(Status(uri, 503));
        });

        var result = await Client(transport).FetchAsync(Region.Cn, Build, cancel.Token);

        Assert.Equal(SharedFetchStatus.Cancelled, result.Status);
        Assert.Single(transport.Requests);
    }

    [Fact]
    public async Task EnablingTheKillSwitchDuringAFailedRequestStopsAllLaterSources()
    {
        var disabled = false;
        var transport = new FakeSharedTransport().Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), (uri, _) =>
        {
            disabled = true;
            return Task.FromResult(Status(uri, 503));
        });
        var client = new SharedCalibrationClient(transport.Send, readEnvironment: _ => disabled ? "1" : null);

        var result = await client.FetchAsync(Region.Cn, Build);

        Assert.Equal(SharedFetchStatus.Disabled, result.Status);
        Assert.Single(transport.Requests);
    }

    // ---------------------------------------------------------------------- kill switch

    [Theory]
    [InlineData("1", true)]
    [InlineData("true", true)]
    [InlineData(" yes ", true)]
    [InlineData(null, false)]
    [InlineData("", false)]
    [InlineData("  ", false)]
    [InlineData("0", false)]
    [InlineData("false", false)]
    [InlineData("FALSE", false)]
    public void TheKillSwitchIsOnForAnyValueButEmptyZeroOrFalse(string? value, bool disabled)
    {
        Assert.Equal(disabled, SharedCalibrationClient.IsDisabled(value));
    }

    [Fact]
    public async Task TheKillSwitchStopsTheFetchBeforeTheTransportIsTouched()
    {
        var transport = new FakeSharedTransport();
        string? asked = null;
        var client = new SharedCalibrationClient(transport.Send, readEnvironment: name =>
        {
            asked = name;
            return "1";
        });

        var result = await client.FetchAsync(Region.Cn, Build);

        Assert.Equal(SharedFetchStatus.Disabled, result.Status);
        Assert.Equal("MR_DISABLE_SHARED_FETCH", SharedCalibrationClient.DisableVariable);
        Assert.Equal(SharedCalibrationClient.DisableVariable, asked);
        Assert.Empty(transport.Requests);
        Assert.Empty(result.IndexAttempts);
        Assert.Empty(result.Candidates);
    }

    [Fact]
    public async Task OnlyAKnownRegionAndAValidBuildCanBeFetched()
    {
        var transport = new FakeSharedTransport();
        var client = Client(transport);

        await Assert.ThrowsAsync<ArgumentException>(() => client.FetchAsync(Region.Unknown, Build));
        await Assert.ThrowsAsync<ArgumentException>(() => client.FetchAsync(Region.Cn, "../x"));
        Assert.Empty(transport.Requests);
    }

    // ------------------------------------------------------------------------ happy path

    [Fact]
    public async Task TheFirstSourceThatAnswersSuppliesTheIndexAndTheCodes()
    {
        var few = Code(0xF001);
        var many = Code(0xF002);
        var transport = Serve(new FakeSharedTransport(), Source.GithubRaw, Index(Entry(few.Sha, submitters: 1), Entry(many.Sha, submitters: 4)), few, many);

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(SharedFetchStatus.Ok, result.Status);
        Assert.Equal(new[] { new SharedSourceAttempt(Source.GithubRaw, Outcome.Ok, 200) }, result.IndexAttempts);
        Assert.Equal(new[] { many.Sha, few.Sha }, result.Candidates.Select(candidate => candidate.CodeSha256));
        var first = result.Candidates[0];
        Assert.Equal(many.Code, first.Code);
        Assert.Equal(many.Payload, first.Payload);
        Assert.Equal(4, first.Submitters);
        Assert.Equal(Commit, first.Commit);
        Assert.Equal(new DateTimeOffset(2026, 9, 15, 8, 0, 0, TimeSpan.Zero), first.FirstPublishedAtUtc);
        Assert.Empty(result.Discards);
        Assert.Empty(result.SkippedEntries);
        Assert.Equal(3, transport.Requests.Count);
        Assert.All(transport.Requests, uri => Assert.Equal(SharedCalibrationClient.HostFor(Source.GithubRaw), uri.Host));
    }

    /// <summary>Plan §20.3: what the index says about each code beyond its identity travels with the downloaded code.</summary>
    [Fact]
    public async Task TheConflictMarkAndTheShapePriorTravelWithEachDownloadedCode()
    {
        var prior = Code(0xF001);
        var against = Code(0xF002);
        var unknown = Code(0xF003);
        var index = Index(
            SharedCalibrationIndexTests.Entry(prior.Sha, published: "2026-09-15T08:00:00Z", conflicting: true, shapePrior: true),
            SharedCalibrationIndexTests.Entry(against.Sha, published: "2026-09-14T08:00:00Z", shapePrior: false),
            SharedCalibrationIndexTests.Entry(unknown.Sha, published: "2026-09-13T08:00:00Z"));
        var transport = Serve(new FakeSharedTransport(), Source.GithubRaw, index, prior, against, unknown);

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(new[] { unknown.Sha, against.Sha, prior.Sha }, result.Candidates.Select(candidate => candidate.CodeSha256));
        Assert.Equal(new bool?[] { null, false, true }, result.Candidates.Select(candidate => candidate.ShapePrior));
        Assert.Equal(new[] { false, false, true }, result.Candidates.Select(candidate => candidate.Conflicting));
    }

    [Fact]
    public async Task EachFailingSourceIsRecordedAndTheNextOneIsTriedInOrder()
    {
        var code = Code(0xF001);
        var transport = new FakeSharedTransport()
            .Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw),
                (_, _) => throw new HttpRequestException(HttpRequestError.NameResolutionError, "no such host"))
            .Serve(SharedCalibrationClient.IndexUri(Source.CdnPrimary), (uri, _) => Task.FromResult(Status(uri, 503)));
        Serve(transport, Source.CdnFallback, Index(Entry(code.Sha)), code);

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(new[] { Outcome.DnsOrConnect, Outcome.HttpStatus, Outcome.HttpStatus, Outcome.Ok }, result.IndexAttempts.Select(attempt => attempt.Outcome));
        Assert.Equal(new[] { Source.GithubRaw, Source.Gitcode, Source.CdnPrimary, Source.CdnFallback }, result.IndexAttempts.Select(attempt => attempt.Source));
        Assert.Equal("NAME_RESOLUTION_ERROR", result.IndexAttempts[0].Detail);
        Assert.Equal(503, result.IndexAttempts[2].HttpStatus);
        Assert.Equal(SharedFetchStatus.Ok, result.Status);
        Assert.Single(result.Candidates);
        // The code is requested first from the source that supplied the index: that source is known to answer.
        Assert.Equal(5, transport.Requests.Count);
        Assert.Equal(SharedCalibrationClient.HostFor(Source.CdnFallback), transport.Requests[4].Host);
    }

    [Fact]
    public async Task AtMostEightCodesAreDownloadedInTheIndexOrder()
    {
        var codes = Enumerable.Range(0, 10).Select(i => Code(0xF000 + i)).ToArray();
        var index = Index(codes.Select((code, i) => (JsonNode)Entry(code.Sha, submitters: 10 - i)).ToArray());
        var transport = Serve(new FakeSharedTransport(), Source.GithubRaw, index, codes);

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(codes.Take(SharedCalibrationIndex.MaxCandidates).Select(code => code.Sha), result.Candidates.Select(c => c.CodeSha256));
        Assert.Equal(1 + SharedCalibrationIndex.MaxCandidates, transport.Requests.Count);
    }

    /// <summary>
    /// Review 2026-12-16, M9: given the template in force, codes the index marks as made against another one are passed
    /// over before the eight downloads are chosen, so they cannot take every slot; a code whose entry names no template, as
    /// in an index from before the field existed, is still downloaded. Without a template every code counts, as before.
    /// </summary>
    [Fact]
    public async Task CodesOfAnotherTemplateDoNotTakeTheEightDownloads()
    {
        var template = Code(0xF000).Payload.TemplateSha256;
        var other = template.StartsWith('0') ? new string('1', 64) : new string('0', 64);
        var older = Enumerable.Range(1, SharedCalibrationIndex.MaxCandidates)
            .Select(i => Code(0xF000 + i).Payload with { TemplateSha256 = other })
            .Select(payload => new Published(ShareCode.Sha256(payload), ShareCode.Encode(payload), payload))
            .ToArray();
        var mine = Code(0xF100);
        var unnamed = Code(0xF101);
        var entries = older.Select(code => (JsonNode)SharedCalibrationIndexTests.Entry(code.Sha, submitters: 9, templateSha12: other[..12]))
            .Append(SharedCalibrationIndexTests.Entry(mine.Sha, templateSha12: template[..12]))
            .Append(Entry(unnamed.Sha, submitters: 2))
            .ToArray();
        var transport = Serve(new FakeSharedTransport(), Source.GithubRaw, Index(entries), older.Append(mine).Append(unnamed).ToArray());

        var result = await Client(transport).FetchAsync(Region.Cn, Build, template, CancellationToken.None);

        Assert.Equal(SharedFetchStatus.Ok, result.Status);
        Assert.Equal(new[] { unnamed.Sha, mine.Sha }, result.Candidates.Select(candidate => candidate.CodeSha256));
        Assert.Equal(3, transport.Requests.Count);
        // Every entry of the build still reaches the store's hints, whatever its template.
        Assert.Equal(older.Length + 2, result.IndexEntries.Count);
        var any = await Client(transport).FetchAsync(Region.Cn, Build);
        // Equal submitters and age: the hash orders them.
        Assert.Equal(older.Select(code => code.Sha).Order(StringComparer.Ordinal), any.Candidates.Select(candidate => candidate.CodeSha256));
        await Assert.ThrowsAsync<ArgumentException>(() => Client(transport).FetchAsync(Region.Cn, Build, "abc", CancellationToken.None));
    }

    [Fact]
    public async Task ARevokedCodeIsNeverDownloadedButIsReported()
    {
        var revoked = Code(0xF001);
        var kept = Code(0xF002);
        var transport = Serve(new FakeSharedTransport(), Source.GithubRaw, Index(Entry(revoked.Sha, submitters: 9, revoked: true), Entry(kept.Sha)), revoked, kept);

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(kept.Sha, Assert.Single(result.Candidates).CodeSha256);
        Assert.Equal(new[] { revoked.Sha }, result.RevokedCodeSha256s);
        Assert.DoesNotContain(transport.Requests, uri => uri.AbsolutePath.Contains(revoked.Sha[..12], StringComparison.Ordinal));
    }

    [Fact]
    public async Task EntriesTheIndexCouldNotReadAreReportedAndTheRestIsUsed()
    {
        var code = Code(0xF001);
        var broken = Entry(code.Sha);
        broken.Remove("commit");
        var transport = Serve(new FakeSharedTransport(), Source.GithubRaw, Index(broken, Entry(code.Sha)), code);

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal("MISSING:commit", Assert.Single(result.SkippedEntries).Reason);
        Assert.Single(result.Candidates);
    }

    [Fact]
    public async Task NothingPublishedForThisBuildDownloadsNoCode()
    {
        var elsewhere = Code(0xF001, build: "2026.08.05.0000.0000");
        var transport = new FakeSharedTransport().Serve(
            SharedCalibrationClient.IndexUri(Source.GithubRaw),
            Index(SharedCalibrationIndexTests.Entry(elsewhere.Sha, build: "2026.08.05.0000.0000")));

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(SharedFetchStatus.NoneForBuild, result.Status);
        Assert.Empty(result.Candidates);
        Assert.Single(transport.Requests);
    }

    [Fact]
    public async Task WhenEverySourceFailsTheIndexIsUnavailableAndEachSourceSaysWhy()
    {
        var transport = new FakeSharedTransport();

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(SharedFetchStatus.IndexUnavailable, result.Status);
        Assert.Equal(
            SharedCalibrationClient.SourceOrder.Select(source => new SharedSourceAttempt(source, Outcome.HttpStatus, 404)),
            result.IndexAttempts);
        Assert.Empty(result.Candidates);
    }

    // ------------------------------------------------------------------ what is refused

    [Theory]
    [InlineData(301)]
    [InlineData(302)]
    [InlineData(307)]
    [InlineData(308)]
    public async Task ARedirectIsRefusedAndNeverFollowed(int status)
    {
        var transport = new FakeSharedTransport();
        foreach (var source in SharedCalibrationClient.SourceOrder)
        {
            transport.Serve(SharedCalibrationClient.IndexUri(source), (uri, _) => Task.FromResult(Status(uri, status)));
        }

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(SharedFetchStatus.IndexUnavailable, result.Status);
        Assert.All(result.IndexAttempts, attempt =>
        {
            Assert.Equal(Outcome.RedirectRefused, attempt.Outcome);
            Assert.Equal(status, attempt.HttpStatus);
        });
        Assert.Equal(4, transport.Requests.Count);
    }

    [Fact]
    public async Task AnAnswerFromAnywhereButTheRequestedAddressIsRefused()
    {
        var body = "{}"u8.ToArray();
        var transport = new FakeSharedTransport()
            .Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), (_, _) => Task.FromResult(
                new SharedTransportResponse(200, new Uri("https://example.invalid/index.json"), body.Length, new MemoryStream(body))))
            .Serve(SharedCalibrationClient.IndexUri(Source.CdnPrimary), (uri, _) => Task.FromResult(
                new SharedTransportResponse(200, new UriBuilder(uri) { Scheme = Uri.UriSchemeHttp, Port = -1 }.Uri, body.Length, new MemoryStream(body))))
            .Serve(SharedCalibrationClient.IndexUri(Source.CdnFallback), (uri, _) => Task.FromResult(
                new SharedTransportResponse(200, new Uri(uri, "/elsewhere.json"), body.Length, new MemoryStream(body))));

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(
            new[] { Outcome.HostRefused, Outcome.HttpStatus, Outcome.HostRefused, Outcome.RedirectRefused },
            result.IndexAttempts.Select(attempt => attempt.Outcome));
    }

    [Fact]
    public async Task ABodyDeclaredLargerThanTheCapIsRefusedWithoutReadingIt()
    {
        var stream = new EndlessStream();
        var transport = new FakeSharedTransport().Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), (uri, _) => Task.FromResult(
            new SharedTransportResponse(200, uri, SharedCalibrationClient.MaxIndexBytes + 1, stream)));

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(Outcome.TooLarge, result.IndexAttempts[0].Outcome);
        Assert.Equal(0, stream.Served);
    }

    [Fact]
    public async Task AnUndeclaredOversizedBodyIsAbandonedAsSoonAsTheCapIsPassed()
    {
        var stream = new EndlessStream();
        var transport = new FakeSharedTransport().Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), (uri, _) => Task.FromResult(
            new SharedTransportResponse(200, uri, null, stream)));

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(Outcome.TooLarge, result.IndexAttempts[0].Outcome);
        Assert.InRange(stream.Served, SharedCalibrationClient.MaxIndexBytes + 1, SharedCalibrationClient.MaxIndexBytes + EndlessStream.Chunk);
    }

    /// <summary>
    /// The capped read the bounded clients share - this one, the duty community client and the update check - stops at
    /// its budget even when the body keeps arriving and ignores the cancellation. The update check's own copy did; it
    /// uses this one since review 2026-12-16 (D).
    /// </summary>
    [Fact]
    public async Task TheCappedReadStopsAtItsBudgetEvenWhenTheBodyIgnoresIt()
    {
        var stream = new EndlessStream();
        using var budget = new CancellationTokenSource();
        budget.Cancel();

        await Assert.ThrowsAsync<OperationCanceledException>(() =>
            SharedCalibrationClient.ReadCappedAsync(stream, SharedCalibrationClient.MaxIndexBytes, budget.Token));
        Assert.Equal(0, stream.Served);
    }

    [Fact]
    public async Task AnIndexOfExactlyTheCapIsAccepted()
    {
        var code = Code(0xF001);
        var index = Index(Entry(code.Sha));
        var padded = index.Concat(Enumerable.Repeat((byte)' ', SharedCalibrationClient.MaxIndexBytes - index.Length)).ToArray();
        var transport = Serve(new FakeSharedTransport(), Source.GithubRaw, padded, code);

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(Outcome.Ok, result.IndexAttempts[0].Outcome);
        Assert.Equal(SharedFetchStatus.Ok, result.Status);
    }

    [Fact]
    public async Task ASourceThatHangsTimesOutAndTheNextSourceIsTried()
    {
        var code = Code(0xF001);
        var transport = new FakeSharedTransport().Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), async (_, token) =>
        {
            await Task.Delay(Timeout.Infinite, token);
            throw new InvalidOperationException("the delay never ends on its own");
        });
        Serve(transport, Source.Gitcode, Index(Entry(code.Sha)), code);

        var result = await Client(transport, TimeSpan.FromMilliseconds(100)).FetchAsync(Region.Cn, Build);

        Assert.Equal(new[] { Outcome.Timeout, Outcome.Ok }, result.IndexAttempts.Select(attempt => attempt.Outcome));
        Assert.Equal(SharedFetchStatus.Ok, result.Status);
    }

    [Fact]
    public async Task ABodyThatStopsArrivingTimesOutToo()
    {
        var transport = new FakeSharedTransport().Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), (uri, _) => Task.FromResult(
            new SharedTransportResponse(200, uri, null, new StallingStream())));

        var result = await Client(transport, TimeSpan.FromMilliseconds(100)).FetchAsync(Region.Cn, Build);

        Assert.Equal(Outcome.Timeout, result.IndexAttempts[0].Outcome);
    }

    [Fact]
    public async Task FailuresAreClassifiedAndNeverThrown()
    {
        var transport = new FakeSharedTransport()
            .Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), (_, _) =>
                throw new HttpRequestException(HttpRequestError.SecureConnectionError, "handshake", new AuthenticationException()))
            .Serve(SharedCalibrationClient.IndexUri(Source.CdnPrimary), (uri, _) => Task.FromResult(
                new SharedTransportResponse(200, uri, null, new FailingStream())));
        // The fake hands every failure back as a faulted task; this transport throws before it returns one.
        var client = new SharedCalibrationClient(
            (uri, token) => uri == SharedCalibrationClient.IndexUri(Source.CdnFallback)
                ? throw new InvalidOperationException("surprise")
                : transport.Send(uri, token),
            TimeSpan.FromSeconds(5),
            _ => null);

        var result = await client.FetchAsync(Region.Cn, Build);

        Assert.Equal(new[] { Outcome.TlsFailed, Outcome.HttpStatus, Outcome.ReadFailed, Outcome.TransportFailed }, result.IndexAttempts.Select(attempt => attempt.Outcome));
        Assert.Equal("InvalidOperationException", result.IndexAttempts[3].Detail);
        Assert.Equal(SharedFetchStatus.IndexUnavailable, result.Status);
    }

    [Fact]
    public async Task AMirrorServingSomethingThatIsNotAnIndexFallsThroughToTheNext()
    {
        var code = Code(0xF001);
        var transport = new FakeSharedTransport().Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), "<html>blocked</html>"u8.ToArray());
        Serve(transport, Source.Gitcode, Index(Entry(code.Sha)), code);

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(new SharedSourceAttempt(Source.GithubRaw, Outcome.Malformed, 200, "NOT_JSON"), result.IndexAttempts[0]);
        Assert.Equal(Outcome.Ok, result.IndexAttempts[1].Outcome);
        Assert.Equal(SharedFetchStatus.Ok, result.Status);
    }

    [Fact]
    public async Task AMirrorServingAnIndexWithALoneSurrogateKeyFallsThroughToTheNext()
    {
        var code = Code(0xF001);
        var damaged = Encoding.UTF8.GetString(Index(Entry(code.Sha)))
            .Replace("{\"region\"", "{\"\\ud800\":1,\"region\"", StringComparison.Ordinal);
        var transport = new FakeSharedTransport().Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), Encoding.UTF8.GetBytes(damaged));
        Serve(transport, Source.Gitcode, Index(Entry(code.Sha)), code);

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(new SharedSourceAttempt(Source.GithubRaw, Outcome.Malformed, 200, "NOT_JSON"), result.IndexAttempts[0]);
        Assert.Equal(SharedFetchStatus.Ok, result.Status);
        Assert.Equal(code.Sha, Assert.Single(result.Candidates).CodeSha256);
    }

    [Fact]
    public async Task ACodeThatDoesNotHashToItsEntryIsRefusedAndAnotherMirrorIsTried()
    {
        var code = Code(0xF001);
        var impostor = Code(0xBAD0);
        var transport = new FakeSharedTransport()
            .Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), Index(Entry(code.Sha)))
            .Serve(CodeAt(Source.GithubRaw, code.Sha), Encoding.UTF8.GetBytes(impostor.Code))
            .Serve(CodeAt(Source.CdnPrimary, code.Sha), Encoding.UTF8.GetBytes(code.Code));

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(code.Sha, Assert.Single(result.Candidates).CodeSha256);
        Assert.Empty(result.Discards);
    }

    public static TheoryData<string, string, string> DiscardedCodes() => new()
    {
        { "hash", "MRC1.impostor", "HASH_MISMATCH" },
        { "undecodable", "MRC1.!!!", "UNDECODABLE:E_SHARE_CODE_CHARACTERS" },
        { "ill-formed text", ShareCodeTests.IllFormedCode(), "UNDECODABLE:E_SHARE_CODE_JSON" },
        { "unreachable", "", "UNREACHABLE" },
    };

    [Theory]
    [MemberData(nameof(DiscardedCodes))]
    public async Task ACodeNoMirrorServesCorrectlyIsDiscardedWithAReason(string why, string served, string reason)
    {
        var code = Code(0xF001);
        var body = served == "MRC1.impostor" ? Code(0xBAD0).Code : served;
        var transport = new FakeSharedTransport().Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), Index(Entry(code.Sha)));
        if (body.Length > 0)
        {
            transport.Serve(CodeAt(Source.GithubRaw, code.Sha), Encoding.UTF8.GetBytes(body));
        }

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal(SharedFetchStatus.CodesUnavailable, result.Status);
        var discard = Assert.Single(result.Discards);
        Assert.Equal(code.Sha, discard.CodeSha256);
        Assert.True(reason == discard.Reason, why + ": " + discard.Reason);
        Assert.Equal(SharedCalibrationClient.SourceOrder, discard.Attempts.Select(attempt => attempt.Source));
    }

    [Theory]
    [InlineData("game_build")]
    [InlineData("match_source")]
    [InlineData("template_sha12")]
    public async Task ACodeThatHashesCorrectlyButDescribesSomethingElseIsDiscarded(string field)
    {
        var code = field == "game_build" ? Code(0xF001, build: "2026.08.05.0000.0000") : Code(0xF001);
        var entry = Entry(code.Sha, matchSource: field == "match_source" ? "MARKER_OFFSET" : "ANNOUNCEMENT");
        if (field == "template_sha12")
        {
            entry["template_sha12"] = code.Payload.TemplateSha256.StartsWith('0') ? "111111111111" : "000000000000";
        }
        var transport = new FakeSharedTransport()
            .Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), Index(entry))
            .Serve(CodeAt(Source.GithubRaw, code.Sha), Encoding.UTF8.GetBytes(code.Code));

        var result = await Client(transport).FetchAsync(Region.Cn, Build);

        Assert.Equal("PAYLOAD_MISMATCH:" + field, Assert.Single(result.Discards).Reason);
        Assert.Empty(result.Candidates);
    }

    // ---------------------------------------------------------------------- cancellation

    [Fact]
    public async Task CancellingBeforeTheFetchStartsSendsNothing()
    {
        var transport = new FakeSharedTransport();
        using var cancel = new CancellationTokenSource();
        cancel.Cancel();

        var result = await Client(transport).FetchAsync(Region.Cn, Build, cancel.Token);

        Assert.Equal(SharedFetchStatus.Cancelled, result.Status);
        Assert.Empty(transport.Requests);
    }

    [Fact]
    public async Task CancellingMidFetchStopsWithoutThrowing()
    {
        using var cancel = new CancellationTokenSource();
        var transport = new FakeSharedTransport().Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), async (_, token) =>
        {
            cancel.Cancel();
            await Task.Delay(Timeout.Infinite, token);
            throw new InvalidOperationException("the delay never ends on its own");
        });

        var result = await Client(transport).FetchAsync(Region.Cn, Build, cancel.Token);

        Assert.Equal(SharedFetchStatus.Cancelled, result.Status);
        Assert.Equal(new[] { new SharedSourceAttempt(Source.GithubRaw, Outcome.Cancelled) }, result.IndexAttempts);
        Assert.Single(transport.Requests);
    }

    /// <summary>
    /// Audit 2026-12-06, E-3. A fetch stopped while it downloads codes - the Collector closing, say - has already read
    /// its index, and the index's revocations are an answer: they go with the cancelled result and the store keeps
    /// them, so a code the repository revoked is not used again after a restart while the six-hour throttle holds the
    /// next fetch back.
    /// </summary>
    [Fact]
    public async Task CancellingWhileCodesDownloadKeepsWhatTheIndexRevoked()
    {
        var revoked = Code(0xF001);
        var listed = Code(0xF002);
        using var cancel = new CancellationTokenSource();
        var transport = new FakeSharedTransport()
            .Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw),
                Index(Entry(revoked.Sha, submitters: 9, revoked: true), Entry(listed.Sha)))
            .Serve(CodeAt(Source.GithubRaw, listed.Sha), async (_, token) =>
            {
                cancel.Cancel();
                await Task.Delay(Timeout.Infinite, token);
                throw new InvalidOperationException("the delay never ends on its own");
            });

        var result = await Client(transport).FetchAsync(Region.Cn, Build, cancel.Token);

        Assert.Equal(SharedFetchStatus.Cancelled, result.Status);
        Assert.True(result.IndexWasRead);
        Assert.Equal(new[] { revoked.Sha }, result.RevokedCodeSha256s);
        Assert.Contains(result.IndexEntries, entry => entry.CodeSha256 == listed.Sha);
        using var root = new TempDirectory("SharedFetchTests");
        var store = new SharedCalibrationStore(root.Path);
        Assert.True(store.RecordFetch(Region.Cn, Build, SharedCalibrationIndexTests.Sha('e'), result, DateTimeOffset.UtcNow).Recorded);
        Assert.Equal(new[] { revoked.Sha }, store.RevokedCodes(Region.Cn, Build));
    }

    // ------------------------------------------------------------------ what is recorded

    [Fact]
    public async Task TheResultNamesSourcesNeverAddresses()
    {
        var code = Code(0xF001);
        var transport = new FakeSharedTransport().Serve(SharedCalibrationClient.IndexUri(Source.GithubRaw), (uri, _) => Task.FromResult(Status(uri, 500)));
        Serve(transport, Source.CdnPrimary, Index(Entry(code.Sha), Entry(Code(0xF002).Sha)), code);

        var result = await Client(transport).FetchAsync(Region.Cn, Build);
        var text = JsonSerializer.Serialize(result);

        Assert.NotEmpty(result.Discards);
        Assert.DoesNotContain("://", text, StringComparison.Ordinal);
        Assert.All(SharedCalibrationClient.AllowedHosts, host => Assert.DoesNotContain(host, text, StringComparison.OrdinalIgnoreCase));
        Assert.DoesNotContain(SharedCalibrationClient.Repository, text, StringComparison.Ordinal);
    }

    // ------------------------------------------------------------ production transport

    [Fact]
    public void TheProductionHandlerFollowsNoRedirectKeepsNoCookieAndSendsNoCredential()
    {
        using var handler = SharedCalibrationClient.CreateHandler();

        Assert.False(handler.AllowAutoRedirect);
        Assert.False(handler.UseCookies);
        Assert.True(handler.UseProxy);
        Assert.Null(handler.Proxy);
        Assert.Null(handler.Credentials);
        Assert.Null(handler.DefaultProxyCredentials);
        Assert.False(handler.PreAuthenticate);
        Assert.Equal(DecompressionMethods.None, handler.AutomaticDecompression);
        Assert.Equal(SharedCalibrationClient.DefaultSourceTimeout, handler.ConnectTimeout);
        Assert.Equal(TimeSpan.FromSeconds(10), SharedCalibrationClient.DefaultSourceTimeout);
        Assert.Equal(64 * 1024, SharedCalibrationClient.MaxIndexBytes);
        Assert.Equal(4 * 1024, SharedCalibrationClient.MaxCodeBytes);
    }

    [Fact]
    public void TheProductionRequestIsAPlainGetCarryingOnlyTheUserAgent()
    {
        using var request = SharedCalibrationClient.CreateRequest(SharedCalibrationClient.IndexUri(Source.GithubRaw));

        Assert.Equal(HttpMethod.Get, request.Method);
        Assert.Null(request.Content);
        Assert.Equal(new Version(1, 1), request.Version);
        var header = Assert.Single(request.Headers);
        Assert.Equal("User-Agent", header.Key);
        Assert.Equal(new[] { "MentorRecorder" }, header.Value);
        Assert.Equal("MentorRecorder", SharedCalibrationClient.UserAgent);
        Assert.Equal(string.Empty, request.RequestUri!.Query);
    }

    // --------------------------------------------------------------------------- fakes

    /// <summary>Serves whitespace indefinitely, one chunk per read, counting the bytes served.</summary>
    private sealed class EndlessStream : AsyncOnlyStream
    {
        public const int Chunk = 1024;

        public long Served { get; private set; }

        public override ValueTask<int> ReadAsync(Memory<byte> buffer, CancellationToken cancellationToken = default)
        {
            var count = Math.Min(buffer.Length, Chunk);
            buffer.Span[..count].Fill((byte)' ');
            Served += count;
            return ValueTask.FromResult(count);
        }
    }
}
