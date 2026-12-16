using System.Net;
using System.Security.Authentication;
using System.Text;
using MentorRecorder.Collector.Domain;

namespace MentorRecorder.Collector.Protocol.Sharing;

/// <summary>
/// Downloads shared calibrations (docs/privacy-boundary.md §8.2).
///
/// Of the shared-calibration code this file alone names <c>HttpClient</c> (static rule NET-006, which allows
/// it besides the update, online-speech and duty-community clients) and the source host names (NET-007).
/// Everything else - the pipeline, the store and every test - sees <see cref="SharedCalibrationTransport"/>,
/// a delegate returning a response head and an unread body; <see cref="HttpTransport"/> is the production one.
///
/// Enforced here whatever the transport is:
/// <list type="bullet">
/// <item><see cref="DisableVariable"/> is read on every fetch, before anything is sent.</item>
/// <item>Only the fixed repository on the four <see cref="AllowedHosts"/> is asked, in
/// <see cref="SourceOrder"/>. The Raw API permits exactly one fixed branch or commit ref query;
/// the other sources permit no query, and no source permits a fragment.</item>
/// <item>Each request has its own <see cref="DefaultSourceTimeout"/> covering connect, headers and body.</item>
/// <item>A status outside 2xx fails; 3xx is recorded as a refused redirect and never followed; an
/// answer from any address but the requested one is refused.</item>
/// <item>The body is counted while it is read and abandoned the moment it passes
/// <see cref="MaxIndexBytes"/> or <see cref="MaxCodeBytes"/>.</item>
/// <item>The index is untrusted input (<see cref="SharedCalibrationIndex"/>); a code must decode and
/// hash to its entry and describe the same region, build and match source, and the template its entry names.</item>
/// </list>
/// Every failure becomes an outcome on the result rather than an exception, and the result names
/// sources, never addresses.
/// </summary>
public sealed class SharedCalibrationClient
{
    /// <summary>Owner of the public data repository (working name, plan §1).</summary>
    public const string Owner = "Harendotes-Tang";

    /// <summary>Name of the public data repository (working name, plan §1).</summary>
    public const string Repository = "MentorRecorder-Calibrations";

    /// <summary>Branch the index is read from. Codes are read by commit instead.</summary>
    public const string Branch = "main";

    /// <summary>File name of the index at the repository root.</summary>
    public const string IndexFileName = "index.json";

    /// <summary>The one request header this client sets; deliberately without a version.</summary>
    public const string UserAgent = "MentorRecorder";

    /// <summary>Largest index accepted, in bytes, counted while reading.</summary>
    public const int MaxIndexBytes = 64 * 1024;

    /// <summary>Largest code file accepted, in bytes, counted while reading; the code's own inflate cap applies after.</summary>
    public const int MaxCodeBytes = 4 * 1024;

    /// <summary>Environment variable that stops every fetch before anything is sent (<see cref="IsDisabled"/>).</summary>
    public const string DisableVariable = "MR_DISABLE_SHARED_FETCH";

    /// <summary>Budget of one request to one source: connect, headers and body together.</summary>
    public static readonly TimeSpan DefaultSourceTimeout = TimeSpan.FromSeconds(10);

    private const string RawHost = "raw.githubusercontent.com";
    private const string GitcodeHost = "api.gitcode.com";
    private const string CdnHost = "cdn.jsdelivr.net";
    private const string FastlyHost = "fastly.jsdelivr.net";

    private static readonly UTF8Encoding StrictUtf8 = new(encoderShouldEmitUTF8Identifier: false, throwOnInvalidBytes: true);

    // One process-wide instance: sockets are pooled per handler, and a client per fetch would leave
    // connections behind. Created on first use only, so merely constructing a client sends nothing.
    private static readonly Lazy<HttpClient> Http = new(
        () => new HttpClient(CreateHandler(), disposeHandler: true) { Timeout = Timeout.InfiniteTimeSpan },
        LazyThreadSafetyMode.ExecutionAndPublication);

    private readonly SharedCalibrationTransport _transport;
    private readonly TimeSpan _sourceTimeout;
    private readonly Func<string, string?> _readEnvironment;

    /// <summary>Creates a client over a transport.</summary>
    /// <param name="transport">Sends one request; <see cref="HttpTransport"/> in production.</param>
    /// <param name="sourceTimeout">Budget of one request; <see cref="DefaultSourceTimeout"/> when null.</param>
    /// <param name="readEnvironment">Reads an environment variable; the process environment when null.</param>
    public SharedCalibrationClient(
        SharedCalibrationTransport transport, TimeSpan? sourceTimeout = null, Func<string, string?>? readEnvironment = null)
    {
        ArgumentNullException.ThrowIfNull(transport);
        var timeout = sourceTimeout ?? DefaultSourceTimeout;
        if (timeout <= TimeSpan.Zero)
        {
            throw new ArgumentOutOfRangeException(nameof(sourceTimeout), "the per-source timeout must be positive");
        }

        _transport = transport;
        _sourceTimeout = timeout;
        _readEnvironment = readEnvironment ?? Environment.GetEnvironmentVariable;
    }

    /// <summary>The sources, in the order every request tries them.</summary>
    public static IReadOnlyList<SharedCalibrationSource> SourceOrder { get; } = Array.AsReadOnly(new[]
    {
        SharedCalibrationSource.GithubRaw, SharedCalibrationSource.Gitcode,
        SharedCalibrationSource.CdnPrimary, SharedCalibrationSource.CdnFallback,
    });

    /// <summary>Every host an answer may come from.</summary>
    public static IReadOnlyCollection<string> AllowedHosts { get; } = Array.AsReadOnly(new[] { RawHost, GitcodeHost, CdnHost, FastlyHost });

    /// <summary>Production transport: the process-wide client, no redirects, no cookies, the system proxy.</summary>
    public static SharedCalibrationTransport HttpTransport { get; } = SendAsync;

    /// <summary>The production client. Constructing it sends nothing.</summary>
    public static SharedCalibrationClient CreateDefault() => new(HttpTransport);

    /// <summary>Host name of a source.</summary>
    /// <param name="source">A source.</param>
    public static string HostFor(SharedCalibrationSource source) => source switch
    {
        SharedCalibrationSource.GithubRaw => RawHost,
        SharedCalibrationSource.Gitcode => GitcodeHost,
        SharedCalibrationSource.CdnPrimary => CdnHost,
        SharedCalibrationSource.CdnFallback => FastlyHost,
        _ => throw new ArgumentOutOfRangeException(nameof(source)),
    };

    /// <summary>Address of the index on a source, read from <see cref="Branch"/>.</summary>
    /// <param name="source">A source.</param>
    public static Uri IndexUri(SharedCalibrationSource source) => Address(source, Branch, IndexFileName);

    /// <summary>Address of a code file, pinned to the commit that added it so no cache can serve other content.</summary>
    /// <param name="source">A source.</param>
    /// <param name="commit">Full commit id from the index.</param>
    /// <param name="path">Code path from the index (<see cref="SharedCalibrationIndex.CodePath"/>).</param>
    public static Uri CodeUri(SharedCalibrationSource source, string commit, string path)
    {
        if (!SharedCalibrationIndex.IsCommit(commit))
        {
            throw new ArgumentException("not a commit id", nameof(commit));
        }

        if (!SharedCalibrationIndex.IsCodePath(path))
        {
            throw new ArgumentException("not a code path", nameof(path));
        }

        return Address(source, commit, path);
    }

    /// <summary>
    /// True when a value of <see cref="DisableVariable"/> turns fetching off: anything except empty,
    /// <c>0</c> or <c>false</c>. A kill switch errs towards off.
    /// </summary>
    /// <param name="value">The variable's value, or null when unset.</param>
    public static bool IsDisabled(string? value)
    {
        var trimmed = value?.Trim();
        return !string.IsNullOrEmpty(trimmed) && trimmed != "0" &&
               !trimmed.Equals("false", StringComparison.OrdinalIgnoreCase);
    }

    /// <summary>
    /// Fetches the index and the codes it lists for a region and build, whatever template they were made against.
    /// Never throws once its arguments are valid: cancellation and every network failure end up on the result.
    /// </summary>
    /// <param name="region">CN, TC or GLOBAL.</param>
    /// <param name="gameBuild">Client build (<see cref="SharedCalibrationIndex.IsBuild"/>).</param>
    /// <param name="cancellationToken">Stops the fetch; the result then says CANCELLED.</param>
    public Task<SharedCalibrationFetchResult> FetchAsync(
        Region region, string gameBuild, CancellationToken cancellationToken = default) =>
        FetchAsync(region, gameBuild, templateSha256: null, cancellationToken);

    /// <summary>
    /// Fetches the index and the codes it lists for a region, build and template: an entry the index marks as made
    /// against another template is passed over before the eight are chosen (<see cref="SharedCalibrationIndex.Select"/>).
    /// Never throws once its arguments are valid: cancellation and every network failure end up on the result.
    /// </summary>
    /// <param name="region">CN, TC or GLOBAL.</param>
    /// <param name="gameBuild">Client build (<see cref="SharedCalibrationIndex.IsBuild"/>).</param>
    /// <param name="templateSha256">Template in force, or null for every template.</param>
    /// <param name="cancellationToken">Stops the fetch; the result then says CANCELLED.</param>
    public async Task<SharedCalibrationFetchResult> FetchAsync(
        Region region, string gameBuild, string? templateSha256, CancellationToken cancellationToken)
    {
        if (region is not (Region.Cn or Region.Global or Region.Tc))
        {
            throw new ArgumentException("only CN, TC and GLOBAL have shared calibrations", nameof(region));
        }

        if (!SharedCalibrationIndex.IsBuild(gameBuild))
        {
            throw new ArgumentException("not a client build", nameof(gameBuild));
        }

        if (templateSha256 is not null && !SharedCalibrationIndex.IsSha256(templateSha256))
        {
            throw new ArgumentException("not a lowercase hex SHA-256", nameof(templateSha256));
        }

        if (IsDisabled(_readEnvironment(DisableVariable)))
        {
            return SharedCalibrationFetchResult.Disabled;
        }

        if (cancellationToken.IsCancellationRequested)
        {
            return SharedCalibrationFetchResult.Empty(SharedFetchStatus.Cancelled);
        }

        var attempts = new List<SharedSourceAttempt>();
        foreach (var source in SourceOrder)
        {
            if (StoppedStatus(cancellationToken) is { } stopped)
            {
                return SharedCalibrationFetchResult.Empty(stopped, attempts);
            }

            var (attempt, body) = await GetAsync(source, IndexUri(source), MaxIndexBytes, cancellationToken).ConfigureAwait(false);
            if (StoppedStatus(cancellationToken) is { } stoppedAfterRequest)
            {
                attempts.Add(attempt);
                return SharedCalibrationFetchResult.Empty(stoppedAfterRequest, attempts);
            }

            if (attempt.Outcome == SharedFetchOutcome.Ok)
            {
                var index = SharedCalibrationIndex.Read(body);
                if (index.IsReadable)
                {
                    attempts.Add(attempt);
                    return await FetchCodesAsync(region, gameBuild, templateSha256, source, index, attempts, cancellationToken)
                        .ConfigureAwait(false);
                }

                attempt = attempt with { Outcome = SharedFetchOutcome.Malformed, Detail = index.Refusal };
            }

            attempts.Add(attempt);
            if (attempt.Outcome == SharedFetchOutcome.Cancelled)
            {
                return SharedCalibrationFetchResult.Empty(SharedFetchStatus.Cancelled, attempts);
            }
        }

        return SharedCalibrationFetchResult.Empty(SharedFetchStatus.IndexUnavailable, attempts);
    }

    private async Task<SharedCalibrationFetchResult> FetchCodesAsync(
        Region region,
        string gameBuild,
        string? templateSha256,
        SharedCalibrationSource indexSource,
        SharedIndexReadResult index,
        IReadOnlyList<SharedSourceAttempt> indexAttempts,
        CancellationToken cancellationToken)
    {
        var revoked = SharedCalibrationIndex.Revoked(index.Entries, region, gameBuild);
        var chosen = SharedCalibrationIndex.Select(index.Entries, region, gameBuild, templateSha256);
        // Apply the same duplicate/revocation rules as the download selection, once per identity so
        // the download limit cannot hide a new restriction on a code already cached or in use.
        var entries = index.Entries.GroupBy(entry => entry.CodeSha256, StringComparer.Ordinal)
            .SelectMany(group => SharedCalibrationIndex.Select(group, region, gameBuild))
            .ToArray();
        if (chosen.Count == 0)
        {
            return new SharedCalibrationFetchResult(SharedFetchStatus.NoneForBuild, indexAttempts,
                Array.Empty<SharedCalibrationCandidate>(), Array.Empty<SharedCodeDiscard>(), index.Skipped, revoked)
                { IndexEntries = entries };
        }

        // The source that just served the index is known to answer, so codes are asked there first.
        var order = SourceOrder.Where(source => source == indexSource)
            .Concat(SourceOrder.Where(source => source != indexSource))
            .ToArray();
        var candidates = new List<SharedCalibrationCandidate>();
        var discards = new List<SharedCodeDiscard>();

        // Stopped between codes, the index is still read: its revocations and entries go with the result, so the
        // store keeps them (audit 2026-12-06, E-3). So do the codes obtained so far, unless the kill switch stopped it.
        SharedCalibrationFetchResult Stopped(SharedFetchStatus status)
        {
            IReadOnlyList<SharedCalibrationCandidate> kept = status == SharedFetchStatus.Disabled
                ? Array.Empty<SharedCalibrationCandidate>()
                : candidates;
            return new SharedCalibrationFetchResult(status, indexAttempts, kept, discards, index.Skipped, revoked)
                { IndexEntries = entries, StoppedAfterIndex = true };
        }

        foreach (var entry in chosen)
        {
            if (StoppedStatus(cancellationToken) is { } stopped)
            {
                return Stopped(stopped);
            }

            var (candidate, discard) = await FetchCodeAsync(entry, order, cancellationToken).ConfigureAwait(false);
            if (IsDisabled(_readEnvironment(DisableVariable)))
            {
                return Stopped(SharedFetchStatus.Disabled);
            }

            if (candidate is not null)
            {
                candidates.Add(candidate);
            }

            if (discard is not null)
            {
                discards.Add(discard);
            }

            if (cancellationToken.IsCancellationRequested)
            {
                return Stopped(SharedFetchStatus.Cancelled);
            }
        }

        var status = candidates.Count > 0 ? SharedFetchStatus.Ok : SharedFetchStatus.CodesUnavailable;
        return new SharedCalibrationFetchResult(status, indexAttempts, candidates, discards, index.Skipped, revoked)
            { IndexEntries = entries };
    }

    private async Task<(SharedCalibrationCandidate? Candidate, SharedCodeDiscard? Discard)> FetchCodeAsync(
        SharedIndexEntry entry, IReadOnlyList<SharedCalibrationSource> order, CancellationToken cancellationToken)
    {
        var attempts = new List<SharedSourceAttempt>();
        var reason = "UNREACHABLE";
        foreach (var source in order)
        {
            if (StoppedStatus(cancellationToken) is { } stopped)
            {
                reason = stopped == SharedFetchStatus.Disabled ? "DISABLED" : "CANCELLED";
                break;
            }

            var uri = CodeUri(source, entry.Commit, entry.Path);
            var (attempt, body) = await GetAsync(source, uri, MaxCodeBytes, cancellationToken).ConfigureAwait(false);
            if (StoppedStatus(cancellationToken) is { } stoppedAfterRequest)
            {
                attempts.Add(attempt);
                reason = stoppedAfterRequest == SharedFetchStatus.Disabled ? "DISABLED" : "CANCELLED";
                break;
            }

            if (attempt.Outcome == SharedFetchOutcome.Ok)
            {
                var (candidate, refusal) = Check(entry, body.Span);
                if (candidate is not null)
                {
                    return (candidate, null);
                }

                // Content is pinned to a commit, so a wrong answer is one damaged mirror: try the next.
                reason = refusal!;
                attempt = attempt with { Outcome = SharedFetchOutcome.Malformed, Detail = refusal };
            }

            attempts.Add(attempt);
            if (attempt.Outcome == SharedFetchOutcome.Cancelled)
            {
                reason = reason == "UNREACHABLE" ? "CANCELLED" : reason;
                break;
            }
        }

        return (null, new SharedCodeDiscard(entry.CodeSha256, reason, attempts));
    }

    private static (SharedCalibrationCandidate? Candidate, string? Refusal) Check(SharedIndexEntry entry, ReadOnlySpan<byte> body)
    {
        string text;
        try
        {
            text = StrictUtf8.GetString(SharedCalibrationIndex.WithoutBom(body));
        }
        catch (DecoderFallbackException)
        {
            return (null, "NOT_UTF8");
        }

        var decoded = ShareCode.Decode(text);
        if (decoded.Payload is not { } payload)
        {
            return (null, "UNDECODABLE:" + decoded.Rejection?.Code);
        }

        if (!string.Equals(decoded.CodeSha256, entry.CodeSha256, StringComparison.Ordinal))
        {
            return (null, "HASH_MISMATCH");
        }

        if (payload.Region != entry.Region)
        {
            return (null, "PAYLOAD_MISMATCH:region");
        }

        if (!string.Equals(payload.GameBuild, entry.GameBuild, StringComparison.Ordinal))
        {
            return (null, "PAYLOAD_MISMATCH:game_build");
        }

        if (payload.MatchSource != entry.MatchSource)
        {
            return (null, "PAYLOAD_MISMATCH:match_source");
        }

        if (!SharedCalibrationIndex.IsForTemplate(entry, payload.TemplateSha256))
        {
            return (null, "PAYLOAD_MISMATCH:template_sha12");
        }

        return (new SharedCalibrationCandidate(
            entry.CodeSha256, text.Trim(), payload, entry.Submitters, entry.FirstPublishedAtUtc, entry.Commit, entry.Conflicting,
            entry.ShapePrior, entry.Quarantined, entry.QuarantineEpoch), null);
    }

    private async Task<(SharedSourceAttempt Attempt, ReadOnlyMemory<byte> Body)> GetAsync(
        SharedCalibrationSource source, Uri uri, int maxBytes, CancellationToken cancellationToken)
    {
        using var budget = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        budget.CancelAfter(_sourceTimeout);
        try
        {
            cancellationToken.ThrowIfCancellationRequested();
            if (!IsRequestAllowed(uri))
            {
                return (new SharedSourceAttempt(source, SharedFetchOutcome.HostRefused), default);
            }

            using var response = await _transport(uri, budget.Token).ConfigureAwait(false);
            var status = response.StatusCode;
            if (status is >= 300 and < 400)
            {
                return (new SharedSourceAttempt(source, SharedFetchOutcome.RedirectRefused, status), default);
            }

            if (status is < 200 or >= 300)
            {
                return (new SharedSourceAttempt(source, SharedFetchOutcome.HttpStatus, status), default);
            }

            if (!IsAllowed(response.FinalUri))
            {
                return (new SharedSourceAttempt(source, SharedFetchOutcome.HostRefused, status), default);
            }

            if (!string.Equals(response.FinalUri.AbsoluteUri, uri.AbsoluteUri, StringComparison.Ordinal))
            {
                return (new SharedSourceAttempt(source, SharedFetchOutcome.RedirectRefused, status), default);
            }

            if (response.ContentLength > maxBytes)
            {
                return (new SharedSourceAttempt(source, SharedFetchOutcome.TooLarge, status), default);
            }

            var body = await ReadCappedAsync(response.Body, maxBytes, budget.Token).ConfigureAwait(false);
            if (body is null)
            {
                return (new SharedSourceAttempt(source, SharedFetchOutcome.TooLarge, status), default);
            }

            return (new SharedSourceAttempt(source, SharedFetchOutcome.Ok, status), body);
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            return (new SharedSourceAttempt(source, SharedFetchOutcome.Cancelled), default);
        }
        catch (OperationCanceledException)
        {
            return (new SharedSourceAttempt(source, SharedFetchOutcome.Timeout), default);
        }
        catch (HttpRequestException ex)
        {
            return (Classify(source, ex), default);
        }
        catch (IOException)
        {
            return (new SharedSourceAttempt(source, SharedFetchOutcome.ReadFailed), default);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            // A fetch runs in the background and must never take the Collector down; the type name
            // is kept for diagnostics, the message is not (it can carry a proxy address).
            return (new SharedSourceAttempt(source, SharedFetchOutcome.TransportFailed, null, ex.GetType().Name), default);
        }
    }

    private static SharedSourceAttempt Classify(SharedCalibrationSource source, HttpRequestException ex)
    {
        var detail = UpperSnakeCaseNamingPolicy.Instance.ConvertName(ex.HttpRequestError.ToString());
        if (ex.HttpRequestError == HttpRequestError.SecureConnectionError || ex.InnerException is AuthenticationException)
        {
            return new SharedSourceAttempt(source, SharedFetchOutcome.TlsFailed, null, detail);
        }

        return ex.InnerException is TimeoutException
            ? new SharedSourceAttempt(source, SharedFetchOutcome.Timeout)
            : new SharedSourceAttempt(source, SharedFetchOutcome.DnsOrConnect, null, detail);
    }

    /// <summary>
    /// Reads at most <paramref name="maxBytes"/>; null the moment one byte more arrives. The budget is checked before
    /// every read, as .NET's own HTTP/1.1 response streams do, so a body that keeps arriving cannot outlast it. Also the
    /// bounded read of the duty community client (CommunityHttp) and of the update check (UpdateCheckClient), review
    /// 2026-12-16 D; online speech keeps its own, which grows with the body instead of reserving its 5 MiB cap.
    /// </summary>
    internal static async Task<byte[]?> ReadCappedAsync(Stream body, int maxBytes, CancellationToken cancellationToken)
    {
        var buffer = new byte[maxBytes + 1];
        var total = 0;
        while (total < buffer.Length)
        {
            cancellationToken.ThrowIfCancellationRequested();
            var read = await body.ReadAsync(buffer.AsMemory(total), cancellationToken).ConfigureAwait(false);
            if (read == 0)
            {
                return buffer[..total];
            }

            total += read;
        }

        return null;
    }

    private static bool IsAllowed(Uri uri) => IsHttpsOrigin(uri, AllowedHosts);

    /// <summary>
    /// True for an absolute https address on the default port, without user information, whose host is one of
    /// <paramref name="hosts"/> (letter case ignored). The origin check of this client and of the duty community client
    /// (CommunityHttp, review 2026-12-16 D); each adds its own rules about paths.
    /// </summary>
    /// <param name="uri">Candidate address.</param>
    /// <param name="hosts">Hosts the client may ask.</param>
    internal static bool IsHttpsOrigin(Uri uri, IEnumerable<string> hosts) =>
        IsHttpsOrigin(uri, host => hosts.Contains(host, StringComparer.OrdinalIgnoreCase));

    /// <summary>
    /// The same origin check for a client whose hosts are a rule rather than a list: the update check (UpdateCheckClient)
    /// also accepts subdomains of its content host, and checks the GitCode mirror's hosts per address.
    /// </summary>
    /// <param name="uri">Candidate address.</param>
    /// <param name="isHost">Whether the client may ask this host; called only for an https origin.</param>
    internal static bool IsHttpsOrigin(Uri uri, Func<string, bool> isHost) =>
        uri.IsAbsoluteUri &&
        uri.Scheme == Uri.UriSchemeHttps &&
        uri.IsDefaultPort &&
        string.IsNullOrEmpty(uri.UserInfo) &&
        isHost(uri.Host);

    private SharedFetchStatus? StoppedStatus(CancellationToken cancellationToken) =>
        IsDisabled(_readEnvironment(DisableVariable)) ? SharedFetchStatus.Disabled :
        cancellationToken.IsCancellationRequested ? SharedFetchStatus.Cancelled : null;

    /// <summary>Only the generated index address or a valid immutable code address may reach the production transport.</summary>
    internal static bool IsRequestAllowed(Uri uri)
    {
        if (!IsAllowed(uri) || uri.Fragment.Length != 0)
        {
            return false;
        }

        foreach (var source in SourceOrder)
        {
            if (!string.Equals(uri.Host, HostFor(source), StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }

            if (string.Equals(uri.AbsoluteUri, IndexUri(source).AbsoluteUri, StringComparison.Ordinal))
            {
                return true;
            }

            string reference;
            string path;
            if (source == SharedCalibrationSource.Gitcode)
            {
                var prefix = "/api/v5/repos/" + Owner + "/" + Repository + "/raw/";
                if (!uri.AbsolutePath.StartsWith(prefix, StringComparison.Ordinal) ||
                    !uri.Query.StartsWith("?ref=", StringComparison.Ordinal))
                {
                    return false;
                }

                reference = uri.Query[5..];
                path = uri.AbsolutePath[prefix.Length..];
            }
            else
            {
                if (uri.Query.Length != 0)
                {
                    return false;
                }

                var prefix = source == SharedCalibrationSource.GithubRaw
                    ? "/" + Owner + "/" + Repository + "/"
                    : "/gh/" + Owner + "/" + Repository + "@";
                if (!uri.AbsolutePath.StartsWith(prefix, StringComparison.Ordinal))
                {
                    return false;
                }

                var remainder = uri.AbsolutePath[prefix.Length..];
                var separator = remainder.IndexOf('/');
                if (separator < 0)
                {
                    return false;
                }

                reference = remainder[..separator];
                path = remainder[(separator + 1)..];
            }

            return (source != SharedCalibrationSource.Gitcode || reference.Length == 40) &&
                   SharedCalibrationIndex.IsCommit(reference) && SharedCalibrationIndex.IsCodePath(path) &&
                   string.Equals(uri.AbsoluteUri, Address(source, reference, path).AbsoluteUri, StringComparison.Ordinal);
        }

        return false;
    }

    private static Uri Address(SharedCalibrationSource source, string reference, string path) => new(source switch
    {
        SharedCalibrationSource.GithubRaw => "https://" + RawHost + "/" + Owner + "/" + Repository + "/" + reference + "/" + path,
        SharedCalibrationSource.Gitcode => "https://" + GitcodeHost + "/api/v5/repos/" + Owner + "/" + Repository + "/raw/" + path + "?ref=" + reference,
        SharedCalibrationSource.CdnPrimary => "https://" + CdnHost + "/gh/" + Owner + "/" + Repository + "@" + reference + "/" + path,
        SharedCalibrationSource.CdnFallback => "https://" + FastlyHost + "/gh/" + Owner + "/" + Repository + "@" + reference + "/" + path,
        _ => throw new ArgumentOutOfRangeException(nameof(source)),
    }, UriKind.Absolute);

    // ------------------------------------------------------------ production transport

    /// <summary>
    /// The handler behind <see cref="HttpTransport"/>: <see cref="CreateHandler(TimeSpan)"/> with a connect timeout
    /// equal to the per-source budget.
    /// </summary>
    internal static SocketsHttpHandler CreateHandler() => CreateHandler(DefaultSourceTimeout);

    /// <summary>
    /// A hardened handler: redirects and cookies off, no credentials of any kind, no automatic decompression (so no
    /// Accept-Encoding header), the system proxy, response headers capped at 64 KiB, and the given connect timeout. Idle
    /// connections are closed quickly so a fetch does not linger in <c>netstat</c>. Also the duty community client's
    /// (CommunityHttp), which until review 2026-12-16 (D) had a handler without the connect timeout, the header cap or a
    /// bounded connection lifetime, and since then the update check's (UpdateCheckClient) and online speech's
    /// (OnlineSpeechClient), which kept copies of the same settings.
    /// </summary>
    /// <param name="connectTimeout">Budget of establishing one connection.</param>
    internal static SocketsHttpHandler CreateHandler(TimeSpan connectTimeout) => new()
    {
        AllowAutoRedirect = false,
        UseCookies = false,
        UseProxy = true,
        Proxy = null,
        Credentials = null,
        DefaultProxyCredentials = null,
        PreAuthenticate = false,
        AutomaticDecompression = DecompressionMethods.None,
        ConnectTimeout = connectTimeout,
        MaxResponseHeadersLength = 64,
        PooledConnectionIdleTimeout = TimeSpan.FromSeconds(15),
        PooledConnectionLifetime = TimeSpan.FromMinutes(2),
    };

    /// <summary>A plain HTTP/1.1 GET whose only header is <see cref="UserAgent"/>.</summary>
    /// <param name="uri">Address to fetch.</param>
    internal static HttpRequestMessage CreateRequest(Uri uri)
    {
        var request = new HttpRequestMessage(HttpMethod.Get, uri)
        {
            Version = HttpVersion.Version11,
            VersionPolicy = HttpVersionPolicy.RequestVersionOrLower,
        };
        request.Headers.TryAddWithoutValidation("User-Agent", UserAgent);
        return request;
    }

    private static async Task<SharedTransportResponse> SendAsync(Uri uri, CancellationToken cancellationToken)
    {
        if (!IsRequestAllowed(uri))
        {
            throw new ArgumentException("the shared-calibration transport only fetches its own fixed addresses", nameof(uri));
        }

        using var request = CreateRequest(uri);
        var response = await Http.Value
            .SendAsync(request, HttpCompletionOption.ResponseHeadersRead, cancellationToken)
            .ConfigureAwait(false);
        try
        {
            var body = await response.Content.ReadAsStreamAsync(cancellationToken).ConfigureAwait(false);
            return new SharedTransportResponse(
                (int)response.StatusCode,
                response.RequestMessage?.RequestUri ?? uri,
                response.Content.Headers.ContentLength,
                body,
                response);
        }
        catch
        {
            response.Dispose();
            throw;
        }
    }
}
