using System.Net;
using System.Security.Authentication;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Sharing;

namespace MentorRecorder.Collector.Update;

/// <summary>
/// Downloads the metadata published beside the newest release, so the software can say that a newer
/// version exists (docs/privacy-boundary.md §8.4).
///
/// The check is notification only: this one small JSON document is read, nothing is written to disk
/// from it, and nothing is ever executed. Only when the user asks for it (下载并安装,
/// <see cref="UpdateDownloadService"/>) does this client also send the two requests of a download -
/// the checksum published beside a version's installer (<see cref="FetchChecksumAsync"/>) and the
/// installer itself (<see cref="OpenInstallerAsync"/>) - and even then it never runs what it fetched.
/// The separate screenshot component uses <see cref="OpenOcrComponentAsync"/> only on an explicit
/// request for one source. Its release version comes from this build, including any prerelease label.
///
/// This file is deliberately the only place in this feature that names <c>HttpClient</c> (static rule
/// NET-006) and the source host names (NET-007). Everything else - the services, the wire and every
/// test - sees <see cref="UpdateCheckTransport"/>, a delegate returning a response head and an
/// unread body; <see cref="HttpTransport"/> is the production one.
///
/// Enforced here whatever the transport is, for every request:
/// <list type="bullet">
/// <item><see cref="DisableVariable"/> is read before anything is sent.</item>
/// <item>Only fixed addresses built from constants and validated release versions are asked, never
/// with a fragment: on the release host <see cref="MetadataUri"/>, <see cref="LegacyMetadataUri"/>, <see cref="ChecksumUrl"/> and
/// <see cref="InstallerUrl"/>, with no query; on the GitCode mirror the release listing
/// <see cref="GitCodeReleasesUri"/>, whose one fixed paging query (<c>page=1&amp;per_page=20</c>) is the only
/// query a first request carries, and that version's attachments (<see cref="GitCodeAssetUri"/>).
/// <see cref="IsMirrorTransportUri"/> and <see cref="MirrorAsset"/> admit these mirror addresses and the
/// mirror's own download addresses they redirect to.</item>
/// <item>Redirects are followed explicitly, at most <see cref="MaxRedirects"/> hops, never by the
/// transport. Each target must be https on its default port, carry no user information and sit on
/// an allowed host - one of <see cref="AllowedHosts"/> for GitHub, the mirror hosts
/// <see cref="IsMirrorTransportUri"/> admits for GitCode; a query string is accepted on a redirect
/// target only, because a signed asset address needs one. The two requests of a download are held to a
/// narrower rule still, because what they fetch is run with administrator rights. From GitHub
/// (<see cref="ReleaseAsset"/>): on the release host every hop stays inside that version's release
/// folder, and anywhere else it is one of <see cref="AssetHosts"/>. From GitCode
/// (<see cref="MirrorAsset"/>): that one attachment of that version, by its API address, its
/// <c>gitcode.com</c> download address or the mirror's file host under this project's ID.</item>
/// <item>A body is refused on a declared length over its cap (<see cref="MaxBodyBytes"/>,
/// <see cref="MaxChecksumBytes"/>, the installer's cap from the caller); the two small documents are
/// also abandoned the moment they pass it while being read.</item>
/// <item>The metadata and the checksum each run under one <see cref="DefaultTimeout"/>; the installer
/// runs under the caller's limits.</item>
/// <item>What comes back is untrusted input (<see cref="UpdateMetadata"/>, <see cref="UpdateChecksum"/>).</item>
/// </list>
/// Every failure becomes an outcome on the result rather than an exception, and the result names no
/// address.
/// </summary>
public sealed class UpdateCheckClient
{
    /// <summary>Owner of the release repository.</summary>
    public const string Owner = "Harendotes-Tang";

    /// <summary>Name of the release repository.</summary>
    public const string Repository = "MentorRouletteRecorder";

    /// <summary>The mirror repository's stable project ID, verified from its attachment redirects.</summary>
    public const string GitCodeProjectId = "11065764";

    /// <summary>Policy-aware release metadata, even for universal releases.</summary>
    public const string AssetFileName = "UPDATE-METADATA.json";

    /// <summary>Pre-policy metadata or the universal projection read by older clients.</summary>
    public const string LegacyAssetFileName = "BUILD-METADATA.json";

    /// <summary>The one request header this client sets; deliberately without a version.</summary>
    public const string UserAgent = "MentorRecorder";

    /// <summary>Largest document accepted, in bytes, counted while reading.</summary>
    public const int MaxBodyBytes = 16 * 1024;

    /// <summary>Largest checksum document accepted, in bytes, counted while reading.</summary>
    public const int MaxChecksumBytes = 1024;

    /// <summary>Appended to an installer's address to name the checksum published beside it.</summary>
    public const string ChecksumSuffix = ".sha256";

    /// <summary>Most redirects followed before the check is given up.</summary>
    public const int MaxRedirects = 3;

    /// <summary>Environment variable that stops every check before anything is sent (<see cref="IsDisabled"/>).</summary>
    public const string DisableVariable = "MR_DISABLE_UPDATE_CHECK";

    /// <summary>Budget of one whole check: connect, headers, body and every redirect together.</summary>
    public static readonly TimeSpan DefaultTimeout = TimeSpan.FromSeconds(15);

    private const string ReleaseHost = "github.com";
    private const string MirrorHost = "gitcode.com";
    private const string MirrorApiHost = "api." + MirrorHost;
    private const string MirrorAssetHost = "file-cdn." + MirrorHost;
    private const string AssetPrefix = "MentorRecorder-";
    private const string OcrSuffix = "-ocr-win-x64.zip";

    private const string ContentHost = "githubusercontent.com";

    // Where GitHub serves this project's release assets from (it redirects them to the first today).
    private const string ReleaseAssetHost = "release-assets." + ContentHost;
    private const string ObjectHost = "objects." + ContentHost;

    // One process-wide instance: sockets are pooled per handler, and a client per check would leave
    // connections behind. Created on first use only, so merely constructing a client sends nothing.
    private static readonly Lazy<HttpClient> Http = new(
        () => new HttpClient(CreateHandler(), disposeHandler: true) { Timeout = Timeout.InfiniteTimeSpan },
        LazyThreadSafetyMode.ExecutionAndPublication);

    private readonly UpdateCheckTransport _transport;
    private readonly TimeSpan _timeout;
    private readonly Func<string, string?> _readEnvironment;

    /// <summary>Creates a client over a transport.</summary>
    /// <param name="transport">Sends one request; <see cref="HttpTransport"/> in production.</param>
    /// <param name="timeout">Budget of the whole check; <see cref="DefaultTimeout"/> when null.</param>
    /// <param name="readEnvironment">Reads an environment variable; the process environment when null.</param>
    public UpdateCheckClient(
        UpdateCheckTransport transport, TimeSpan? timeout = null, Func<string, string?>? readEnvironment = null)
    {
        ArgumentNullException.ThrowIfNull(transport);
        var budget = timeout ?? DefaultTimeout;
        if (budget <= TimeSpan.Zero)
        {
            throw new ArgumentOutOfRangeException(nameof(timeout), "the check timeout must be positive");
        }

        _transport = transport;
        _timeout = budget;
        _readEnvironment = readEnvironment ?? Environment.GetEnvironmentVariable;
    }

    /// <summary>
    /// Every GitHub host an answer or a redirect target may come from; subdomains of the content host included. The
    /// GitCode mirror's hosts are judged apart (<see cref="IsMirrorTransportUri"/>, <see cref="MirrorAsset"/>).
    /// </summary>
    public static IReadOnlyCollection<string> AllowedHosts { get; } = Array.AsReadOnly(new[] { ReleaseHost, ContentHost });

    /// <summary>
    /// The only GitHub hosts the content of a download - the checksum and the installer - may come from: where GitHub
    /// serves this project's release assets. Much narrower than the content host's subdomains, under several of which
    /// any GitHub user can publish. A download from the GitCode mirror is judged by <see cref="MirrorAsset"/> instead.
    /// </summary>
    public static IReadOnlyCollection<string> AssetHosts { get; } = Array.AsReadOnly(new[] { ReleaseAssetHost, ObjectHost });

    /// <summary>The release page the user is sent to. Opened by a human, never by this software.</summary>
    public static string ReleaseUrl { get; } = "https://" + ReleaseHost + "/" + Owner + "/" + Repository + "/releases/latest";

    /// <summary>Release notes for an applicable version that may precede the newest publication.</summary>
    public static string? GitHubReleaseUrl(string? version) => UpdateMetadata.IsVersion(version)
        ? "https://" + ReleaseHost + "/" + Owner + "/" + Repository + "/releases/tag/v" + version : null;

    /// <summary>
    /// Where the installer of a published version is: the asset <c>MentorRecorder-&lt;version&gt;-setup.exe</c> of
    /// the release tagged <c>v&lt;version&gt;</c>. Reported for the user's browser to open, and fetched by
    /// <see cref="OpenInstallerAsync"/> only when the user asks this software to download it. Null for anything
    /// but three plain numbers (<see cref="UpdateMetadata.IsVersion"/>), so nothing else can end up in the address.
    /// </summary>
    /// <param name="version">A published version.</param>
    public static string? InstallerUrl(string? version) =>
        UpdateMetadata.IsVersion(version)
            ? "https://" + ReleaseHost + "/" + Owner + "/" + Repository + "/releases/download/v" + version +
              "/MentorRecorder-" + version + "-setup.exe"
            : null;

    /// <summary>
    /// Where the SHA-256 of a published version's installer is: the installer's address plus
    /// <see cref="ChecksumSuffix"/>, an asset published beside it. Null exactly when <see cref="InstallerUrl"/> is.
    /// </summary>
    /// <param name="version">A published version.</param>
    public static string? ChecksumUrl(string? version) =>
        InstallerUrl(version) is { } installer ? installer + ChecksumSuffix : null;

    /// <summary>Bounded anonymous release discovery; returned download URLs are never followed.</summary>
    public static Uri GitCodeReleasesUri() => new("https://" + MirrorApiHost + "/api/v5/repos/" + Owner + "/" + Repository + "/releases?page=1&per_page=20");

    /// <summary>Exact version release page for a successful mirror check.</summary>
    public static string? GitCodeReleaseUrl(string? version) => UpdateMetadata.IsVersion(version)
        ? "https://" + MirrorHost + "/" + Owner + "/" + Repository + "/releases/v" + version : null;

    /// <summary>Exact installer attachment for the browser fallback.</summary>
    public static string? GitCodeInstallerUrl(string? version) => UpdateMetadata.IsVersion(version)
        ? "https://" + MirrorHost + "/" + Owner + "/" + Repository + "/releases/download/v" + version + "/MentorRecorder-" + version + "-setup.exe" : null;

    /// <summary>Builds only published attachment names. Only OCR may use a prerelease tag.</summary>
    public static Uri GitCodeAssetUri(string version, string fileName)
    {
        if (!IsKnownAttachment(version, fileName))
        {
            throw new ArgumentException("not a published attachment");
        }
        return new Uri("https://" + MirrorApiHost + "/api/v5/repos/" + Owner + "/" + Repository +
            "/releases/v" + version + "/attach_files/" + fileName + "/download");
    }

    /// <summary>Production transport: the process-wide client, no redirects, no cookies, the system proxy.</summary>
    public static UpdateCheckTransport HttpTransport { get; } = SendAsync;

    /// <summary>True when the kill switch stops every check of this process right now.</summary>
    public bool IsDisabledNow => IsDisabled(_readEnvironment(DisableVariable));

    /// <summary>The production client. Constructing it sends nothing.</summary>
    public static UpdateCheckClient CreateDefault() => new(HttpTransport);

    /// <summary>
    /// The GitHub address of the newest release's metadata asset, asked first; the GitCode mirror is asked only when
    /// that gives no usable answer (<see cref="GitCodeReleasesUri"/>, <see cref="GitCodeAssetUri"/>).
    /// </summary>
    public static Uri MetadataUri() => new(ReleaseUrl + "/download/" + AssetFileName);

    /// <summary>Compatibility path used only when the policy-aware attachment is absent.</summary>
    internal static Uri LegacyMetadataUri() => new(ReleaseUrl + "/download/" + LegacyAssetFileName);

    /// <summary>
    /// True when a value of <see cref="DisableVariable"/> turns the check off: anything except empty,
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
    /// Fetches the published version. Never throws: cancellation and every network failure end up on
    /// the result.
    /// </summary>
    /// <param name="cancellationToken">Stops the check; the result then says CANCELLED.</param>
    public async Task<UpdateCheckResult> FetchAsync(CancellationToken cancellationToken = default)
    {
        var result = await GuardAsync(GetWithFallbackAsync, _timeout, static refusal => refusal, cancellationToken).ConfigureAwait(false);
        return result.Outcome == UpdateCheckOutcome.Cancelled && !cancellationToken.IsCancellationRequested
            ? new UpdateCheckResult(UpdateCheckOutcome.Timeout) : result;
    }

    /// <summary>
    /// Fetches the SHA-256 published beside a version's installer (<see cref="ChecksumUrl"/>): at most
    /// <see cref="MaxChecksumBytes"/>, under one <see cref="DefaultTimeout"/>, read strictly
    /// (<see cref="UpdateChecksum"/>). Never throws for a failure of the request; anything that is no
    /// checksum is <see cref="UpdateCheckOutcome.Malformed"/>.
    /// </summary>
    /// <param name="version">A published version: three plain numbers.</param>
    /// <param name="cancellationToken">Stops the request; the result then says CANCELLED.</param>
    /// <exception cref="ArgumentException">The version is not three plain numbers.</exception>
    public Task<UpdateChecksumResult> FetchChecksumAsync(string version, CancellationToken cancellationToken = default)
    {
        var uri = Published(ChecksumUrl(version), nameof(version));
        var allowed = ReleaseAsset(version);
        return GuardAsync(
            token => GetChecksumAsync(uri, allowed, token), _timeout, UpdateChecksumResult.From, cancellationToken);
    }

    /// <summary>
    /// Asks for a version's installer (<see cref="InstallerUrl"/>) and returns the answer with its body
    /// unread, for the caller to stream; a declared length over <paramref name="maxBytes"/> is refused
    /// and released at once. No budget of its own: the caller's token carries the download's limits.
    /// Never throws for a failure of the request.
    /// </summary>
    /// <param name="version">A published version: three plain numbers.</param>
    /// <param name="maxBytes">Largest installer the caller accepts.</param>
    /// <param name="cancellationToken">Stops the request; the result then says CANCELLED.</param>
    /// <exception cref="ArgumentException">The version is not three plain numbers.</exception>
    public Task<UpdateInstallerResponse> OpenInstallerAsync(
        string version, long maxBytes, CancellationToken cancellationToken = default)
    {
        var uri = Published(InstallerUrl(version), nameof(version));
        ArgumentOutOfRangeException.ThrowIfLessThan(maxBytes, 1);
        var allowed = ReleaseAsset(version);
        return GuardAsync(
            token => OpenAsync(uri, maxBytes, allowed, token), null, UpdateInstallerResponse.Refused, cancellationToken);
    }

    internal Task<UpdateChecksumResult> FetchChecksumAsync(string version, UpdateSource source, CancellationToken cancellationToken) =>
        source == UpdateSource.GitHub ? FetchChecksumAsync(version, cancellationToken) :
        GuardAsync(token => GetChecksumAsync(GitCodeAssetUri(version, "MentorRecorder-" + version + "-setup.exe" + ChecksumSuffix),
            MirrorAsset(version, "MentorRecorder-" + version + "-setup.exe" + ChecksumSuffix), token),
            _timeout, UpdateChecksumResult.From, cancellationToken);

    internal Task<UpdateInstallerResponse> OpenInstallerAsync(string version, long maxBytes, UpdateSource source, CancellationToken cancellationToken) =>
        source == UpdateSource.GitHub ? OpenInstallerAsync(version, maxBytes, cancellationToken) :
        GuardAsync(token => OpenAsync(GitCodeAssetUri(version, "MentorRecorder-" + version + "-setup.exe"), maxBytes,
            MirrorAsset(version, "MentorRecorder-" + version + "-setup.exe"), token),
            null, UpdateInstallerResponse.Refused, cancellationToken);

    internal Task<UpdateInstallerResponse> OpenOcrComponentAsync(
        string version, bool mirror, long maxBytes, CancellationToken cancellationToken)
    {
        if (!IsOcrVersion(version)) throw new ArgumentException("Invalid OCR release version", nameof(version));
        var name = AssetPrefix + version + OcrSuffix;
        var uri = mirror
            ? GitCodeAssetUri(version, name)
            : new Uri("https://" + ReleaseHost + "/" + Owner + "/" + Repository + "/releases/download/v" + version + "/" + name);
        var allowed = mirror ? MirrorAsset(version, name) : ReleaseAsset(version, name);
        return GuardAsync(token => OpenAsync(uri, maxBytes, allowed, token),
            null, UpdateInstallerResponse.Refused, cancellationToken);
    }

    private async Task<UpdateCheckResult> GetWithFallbackAsync(CancellationToken cancellationToken)
    {
        // Reserve half the check budget for a mirror when the primary stalls.
        var primary = await GuardAsync(GetMetadataAsync, TimeSpan.FromTicks(Math.Max(1, _timeout.Ticks / 2)),
            static result => result, cancellationToken).ConfigureAwait(false);
        if (primary.Outcome is UpdateCheckOutcome.Ok or UpdateCheckOutcome.Cancelled or UpdateCheckOutcome.Disabled)
        {
            return primary;
        }
        var mirror = await GuardAsync(GetMirrorMetadataAsync, null, static result => result, cancellationToken).ConfigureAwait(false);
        return mirror.Outcome is UpdateCheckOutcome.Ok or UpdateCheckOutcome.Cancelled or UpdateCheckOutcome.Disabled ? mirror : primary;
    }

    private async Task<UpdateCheckResult> GetMirrorMetadataAsync(CancellationToken cancellationToken)
    {
        var start = GitCodeReleasesUri();
        var listing = await FollowAsync(start, uri => uri == start, cancellationToken).ConfigureAwait(false);
        if (listing.Answer is not { } answer) return listing.Refusal!;
        IReadOnlyList<UpdateMirrorReleases.Candidate>? candidates;
        using (answer)
        {
            var bytes = await ReadBodyAsync(answer, UpdateMirrorReleases.MaxBytes, cancellationToken).ConfigureAwait(false);
            candidates = bytes is null ? null : UpdateMirrorReleases.Read(bytes);
        }
        if (candidates is null) return new(UpdateCheckOutcome.Malformed);
        foreach (var (version, assetName) in candidates)
        {
            var metadata = await GuardAsync(token => GetMetadataAtAsync(GitCodeAssetUri(version, assetName),
                MirrorAsset(version, assetName), assetName, token), null, static result => result, cancellationToken).ConfigureAwait(false);
            if (metadata.Outcome is UpdateCheckOutcome.Cancelled or UpdateCheckOutcome.Disabled) return metadata;
            if (metadata.LatestVersion == version)
                return metadata with { Source = UpdateSource.GitCode };
        }
        return new(UpdateCheckOutcome.NotFound);
    }

    /// <summary>
    /// What a failure of a request comes to. A cancellation is CANCELLED when the caller asked for it and
    /// TIMEOUT otherwise; the type name of anything unexpected is kept for diagnostics, its message is not
    /// (it can carry a proxy address).
    /// </summary>
    /// <param name="error">What the transport, or the body being read, threw.</param>
    /// <param name="callerToken">The caller's own token.</param>
    internal static UpdateCheckResult Describe(Exception error, CancellationToken callerToken) => error switch
    {
        OperationCanceledException when callerToken.IsCancellationRequested => new(UpdateCheckOutcome.Cancelled),
        OperationCanceledException => new(UpdateCheckOutcome.Timeout),
        HttpRequestException http => Classify(http),
        _ => new(UpdateCheckOutcome.TransportFailed, Detail: error.GetType().Name),
    };

    // The kill switch, a token already cancelled, the budget and every failure, for all three requests alike: a
    // request runs in the background and must never take the Collector down.
    private async Task<T> GuardAsync<T>(
        Func<CancellationToken, Task<T>> request,
        TimeSpan? budget,
        Func<UpdateCheckResult, T> refuse,
        CancellationToken cancellationToken)
    {
        if (IsDisabledNow)
        {
            return refuse(new UpdateCheckResult(UpdateCheckOutcome.Disabled));
        }

        if (cancellationToken.IsCancellationRequested)
        {
            return refuse(new UpdateCheckResult(UpdateCheckOutcome.Cancelled));
        }

        using var scope = budget.HasValue ? CancellationTokenSource.CreateLinkedTokenSource(cancellationToken) : null;
        if (budget is { } limit)
        {
            scope!.CancelAfter(limit);
        }

        try
        {
            return await request(scope?.Token ?? cancellationToken).ConfigureAwait(false);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            return refuse(Describe(ex, cancellationToken));
        }
    }

    private async Task<UpdateCheckResult> GetMetadataAsync(CancellationToken cancellationToken)
    {
        var result = await GetMetadataAtAsync(MetadataUri(), IsAllowed, AssetFileName, cancellationToken).ConfigureAwait(false);
        // Only an absent attachment can identify a historical release. A damaged policy, denied
        // request or stalled server must never turn a restricted offer into a universal one.
        return result is { Outcome: UpdateCheckOutcome.NotFound, StatusCode: 404 }
            ? await GetMetadataAtAsync(LegacyMetadataUri(), IsAllowed, LegacyAssetFileName, cancellationToken).ConfigureAwait(false)
            : result;
    }

    private async Task<UpdateCheckResult> GetMetadataAtAsync(
        Uri uri, Func<Uri, bool> allowed, string assetName, CancellationToken cancellationToken)
    {
        var followed = await FollowAsync(uri, allowed, cancellationToken).ConfigureAwait(false);
        if (followed.Answer is not { } answer)
        {
            return followed.Refusal!;
        }

        using (answer)
        {
            var status = answer.StatusCode;
            var body = await ReadBodyAsync(answer, MaxBodyBytes, cancellationToken).ConfigureAwait(false);
            if (body is null)
            {
                return new UpdateCheckResult(UpdateCheckOutcome.TooLarge, StatusCode: status);
            }

            var metadata = UpdateMetadata.Read(body);
            cancellationToken.ThrowIfCancellationRequested();
            if (IsDisabledNow) return new UpdateCheckResult(UpdateCheckOutcome.Disabled);
            if (assetName == AssetFileName && metadata.IsReadable && metadata.Policy is null)
                return new UpdateCheckResult(UpdateCheckOutcome.Malformed, StatusCode: status, Detail: "MISSING:update_policy");
            return metadata.Version is { } version
                ? new UpdateCheckResult(UpdateCheckOutcome.Ok, version, status, Policy: metadata.Policy)
                : new UpdateCheckResult(UpdateCheckOutcome.Malformed, StatusCode: status, Detail: metadata.Refusal);
        }
    }

    private async Task<UpdateChecksumResult> GetChecksumAsync(
        Uri uri, Func<Uri, bool> allowed, CancellationToken cancellationToken)
    {
        var followed = await FollowAsync(uri, allowed, cancellationToken).ConfigureAwait(false);
        if (followed.Answer is not { } answer)
        {
            return UpdateChecksumResult.From(followed.Refusal!);
        }

        using (answer)
        {
            var status = answer.StatusCode;
            var body = await ReadBodyAsync(answer, MaxChecksumBytes, cancellationToken).ConfigureAwait(false);
            if (body is null)
            {
                return new UpdateChecksumResult(UpdateCheckOutcome.TooLarge, StatusCode: status);
            }

            return UpdateChecksum.TryRead(body, out var sha256)
                ? new UpdateChecksumResult(UpdateCheckOutcome.Ok, sha256, status)
                : new UpdateChecksumResult(UpdateCheckOutcome.Malformed, StatusCode: status);
        }
    }

    private async Task<UpdateInstallerResponse> OpenAsync(
        Uri uri, long maxBytes, Func<Uri, bool> allowed, CancellationToken cancellationToken)
    {
        var followed = await FollowAsync(uri, allowed, cancellationToken).ConfigureAwait(false);
        if (followed.Answer is not { } answer)
        {
            return UpdateInstallerResponse.Refused(followed.Refusal!);
        }

        if (answer.ContentLength > maxBytes)
        {
            answer.Dispose();
            return UpdateInstallerResponse.Refused(
                new UpdateCheckResult(UpdateCheckOutcome.TooLarge, StatusCode: answer.StatusCode));
        }

        return UpdateInstallerResponse.Opened(answer);
    }

    /// <summary>
    /// Asks <paramref name="start"/> and follows redirects one hop at a time, checking every target. Ends
    /// with the first 200 from an allowed address, its body unread and owned by the caller, or with why
    /// there is none; every other answer on the way is released here.
    /// </summary>
    /// <param name="start">The fixed address of the request.</param>
    /// <param name="allowed">The rule every address on the way must pass.</param>
    /// <param name="cancellationToken">The request's token.</param>
    private async Task<Followed> FollowAsync(Uri start, Func<Uri, bool> allowed, CancellationToken cancellationToken)
    {
        var uri = start;
        for (var hop = 0; hop <= MaxRedirects; hop++)
        {
            cancellationToken.ThrowIfCancellationRequested();
            if (IsDisabledNow) return new Followed(null, new UpdateCheckResult(UpdateCheckOutcome.Disabled));
            var response = await _transport(uri, cancellationToken).ConfigureAwait(false);
            var refusal = Judge(response, uri, hop, allowed, out var next);
            if (refusal is null && next is null)
            {
                return new Followed(response, null);
            }

            response.Dispose();
            if (refusal is not null)
            {
                return new Followed(null, refusal);
            }

            uri = next!;
        }

        return new Followed(null, new UpdateCheckResult(UpdateCheckOutcome.RedirectRefused));
    }

    /// <summary>
    /// Null with no <paramref name="next"/> for a 200 from an allowed address; null with the target for a
    /// redirect that may be followed; otherwise why the chain ends here.
    /// </summary>
    private static UpdateCheckResult? Judge(
        UpdateTransportResponse response, Uri asked, int hop, Func<Uri, bool> allowed, out Uri? next)
    {
        next = null;
        var status = response.StatusCode;
        if (status is >= 300 and < 400)
        {
            if (hop == MaxRedirects || response.Location is not { } location ||
                !Uri.TryCreate(asked, location, out var target))
            {
                return new UpdateCheckResult(UpdateCheckOutcome.RedirectRefused, StatusCode: status);
            }

            if (!allowed(target))
            {
                return new UpdateCheckResult(UpdateCheckOutcome.HostRefused, StatusCode: status);
            }

            next = target;
            return null;
        }

        if (!allowed(response.FinalUri))
        {
            return new UpdateCheckResult(UpdateCheckOutcome.HostRefused, StatusCode: status);
        }

        return status switch
        {
            403 or 429 => new UpdateCheckResult(UpdateCheckOutcome.RateLimited, StatusCode: status),
            404 => new UpdateCheckResult(UpdateCheckOutcome.NotFound, StatusCode: status),
            200 => null,
            _ => new UpdateCheckResult(UpdateCheckOutcome.HttpStatus, StatusCode: status),
        };
    }

    private static Uri Published(string? address, string parameter) =>
        address is null
            ? throw new ArgumentException("not a published version", parameter)
            : new Uri(address, UriKind.Absolute);

    /// <summary>
    /// The body of a small document: null when its declared length, or what arrives, passes the cap. The bounded read
    /// is the one the shared calibration client keeps for every capped client (review 2026-12-16 D).
    /// </summary>
    private static async Task<byte[]?> ReadBodyAsync(
        UpdateTransportResponse answer, int maxBytes, CancellationToken cancellationToken) =>
        answer.ContentLength > maxBytes
            ? null
            : await SharedCalibrationClient.ReadCappedAsync(answer.Body, maxBytes, cancellationToken).ConfigureAwait(false);

    private static UpdateCheckResult Classify(HttpRequestException ex)
    {
        var detail = UpperSnakeCaseNamingPolicy.Instance.ConvertName(ex.HttpRequestError.ToString());
        if (ex.HttpRequestError == HttpRequestError.SecureConnectionError || ex.InnerException is AuthenticationException)
        {
            return new UpdateCheckResult(UpdateCheckOutcome.TlsFailed, Detail: detail);
        }

        return ex.InnerException is TimeoutException
            ? new UpdateCheckResult(UpdateCheckOutcome.Timeout)
            : new UpdateCheckResult(UpdateCheckOutcome.DnsOrConnect, Detail: detail);
    }

    /// <summary>Where a chain of redirects ended: an answer to read, or why there is none.</summary>
    private readonly record struct Followed(UpdateTransportResponse? Answer, UpdateCheckResult? Refusal);

    /// <summary>
    /// True for an address this client will ask: https, default port, no user information (the shared origin check,
    /// <see cref="SharedCalibrationClient.IsHttpsOrigin(Uri, Func{string, bool})"/>), no fragment, and a host that is
    /// exactly one of <see cref="AllowedHosts"/> or a subdomain of the content host. A look-alike such as
    /// <c>&lt;host&gt;.example.com</c> fails both tests.
    /// </summary>
    /// <param name="uri">Candidate address.</param>
    private static bool IsAllowed(Uri uri) =>
        SharedCalibrationClient.IsHttpsOrigin(uri, host =>
            AllowedHosts.Contains(host, StringComparer.OrdinalIgnoreCase) ||
            host.EndsWith("." + ContentHost, StringComparison.OrdinalIgnoreCase)) &&
        uri.Fragment.Length == 0;

    /// <summary>
    /// The rule of the two download requests, on top of <see cref="IsAllowed"/>. On the release host an
    /// address must stay inside this repository's folder of that one release,
    /// <c>/&lt;owner&gt;/&lt;repository&gt;/releases/download/v&lt;version&gt;/</c>, with no escaped
    /// character a server could read as another path; anywhere else it must be on one of
    /// <see cref="AssetHosts"/>. The metadata check keeps the wider rule.
    /// </summary>
    /// <param name="version">The requested release tag without its leading v.</param>
    /// <param name="exactName">Pin component requests to one file on the release host.</param>
    private static Func<Uri, bool> ReleaseAsset(string version, string? exactName = null)
    {
        var folder = "/" + Owner + "/" + Repository + "/releases/download/v" + version + "/";
        return uri =>
        {
            if (!IsAllowed(uri)) return false;
            if (!uri.Host.Equals(ReleaseHost, StringComparison.OrdinalIgnoreCase))
                return AssetHosts.Contains(uri.Host, StringComparer.OrdinalIgnoreCase);
            return exactName is null
                ? uri.AbsolutePath.StartsWith(folder, StringComparison.Ordinal) && !uri.AbsolutePath.Contains('%')
                : uri.AbsolutePath == folder + exactName && uri.Query.Length == 0;
        };
    }

    // The shared origin check; each mirror rule below names the host it accepts.
    private static bool IsMirrorBase(Uri uri) => SharedCalibrationClient.IsHttpsOrigin(uri, static _ => true) &&
        uri.Fragment.Length == 0 && !uri.AbsolutePath.Contains('%');

    private static Func<Uri, bool> MirrorAsset(string version, string fileName)
    {
        var api = GitCodeAssetUri(version, fileName);
        var web = "/" + Owner + "/" + Repository + "/releases/download/v" + version + "/" + fileName;
        return uri => IsMirrorBase(uri) && (uri == api ||
            (uri.Host == MirrorHost && uri.AbsolutePath == web && uri.Query.Length == 0) ||
            (uri.Host == MirrorAssetHost && IsMirrorCdnPath(uri, fileName)));
    }

    private static bool IsMirrorCdnPath(Uri uri, string fileName)
    {
        var parts = uri.AbsolutePath.Split('/');
        return parts.Length == 5 && parts[1] == GitCodeProjectId &&
            parts[2] == "releases" && parts[3].Length > 0 && parts[4] == fileName;
    }

    // SendAsync is a second guard. Per-operation rules above bind the version, file and redirect chain.
    private static bool IsMirrorTransportUri(Uri uri)
    {
        if (!IsMirrorBase(uri)) return false;
        if (uri == GitCodeReleasesUri()) return true;
        var prefix = "/api/v5/repos/" + Owner + "/" + Repository + "/releases/v";
        if (uri.Host == MirrorApiHost && uri.Query.Length == 0 && uri.AbsolutePath.StartsWith(prefix, StringComparison.Ordinal))
        {
            var parts = uri.AbsolutePath[prefix.Length..].Split('/');
            return parts.Length == 4 && parts[1] == "attach_files" && parts[3] == "download" &&
                IsKnownAttachment(parts[0], parts[2]);
        }
        var webPrefix = "/" + Owner + "/" + Repository + "/releases/download/v";
        if (uri.Host == MirrorHost && uri.Query.Length == 0 && uri.AbsolutePath.StartsWith(webPrefix, StringComparison.Ordinal))
        {
            var parts = uri.AbsolutePath[webPrefix.Length..].Split('/');
            return parts.Length == 2 && IsKnownAttachment(parts[0], parts[1]);
        }
        if (uri.Host != MirrorAssetHost) return false;
        var file = uri.Segments.LastOrDefault() ?? "";
        if (!IsMirrorCdnPath(uri, file)) return false;
        if (file is AssetFileName or LegacyAssetFileName) return true;
        if (!file.StartsWith(AssetPrefix, StringComparison.Ordinal)) return false;
        if (file.EndsWith(OcrSuffix, StringComparison.Ordinal) && file.Length > AssetPrefix.Length + OcrSuffix.Length)
            return IsOcrVersion(file[AssetPrefix.Length..^OcrSuffix.Length]);
        return file.EndsWith("-setup.exe", StringComparison.Ordinal) || file.EndsWith("-setup.exe.sha256", StringComparison.Ordinal);
    }

    private static bool IsKnownAttachment(string version, string name) =>
        name == AssetPrefix + version + OcrSuffix
            ? IsOcrVersion(version)
            : UpdateVersion.TryParse(version, out _) &&
              (name is AssetFileName or LegacyAssetFileName || name == "MentorRecorder-" + version + "-setup.exe" ||
               name == "MentorRecorder-" + version + "-setup.exe" + ChecksumSuffix);

    // TryParseLocal tolerates metadata and arbitrary labels for display. Here each identifier
    // must be a safe packaging suffix and the version must survive the round trip unchanged.
    private static bool IsOcrVersion(string version) =>
        UpdateVersion.TryParseLocal(version, out var parsed) && parsed.ToString() == version &&
        (parsed.PrereleaseLabel is null || parsed.PrereleaseLabel.Split('.').All(
            part => part.Length > 0 && char.IsAsciiLetterOrDigit(part[0]) &&
                    part.All(c => char.IsAsciiLetterOrDigit(c) || c == '-')));

    // ------------------------------------------------------------ production transport

    /// <summary>
    /// The handler behind <see cref="HttpTransport"/>: the shared hardened one
    /// (<see cref="SharedCalibrationClient.CreateHandler(TimeSpan)"/>: redirects and cookies off, no credentials of any
    /// kind, no automatic decompression, the system proxy, response headers capped, idle connections closed quickly)
    /// with a connect timeout equal to the whole budget.
    /// </summary>
    internal static SocketsHttpHandler CreateHandler() => SharedCalibrationClient.CreateHandler(DefaultTimeout);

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

    private static async Task<UpdateTransportResponse> SendAsync(Uri uri, CancellationToken cancellationToken)
    {
        if ((!IsAllowed(uri) && !IsMirrorTransportUri(uri)) || uri.Fragment.Length > 0)
        {
            throw new ArgumentException("the update-check transport only fetches its own fixed addresses", nameof(uri));
        }

        using var request = CreateRequest(uri);
        var response = await Http.Value
            .SendAsync(request, HttpCompletionOption.ResponseHeadersRead, cancellationToken)
            .ConfigureAwait(false);
        try
        {
            var body = await response.Content.ReadAsStreamAsync(cancellationToken).ConfigureAwait(false);
            return new UpdateTransportResponse(
                (int)response.StatusCode,
                response.RequestMessage?.RequestUri ?? uri,
                response.Headers.Location,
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
