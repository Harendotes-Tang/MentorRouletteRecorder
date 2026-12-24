using System.Globalization;
using System.Net;
using System.Net.Http.Headers;
using System.Text;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Sharing;
using MentorRecorder.Collector.Reference;

namespace MentorRecorder.Collector.Community;

internal sealed class CommunityHttp
{
    internal sealed class RateLimited(DateTimeOffset retryAt) : HttpRequestException
    {
        internal DateTimeOffset RetryAt { get; } = retryAt;
    }

    private static DateTimeOffset? RateLimitUntil(HttpResponseMessage response)
    {
        var retry = response.Headers.RetryAfter;
        var exhausted = response.Headers.TryGetValues("x-ratelimit-remaining", out var remaining) && remaining.Contains("0");
        if (response.StatusCode != HttpStatusCode.TooManyRequests &&
            (response.StatusCode != HttpStatusCode.Forbidden || (retry is null && !exhausted)))
            return null;
        var now = DateTimeOffset.UtcNow;
        var retryAt = retry?.Date ?? (retry?.Delta is { } delay ? now + delay : now.AddMinutes(1));
        if (exhausted && response.Headers.TryGetValues("x-ratelimit-reset", out var values) &&
            long.TryParse(values.FirstOrDefault(), NumberStyles.None, CultureInfo.InvariantCulture, out var reset) &&
            reset >= 0 && reset <= DateTimeOffset.MaxValue.ToUnixTimeSeconds())
        {
            var resetAt = DateTimeOffset.FromUnixTimeSeconds(reset);
            if (resetAt > retryAt) retryAt = resetAt;
        }
        return retryAt > now ? retryAt : now.AddMinutes(1);
    }

    internal const string Repository = "Harendotes-Tang/MentorRecorder-Calibrations";
    internal const string Api = "https://api.github.com/repos/" + Repository;
    internal const string ActionsApi = Api + "/actions";
    internal const string GraphQl = "https://api.github.com/graphql";
    internal const string Github = "https://github.com";
    internal const string RawRoot = "https://raw.githubusercontent.com/" + Repository + "/";
    internal const string MirrorRoot = "https://api.gitcode.com/api/v5/repos/" + Repository + "/raw/";

    /// <summary>Budget of one request: connect, headers and body together.</summary>
    internal static readonly TimeSpan RequestTimeout = TimeSpan.FromSeconds(12);

    // The hosts of the addresses above, and no other: an address is checked against them before it is sent.
    private static readonly string[] Hosts =
        new[] { Api, Github, RawRoot, MirrorRoot }.Select(address => new Uri(address).Host).Distinct().ToArray();

    // The shared calibration client's hardened handler (review 2026-12-16, D): until then an HttpClientHandler with
    // neither a connect timeout, a cap on response headers nor a bounded connection lifetime.
    private static readonly HttpClient Client = new(CreateHandler()) { Timeout = RequestTimeout };

    internal static SocketsHttpHandler CreateHandler() => SharedCalibrationClient.CreateHandler(RequestTimeout);

    /// <summary>True for an https address on one of the fixed hosts this client asks, without user information or port.</summary>
    /// <param name="url">Address about to be sent.</param>
    internal static bool IsAllowedAddress(string url) =>
        Uri.TryCreate(url, UriKind.Absolute, out var uri) && SharedCalibrationClient.IsHttpsOrigin(uri, Hosts);

    // After this delay, also ask GitCode. Community files use the first usable response.
    // Regional pools give GitHub priority within its timeout because the mirror can lag.
    private static readonly TimeSpan SlowAfter = TimeSpan.FromSeconds(3);

    internal delegate Task<byte[]?> StartPublicationRequest(Func<Task<byte[]?>> send);

    internal delegate Task<byte[]?> PublicationFetcher(string revision, string file, int maxBytes,
        Func<byte[], bool> accept, CancellationToken cancellationToken, StartPublicationRequest startRequest);

    internal static Task<byte[]?> GetPublicationAsync(string revision, string file, int maxBytes,
        Func<byte[], bool> accept, CancellationToken cancellationToken, StartPublicationRequest startRequest) =>
        GetPublicationAsync(revision, file,
            (url, token) => SendAsync(HttpMethod.Get, url, null, null, maxBytes, token), SlowAfter, cancellationToken,
            accept, startRequest);

    // Keep the region-to-path mapping closed. No text from IPC or the local installation
    // becomes part of the request. The pool service checks its own consent at each send.
    internal static string MentorPoolPath(Region region) => region switch
    {
        Region.Cn => "mentor-pool/v1/cn.json",
        Region.Tc => "mentor-pool/v1/tc.json",
        Region.Global => "mentor-pool/v1/global.json",
        _ => throw new ArgumentOutOfRangeException(nameof(region)),
    };

    internal static Task<byte[]?> GetMentorPoolAsync(Region region, Func<byte[], bool> accept,
        CancellationToken cancellationToken, StartPublicationRequest startRequest) =>
        GetMentorPoolAsync(region, (url, token) =>
        {
            token.ThrowIfCancellationRequested();
            if (MentorPoolService.KillSwitchSet())
                throw new OperationCanceledException(token);
            return SendAsync(HttpMethod.Get, url, null, null, MentorPoolService.MaxBytes, token);
        }, SlowAfter, cancellationToken, accept, startRequest);

    internal static Task<byte[]?> GetMentorPoolAsync(Region region,
        Func<string, CancellationToken, Task<byte[]?>> send, TimeSpan slowAfter, CancellationToken cancellationToken,
        Func<byte[], bool> accept, StartPublicationRequest startRequest) =>
        GetPublicFileAsync("main", MentorPoolPath(region), send, slowAfter, cancellationToken,
            accept, startRequest, preferPrimary: true);

    internal static Task<byte[]?> GetPublicationAsync(string revision, string file,
        Func<string, CancellationToken, Task<byte[]?>> send, TimeSpan slowAfter, CancellationToken cancellationToken,
        Func<byte[], bool>? accept = null, StartPublicationRequest? startRequest = null) =>
        GetPublicFileAsync(revision, "community/v1/" + file, send, slowAfter, cancellationToken, accept, startRequest, preferPrimary: false);

    /// <summary>
    /// Returns the file, or null only when both GitHub and the mirror report it missing. A reply
    /// that <paramref name="accept"/> refuses, or that is over the size limit, does not decide: the
    /// other source is awaited, and only when neither delivers a usable file is the refused reply
    /// returned (or the size error thrown) so that the caller reports it.
    /// When specified, <paramref name="startRequest"/> invokes each send under the caller's current permission.
    /// </summary>
    private static async Task<byte[]?> GetPublicFileAsync(string revision, string path,
        Func<string, CancellationToken, Task<byte[]?>> send, TimeSpan slowAfter, CancellationToken cancellationToken,
        Func<byte[], bool>? accept, StartPublicationRequest? startRequest, bool preferPrimary)
    {
        // Raw GitHub and GitCode receive only a fixed path and a ref. The same download path
        // never accepts an authorization token even if user authentication is active.
        using var abandoned = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        Task<byte[]?> Start(string url)
        {
            Task<byte[]?> Send()
            {
                cancellationToken.ThrowIfCancellationRequested();
                return send(url, abandoned.Token);
            }
            return startRequest is null ? Send() : startRequest(Send);
        }

        try
        {
            var github = Start($"{RawRoot}{revision}/{path}");
            Task<byte[]?>? mirror = null;
            Task<byte[]?> Mirror() => mirror ??= Start($"{MirrorRoot}{path}?ref={revision}");

            var first = github;
            if (await Task.WhenAny(github, Task.Delay(slowAfter, abandoned.Token)).ConfigureAwait(false) != github)
            {
                // A lagging mirror can still serve a valid but outdated regional pool. Start
                // it early, but let the primary finish within its bounded request timeout.
                var fallback = Mirror();
                if (!preferPrimary)
                    first = await Task.WhenAny(github, fallback).ConfigureAwait(false);
            }
            var reply = await Outcome(first, accept, cancellationToken).ConfigureAwait(false);
            if (reply.Content is not null)
                return reply.Content;
            // The mirror when GitHub had nothing usable, GitHub when the mirror answered first without it.
            var other = await Outcome(first == github ? Mirror() : github, accept, cancellationToken)
                .ConfigureAwait(false);
            if (other.Content is not null)
                return other.Content;
            if ((reply.Rejected ?? other.Rejected) is { } rejected)
                return rejected;
            if ((reply.Oversize ?? other.Oversize) is { } oversize)
                throw oversize;
            return reply.Missing && other.Missing ? null : throw new HttpRequestException();
        }
        finally
        {
            // Stops the slower request and the pending delay.
            await abandoned.CancelAsync().ConfigureAwait(false);
        }
    }

    private static async Task<Reply> Outcome(Task<byte[]?> request, Func<byte[], bool>? accept,
        CancellationToken cancellationToken)
    {
        try
        {
            var content = await request.ConfigureAwait(false);
            if (content is not null && accept is not null && !accept(content))
                return new(null, false, content, null);
            return new(content, content is null, null, null);
        }
        catch (FormatException error)
        {
            return new(null, false, null, error);
        }
        catch (Exception error) when (error is HttpRequestException or IOException ||
                                      error is OperationCanceledException && !cancellationToken.IsCancellationRequested)
        {
            return new(null, false, null, null);
        }
    }

    private sealed record Reply(byte[]? Content, bool Missing, byte[]? Rejected, FormatException? Oversize);

    internal static async Task<JsonObject> GithubAsync(HttpMethod method, string url, string? token,
        HttpContent? content, CancellationToken cancellationToken)
    {
        var bytes = await SendAsync(method, url, token, content, 96_000, cancellationToken).ConfigureAwait(false);
        return bytes is null ? throw new HttpRequestException(null, null, HttpStatusCode.NotFound)
            : CommunityContent.ParseObject(bytes);
    }

    private static async Task<byte[]?> SendAsync(HttpMethod method, string url, string? token, HttpContent? content,
        int maxBytes, CancellationToken cancellationToken)
    {
        cancellationToken.ThrowIfCancellationRequested();
        if (!IsAllowedAddress(url))
            throw new ArgumentException("the community client only asks its own fixed https hosts", nameof(url));
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        timeout.CancelAfter(RequestTimeout);
        using var request = new HttpRequestMessage(method, url) { Content = content };
        request.Headers.UserAgent.ParseAdd("MentorRecorder-Community/1");
        if (url.StartsWith(ActionsApi + "/", StringComparison.Ordinal))
        {
            request.Headers.Accept.ParseAdd("application/vnd.github+json");
            // This version returns the specific run ID in the dispatch response.
            request.Headers.Add("X-GitHub-Api-Version", "2026-03-10");
        }
        else
        {
            request.Headers.Accept.ParseAdd("application/json");
        }
        if (token is not null)
            request.Headers.Authorization = new AuthenticationHeaderValue("Bearer", token);
        using var response = await Client.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, timeout.Token)
            .ConfigureAwait(false);
        if (response.StatusCode == HttpStatusCode.NotFound)
            return null;
        if ((url == GraphQl || url.StartsWith(Api + "/issues/comments/", StringComparison.Ordinal)) &&
            RateLimitUntil(response) is { } retryAt)
            throw new RateLimited(retryAt);
        response.EnsureSuccessStatusCode();
        if (response.Content.Headers.ContentLength > maxBytes)
            throw new FormatException("download_limit");
        await using var stream = await response.Content.ReadAsStreamAsync(timeout.Token).ConfigureAwait(false);
        return await SharedCalibrationClient.ReadCappedAsync(stream, maxBytes, timeout.Token).ConfigureAwait(false)
            ?? throw new FormatException("download_limit");
    }

    internal static StringContent Json(JsonObject data) => new(data.ToJsonString(), Encoding.UTF8, "application/json");
}
