using System.Text.Json;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.Update;

/// <summary>
/// The update check as the IPC layer sees it: a cached answer, and a request sent at most once a
/// day in the background (docs/privacy-boundary.md §8.4).
///
/// Poll-driven rather than timer-driven. <see cref="Observe"/> is called from <c>GetStatus</c>, it
/// returns the cached state immediately and, when a check is due, schedules exactly one in the
/// background; a Collector nobody is looking at sends nothing. "Due" means no check has ever been
/// recorded, the recorded time lies in the future (a clock that was wrong or has been moved back),
/// or <see cref="CheckInterval"/> plus this process's <see cref="Jitter"/> has passed - the jitter
/// so that a thousand installs started by the same patch do not all ask at the same second.
///
/// Every attempt is stamped, successful or not, so a host that is down cannot turn into a request
/// on every status frame; the version last learned survives a failure and a restart. Notification
/// only: nothing is downloaded but the metadata document, and nothing is ever executed.
/// </summary>
public sealed class UpdateCheckService : IDisposable
{
    /// <summary>Whether the check may run at all. On by default.</summary>
    public const string EnabledSetting = "update.check_enabled";

    /// <summary>When a check was last attempted, successfully or not.</summary>
    public const string LastCheckedSetting = "update.last_checked_at_utc";

    /// <summary>Universal version safe for clients that predate regional targeting.</summary>
    public const string LatestVersionSetting = "update.latest_version";

    /// <summary>How the last attempt ended, as an <see cref="UpdateCheckOutcome"/> token.</summary>
    public const string LastOutcomeSetting = "update.last_outcome";

    /// <summary>
    /// Where <see cref="LatestVersionSetting"/> was learned, as an <see cref="UpdateSource"/> token: written with it, so the
    /// release page and installer reported after a restart are the ones of the source that answered (audit 2026-10-20,
    /// F-1). The origin of the stored version only, never a preference for where to ask next.
    /// </summary>
    public const string LatestSourceSetting = "update.latest_source";

    /// <summary>仅保存公开的版本策略，不保存角色或本机命中范围。</summary>
    internal const string PolicySetting = "update.release_policy";

    /// <summary>Shortest time between two checks, before the jitter is added.</summary>
    public static readonly TimeSpan CheckInterval = TimeSpan.FromHours(24);

    /// <summary>Exclusive upper bound of the per-process jitter.</summary>
    public static readonly TimeSpan MaxJitter = TimeSpan.FromHours(2);

    /// <summary>
    /// A fresh process checks once at startup unless the last persisted attempt is younger than this: a
    /// user who restarts the software expects it to look, while a crash loop must not turn into a request
    /// per restart.
    /// </summary>
    public static readonly TimeSpan RestartGrace = TimeSpan.FromHours(1);

    /// <summary>How long <see cref="Dispose"/> waits for the check in flight to finish.</summary>
    public static readonly TimeSpan StopTimeout = TimeSpan.FromSeconds(5);

    private readonly SettingsRepository _settings;
    private readonly UpdateCheckClient _client;
    private readonly UpdateVersion? _local;
    private readonly IClock _clock;
    private readonly Func<RotatingFileLogger?>? _logger;
    private readonly object _gate = new();
    private readonly CancellationTokenSource _stopping = new();
    private static readonly IReadOnlySet<Region> NoRegions = new HashSet<Region>();

    private DateTimeOffset? _lastCheckedAtUtc;

    // When this process last attempted a check, stored or not: what IsDue throttles on, so a database that refuses to
    // store an attempt cannot turn into a request on every status poll. Never reported (review 2026-12-16).
    private DateTimeOffset? _lastAttemptAtUtc;
    private string? _latestVersion;
    private UpdatePolicy? _policy;
    private UpdateSource _latestSource;
    private string? _lastOutcome;
    private bool _checkedThisProcess;
    private volatile bool _enabled;
    private bool _inFlight;
    private Task? _pending;
    private CancellationTokenSource? _check;
    private bool _disposed;
    private IReadOnlySet<Region>? _regions;
    private int _regionReadFailing;

    /// <summary>Creates the service and reads the state a previous run left behind.</summary>
    /// <param name="settings">Settings repository; the only thing this service writes to.</param>
    /// <param name="client">Check client; the production one in the shipping Collector.</param>
    /// <param name="localVersion">This build's version stamp; an unreadable one means nothing is ever newer.</param>
    /// <param name="clock">Clock used to decide what is due and to stamp attempts.</param>
    /// <param name="jitter">
    /// Draws this process's jitter once; clamped into <c>[0, <see cref="MaxJitter"/>)</c>. A random
    /// draw when null.
    /// </param>
    /// <param name="logger">The local diagnostic log, read at every write; none when null.</param>
    public UpdateCheckService(
        SettingsRepository settings,
        UpdateCheckClient client,
        string localVersion,
        IClock clock,
        Func<TimeSpan>? jitter = null,
        Func<RotatingFileLogger?>? logger = null)
    {
        ArgumentNullException.ThrowIfNull(settings);
        ArgumentNullException.ThrowIfNull(client);
        ArgumentNullException.ThrowIfNull(clock);

        _settings = settings;
        _client = client;
        _clock = clock;
        _logger = logger;
        _local = UpdateVersion.TryParseLocal(localVersion, out var parsed) ? parsed : null;
        Jitter = Clamp(jitter is null ? Random.Shared.NextDouble() * MaxJitter : jitter());

        _enabled = ReadBool(EnabledSetting) ?? true;
        _lastCheckedAtUtc = UtcTimestamp.TryParse(ReadString(LastCheckedSetting), out var lastChecked)
            ? lastChecked
            : null;
        _lastAttemptAtUtc = _lastCheckedAtUtc;
        // Read back only in the shape a check stores: the version is reported, and the installer address is built
        // from it, so a hand-edited or damaged value is no version at all.
        _latestVersion = ReadString(LatestVersionSetting) is { } stored && UpdateMetadata.IsVersion(stored)
            ? stored
            : null;
        _latestSource = _latestVersion is not null && EnumWire<UpdateSource>.TryParse(ReadString(LatestSourceSetting), out var source)
            ? source
            : UpdateSource.GitHub;
        _lastOutcome = ReadString(LastOutcomeSetting);
        if (settings.GetSetting(PolicySetting) is { } raw && raw != "null")
            RestorePolicy(raw);
    }

    private void RestorePolicy(string raw)
    {
        // 旧客户端可以独立改写全区版本和来源。损坏的定向策略不能退化为全区版。
        var saved = UpdateMetadata.Read(System.Text.Encoding.UTF8.GetBytes(raw));
        if (saved.Version is not { } version || saved.Policy is not { } policy)
        {
            _latestVersion = null;
            return;
        }

        if (_latestVersion is { } all && UpdateVersion.TryParse(all, out var universal)
            && UpdateVersion.TryParse(version, out var previous) && UpdateVersion.IsNewer(universal, previous))
        {
            // 旧入口已经读到下一次全区发布。保留已知安全下限，仍要求后续应答带策略。
            _policy = new UpdatePolicy(all, all, all, all, policy.Security);
            return;
        }

        using var document = JsonDocument.Parse(raw);
        if (document.RootElement.TryGetProperty("source", out var origin)
            && origin.ValueKind == JsonValueKind.String && EnumWire<UpdateSource>.TryParse(origin.GetString(), out var source))
            _latestSource = source;
        // 旧格式曾把定向版本写进兼容键，首次读回时修正，避免降级后越区提示。
        if (_latestVersion == version && version != policy.All)
            _settings.SetSetting(LatestVersionSetting, Text(policy.All));
        _latestVersion = version;
        _policy = policy;
    }

    /// <summary>This process's jitter, drawn once at startup and constant afterwards.</summary>
    public TimeSpan Jitter { get; }

    /// <summary>
    /// The check in flight - scheduled or asked for - or the last one that ran; null until the
    /// first is claimed. Claim and publication happen in one locked step, so a caller that loses
    /// the claim always finds the task belonging to the check that won it.
    /// </summary>
    internal Task? Pending
    {
        get
        {
            lock (_gate)
            {
                return _pending;
            }
        }
    }

    /// <summary>
    /// The state <c>GetStatus</c> reports, answered from the cache, and a check scheduled when one is
    /// due. Never waits on a request.
    /// </summary>
    public UpdateCheckSnapshot Observe()
    {
        Schedule();
        return Snapshot();
    }

    /// <summary>按当前有效角色投影缓存的发布信息。仅定向更新需要查询本地角色，不触发网络请求。</summary>
    public UpdateCheckSnapshot Snapshot()
    {
        DateTimeOffset? lastChecked;
        string? latest;
        string? outcome;
        UpdateSource source;
        UpdatePolicy? policy;
        lock (_gate)
        {
            lastChecked = _lastCheckedAtUtc;
            latest = _latestVersion;
            outcome = _lastOutcome;
            source = _latestSource;
            policy = _policy;
        }

        // Switched off, nothing is offered: docs/privacy-boundary.md §8.4 promises the banner goes away (audit
        // 2026-10-03, OE-5). The version found earlier is still reported, for the settings page and diagnostics.
        if (policy is not null && policy.All != latest)
            latest = policy.Select(RegionsWithCharacters());
        var enabled = _enabled;
        var available = enabled && IsNewer(latest);
        var releaseUrl = source == UpdateSource.GitCode && latest is not null
            ? UpdateCheckClient.GitCodeReleaseUrl(latest)!
            : policy is not null && latest is not null
                ? UpdateCheckClient.GitHubReleaseUrl(latest)!
                : UpdateCheckClient.ReleaseUrl;
        return new UpdateCheckSnapshot(
            enabled,
            available,
            latest,
            lastChecked,
            outcome,
            releaseUrl,
            source == UpdateSource.GitCode ? UpdateCheckClient.GitCodeInstallerUrl(latest) : UpdateCheckClient.InstallerUrl(latest),
            available && IsNewer(policy?.Security) ? policy!.Security : null);
    }

    /// <summary>
    /// 有角色的区服。读库失败时不让状态轮询失败：沿用上一次读到的区服；从未读到时返回空集合，即全区版
    /// （评审 2026-12-14 第 13 项）。连续失败只在第一次记日志，恢复后再失败会再记。
    /// </summary>
    private IReadOnlySet<Region> RegionsWithCharacters()
    {
        try
        {
            var regions = _settings.Profiles.RegionsWithCharacters();
            Volatile.Write(ref _regions, regions);
            Volatile.Write(ref _regionReadFailing, 0);
            return regions;
        }
        catch (Exception ex) when (ex is Microsoft.Data.Sqlite.SqliteException or Contracts.Errors.CollectorException
            or InvalidOperationException or FormatException)
        {
            if (Interlocked.Exchange(ref _regionReadFailing, 1) == 0)
            {
                _logger?.Invoke()?.WriteError("update", "update_region_read_failed", ex);
            }

            return Volatile.Read(ref _regions) ?? NoRegions;
        }
    }

    /// <summary>What the sanitized diagnostics report may state. Never an address.</summary>
    public UpdateCheckDiagnostics Diagnostics()
    {
        var snapshot = Snapshot();
        return new UpdateCheckDiagnostics(
            snapshot.Enabled,
            _client.IsDisabledNow,
            snapshot.LastCheckedAtUtc,
            snapshot.LastOutcome,
            snapshot.LatestVersion);
    }

    /// <summary>
    /// Pushes <c>update.check_enabled</c> at the service, so that "saved" and "in force" are the same
    /// moment. The value itself is written by <c>CaptureSettingsStore</c>. Off also stops the check in
    /// flight: nothing more is sent - the mirror included - and a check stopped this way is no attempt,
    /// so nothing is stamped (audit 2026-10-20, F-2).
    /// </summary>
    /// <param name="enabled">Whether checks may run.</param>
    public void ApplySetting(bool enabled)
    {
        _enabled = enabled;
        if (enabled)
        {
            return;
        }

        CancellationTokenSource? check;
        lock (_gate)
        {
            check = _check;
        }

        try
        {
            check?.Cancel();
        }
        catch (ObjectDisposedException)
        {
            // The check ended in between; there is nothing left to stop.
        }
    }

    /// <summary>
    /// Runs one check now, whatever is due, and records it. The seam tests drive; the shipping paths are
    /// <see cref="Observe"/> and <see cref="CheckNowIfAllowedAsync"/>.
    /// </summary>
    /// <param name="cancellationToken">Stops the check.</param>
    public async Task<UpdateCheckResult> CheckNowAsync(CancellationToken cancellationToken = default)
    {
        // Recorded off the caller's thread even when the answer came at once: 立即检查 claims the check on a pipe's read
        // loop, and the write must not wait for the database there (review 2026-12-16 M4).
        var result = await _client.FetchAsync(cancellationToken).ConfigureAwait(ConfigureAwaitOptions.ForceYielding);
        Record(result);
        return result;
    }

    /// <summary>
    /// 立即检查 (<c>CheckUpdateNow</c>): the user asked, so the daily throttle does not apply; the setting and
    /// the kill switch still do, and nothing is sent under either. A check already in flight, scheduled or
    /// asked for, is waited for rather than doubled. Returns once the cache holds the answer.
    /// </summary>
    /// <param name="cancellationToken">The connection's token.</param>
    public async Task<UpdateCheckRequestOutcome> CheckNowIfAllowedAsync(CancellationToken cancellationToken = default)
    {
        if (_disposed || _client.IsDisabledNow)
        {
            return UpdateCheckRequestOutcome.Blocked;
        }

        if (!_enabled)
        {
            return UpdateCheckRequestOutcome.Disabled;
        }

        if (TryClaim() is not { } claim)
        {
            if (Pending is { } pending)
            {
                try
                {
                    await pending.WaitAsync(cancellationToken).ConfigureAwait(false);
                }
                catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
                {
                    // The in-flight check records its own outcome; the cache is what the caller reads.
                }
            }

            return _enabled ? UpdateCheckRequestOutcome.Checked : UpdateCheckRequestOutcome.Disabled;
        }

        try
        {
            lock (_gate)
            {
                _checkedThisProcess = true;
            }

            await RunCheckAsync(cancellationToken).ConfigureAwait(false);
        }
        finally
        {
            Release(claim);
        }

        // Switched off while it ran: the check was stopped and recorded nothing.
        return _enabled ? UpdateCheckRequestOutcome.Checked : UpdateCheckRequestOutcome.Disabled;
    }

    /// <summary>
    /// Stops scheduling and waits for the check in flight, so nothing writes to the database after
    /// the host has started closing it.
    /// </summary>
    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        // Closing and reading the check in flight are one locked step, paired with TryClaim: a
        // claim taken an instant before this either publishes its task here, so it is waited
        // for, or sees _disposed and never starts. Read unlocked, a freshly claimed task could
        // be missed and the host would go on to close the settings store under it.
        Task? pending;
        lock (_gate)
        {
            if (_disposed)
            {
                return;
            }

            _disposed = true;
            pending = _pending;
        }

        _stopping.Cancel();
        var finished = true;
        try
        {
            finished = pending is null || pending.Wait(StopTimeout);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            // The background task swallows its own failures; a wait that faults anyway must not
            // stop the rest of the shutdown.
        }

        if (finished)
        {
            _stopping.Dispose();
            return;
        }

        // The check is still running past the stop budget. It only ever reads the token through
        // this source, so the source outlives it; disposing now would trade a slow check for a
        // crash on the pool thread when it next looks at the token.
        _ = pending!.ContinueWith(
            static (_, state) => ((CancellationTokenSource)state!).Dispose(),
            _stopping, CancellationToken.None,
            TaskContinuationOptions.ExecuteSynchronously, TaskScheduler.Default);
    }

    private void Schedule()
    {
        if (_disposed || !_enabled || !IsDue(_clock.UtcNow))
        {
            return;
        }

        if (TryClaim() is not { } claim)
        {
            return;
        }

        lock (_gate)
        {
            _checkedThisProcess = true;
        }

        _ = Task.Run(async () =>
        {
            try
            {
                await RunCheckAsync(_stopping.Token).ConfigureAwait(false);
            }
            catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
            {
                // A check is a background convenience: a settings write that fails - Record has logged
                // it - must not surface as an unobserved task exception.
            }
            finally
            {
                Release(claim);
            }
        });
    }

    // The claimed check, under a token of its own that ApplySetting(false) cancels (F-2). Published before the
    // setting is read again, and ApplySetting writes the setting before it reads _check: a switch-off either
    // finds this check or is seen by it before anything is sent.
    private async Task RunCheckAsync(CancellationToken cancellationToken)
    {
        using var check = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        lock (_gate)
        {
            _check = check;
        }

        try
        {
            if (_enabled)
            {
                await CheckNowAsync(check.Token).ConfigureAwait(false);
            }
        }
        finally
        {
            lock (_gate)
            {
                if (ReferenceEquals(_check, check))
                {
                    _check = null;
                }
            }
        }
    }

    // Claiming the one check that may be in flight and publishing the task other callers wait on
    // are the same locked step. While they were two steps (2026-09-21 full audit, finding 22), a
    // request that arrived in between found the claim taken and _pending still holding the
    // previous check - null on the very first one - so it reported "checked" without waiting for
    // the check just claimed, and the snapshot it went on to read was the one from before it.
    // Null when a check is already claimed: that caller waits on Pending instead.
    private TaskCompletionSource? TryClaim()
    {
        lock (_gate)
        {
            if (_inFlight || _disposed)
            {
                return null;
            }

            _inFlight = true;
            var claim = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            _pending = claim.Task;
            return claim;
        }
    }

    // Frees the claim first, then wakes the waiters, so a waiter resumes with the outcome already
    // recorded - the only reason it waited. The claim never carries a failure: the check that took
    // it swallows and records its own, and a waiter reads the cache rather than a result.
    private void Release(TaskCompletionSource claim)
    {
        lock (_gate)
        {
            _inFlight = false;
        }

        claim.TrySetResult();
    }

    private bool IsDue(DateTimeOffset now)
    {
        lock (_gate)
        {
            if (_lastAttemptAtUtc is not { } last || last > now)
            {
                return true;
            }

            // Once per process start, past the restart grace; then once a day while it runs.
            return (!_checkedThisProcess && now - last >= RestartGrace) || now - last >= CheckInterval + Jitter;
        }
    }

    // The verdict (Judge, under _gate) and its publication to memory (the second lock below) are two steps with the
    // database write between them. That is sound because a check is single-flight: Schedule and CheckNowIfAllowedAsync
    // both record only under the one claim (TryClaim), so no other Record runs in between. CheckNowAsync is public for
    // tests and takes no claim; two of them at once would each judge against the memory before the other's write, and
    // the later publish would win (review 2026-12-16, CR C5).
    private void Record(UpdateCheckResult result)
    {
        if (result.Outcome == UpdateCheckOutcome.Cancelled)
        {
            // A check abandoned because the process is closing is not an attempt: stamping it would
            // cost the user a day's checking, and the write would race the database closing anyway.
            return;
        }

        var now = UtcTimestamp.Truncate(_clock.UtcNow);
        string? acceptedVersion = null;
        var status = result.Outcome;
        lock (_gate)
        {
            _lastAttemptAtUtc = now;
            if (status == UpdateCheckOutcome.Ok && result.LatestVersion is { } version)
            {
                switch (Judge(result, version))
                {
                    case Verdict.Accept:
                        acceptedVersion = version;
                        break;
                    case Verdict.Behind:
                        // The check worked; it found nothing newer than what is known. OK, and the cache stays.
                        break;
                    default:
                        // A transport success does not mean the installed build is up to date.
                        status = UpdateCheckOutcome.Malformed;
                        break;
                }
            }
        }

        var outcome = EnumWire<UpdateCheckOutcome>.Format(status);
        var values = new Dictionary<string, string>(StringComparer.Ordinal)
        {
            [LastCheckedSetting] = Text(UtcTimestamp.ToText(now)),
            [LastOutcomeSetting] = Text(outcome),
        };

        // A failed check keeps whatever version the last successful one learned: the user is not
        // told the update vanished because a server was down. Where it was learned goes with it.
        if (acceptedVersion is { } latest)
        {
            values[LatestVersionSetting] = Text(result.Policy?.All ?? latest);
            values[LatestSourceSetting] = Text(EnumWire<UpdateSource>.Format(result.Source));
            values[PolicySetting] = result.Policy is null ? "null"
                : JsonSerializer.Serialize(new { version = latest, update_policy = result.Policy, source = EnumWire<UpdateSource>.Format(result.Source) });
        }

        // Stored first, then reported: what the service reports is what a restart reads back. A write the database
        // refuses is logged rather than lost in the background task, and the state stays as stored; only the attempt
        // counts towards the next one (review 2026-12-16).
        try
        {
            _settings.SetSettings(values, _ => 0);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            _logger?.Invoke()?.WriteError("update", "update_state_write_failed", ex);
            throw;
        }

        lock (_gate)
        {
            _lastCheckedAtUtc = now;
            _lastOutcome = outcome;
            if (acceptedVersion is not null)
            {
                _latestVersion = acceptedVersion;
                _latestSource = result.Source;
                _policy = result.Policy;
            }
        }
    }

    private enum Verdict
    {
        /// <summary>Replaces the cached version and policy.</summary>
        Accept,

        /// <summary>Older than the cached version, as a mirror that has not caught up answers: changes nothing.</summary>
        Behind,

        /// <summary>Contradicts the accepted policy: recorded as MALFORMED, the cache stays.</summary>
        Refuse,
    }

    /// <summary>
    /// 判断一次成功应答能否替换缓存（评审 2026-12-14 第 15 项）。
    /// <para>
    /// 比缓存旧的版本不回退缓存，检查本身仍算成功（OK），不再记为元数据异常：镜像落后是正常现象。
    /// 未接受过定向策略时沿用原规则，只有 GitHub 能让版本回落。
    /// </para>
    /// <para>
    /// 已接受定向策略后，同版或更新版的应答必须带策略，且 all、CN、TC、GLOBAL、security 五个目标都不低于已接受的值：
    /// 兼容历史上同一版本曾补发或调高 security 等目标的情况。新的安全补发必须升版并面向全区。
    /// 取舍：降低目标或去掉策略可能把不适合某个区服的版本推给它，也可能是被篡改或过时的副本，这里无法区分，
    /// 因此一律拒绝并记为 MALFORMED；维护者确需降低目标时只能发布新版本，且新版本同样不能降低。
    /// 例外：GitCode 镜像对同一版本仍给出维护者调高之前的策略，是镜像尚未同步，按落后处理（OK，保留已接受的策略）；
    /// 同样的应答来自 GitHub 仍记为 MALFORMED。
    /// </para>
    /// <para>
    /// 以上只约束同一来源内的先后。镜像只是 GitHub 发布的副本：缓存的版本得自 GitCode 时，GitHub 的成功应答始终权威，
    /// 可以下调版本、替换或去掉策略（评审 2026-12-16 M1）。否则镜像误发后撤回、被篡改的虚高版本一旦缓存，
    /// GitHub 再也无法纠正，真正的更新也不会再提示。
    /// </para>
    /// </summary>
    private Verdict Judge(UpdateCheckResult result, string version)
    {
        static bool AtLeast(string? next, string? previous) =>
            !UpdateVersion.TryParse(previous, out var oldVersion) ||
            (UpdateVersion.TryParse(next, out var newVersion) && !UpdateVersion.IsNewer(oldVersion, newVersion));

        if (result.Source == UpdateSource.GitHub && _latestSource == UpdateSource.GitCode)
            return Verdict.Accept;

        var behind = !AtLeast(version, _latestVersion);
        if (_policy is null)
            return behind && result.Source == UpdateSource.GitCode ? Verdict.Behind : Verdict.Accept;

        if (behind)
            return Verdict.Behind;

        if (result.Policy is { } next
            && AtLeast(next.All, _policy.All)
            && AtLeast(next.Cn, _policy.Cn)
            && AtLeast(next.Tc, _policy.Tc)
            && AtLeast(next.Global, _policy.Global)
            && AtLeast(next.Security, _policy.Security))
            return Verdict.Accept;

        return result.Source == UpdateSource.GitCode && version == _latestVersion ? Verdict.Behind : Verdict.Refuse;
    }

    private bool IsNewer(string? latest) =>
        _local is { } running && UpdateVersion.TryParse(latest, out var published) &&
        UpdateVersion.IsNewer(published, running);

    private static TimeSpan Clamp(TimeSpan jitter) =>
        jitter <= TimeSpan.Zero ? TimeSpan.Zero
        : jitter >= MaxJitter ? MaxJitter - TimeSpan.FromTicks(1)
        : jitter;

    private static string Text(string value) => JsonValue.Create(value)!.ToJsonString();

    private JsonNode? ReadSetting(string key)
    {
        try
        {
            var raw = _settings.GetSetting(key);
            return raw is null ? null : JsonNode.Parse(raw);
        }
        catch (Exception ex) when (ex is JsonException or Contracts.Errors.CollectorException)
        {
            return null;
        }
    }

    private bool? ReadBool(string key) =>
        ReadSetting(key) is JsonValue value && value.TryGetValue<bool>(out var flag) ? flag : null;

    private string? ReadString(string key) =>
        ReadSetting(key) is JsonValue value && value.TryGetValue<string>(out var text) &&
        !string.IsNullOrWhiteSpace(text)
            ? text
            : null;
}
