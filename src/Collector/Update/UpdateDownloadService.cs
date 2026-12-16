using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Time;

namespace MentorRecorder.Collector.Update;

/// <summary>
/// 下载并安装, the Collector's half: the installer of the newer version, fetched only when the user asks
/// (<c>StartUpdateDownload</c>), checked against the SHA-256 published beside it, and kept in <c>updates\</c> beside
/// the database for the Desktop to start. This service never runs what it downloaded.
///
/// One download at a time, held in memory: IDLE → DOWNLOADING → VERIFYING → READY | FAILED, and a cancel goes back to
/// IDLE. <see cref="Start"/> and <see cref="Cancel"/> answer at once - they are called on the IPC read loop - and the
/// download itself (<see cref="UpdateDownloadTransfer"/>) runs on a background task. When replacing a download,
/// it rechecks regional eligibility after the old one has stopped, before it touches the files or network.
/// <see cref="Snapshot"/> is what every <c>UpdateStatus</c> reports, received bytes included,
/// so polling <c>GetStatus</c> shows the progress.
///
/// One transfer at a time: a new one cannot touch the files while the last is still alive, not even after a
/// cancel - a step that cannot be cancelled, such as flushing or renaming a large file, may outlive any wait - so two
/// downloads never meet on the same file. And at most one new download per
/// <see cref="UpdateDownloadLimits.StartInterval"/>, however often it is asked for. Switching the update check off
/// withdraws a download that is running or ready (<see cref="Withdraw"/>).
///
/// A READY installer asked for again is hashed once more on the background task (VERIFYING) before it is called
/// READY a second time, so a file changed on disk since is downloaded afresh rather than offered - unless it was
/// verified less than the start interval ago. Every download that starts writes one log line, and one when it ends;
/// neither names an address, because a release asset's redirect target carries a signed query string.
/// </summary>
public sealed class UpdateDownloadService : IDisposable
{
    /// <summary>How long <see cref="Dispose"/> waits for a cancelled download to remove its partial file.</summary>
    public static readonly TimeSpan StopTimeout = TimeSpan.FromSeconds(5);

    /// <summary>
    /// How long a replacement can wait in the background for the previous transfer to finish before returning to IDLE.
    /// </summary>
    public static readonly TimeSpan WithdrawnUnwindWait = TimeSpan.FromSeconds(2);

    private const string LogComponent = "update";

    private readonly UpdateCheckService _check;
    private readonly UpdateCheckClient _client;
    private readonly UpdateDownloadFiles _files;
    private readonly IClock _clock;
    private readonly Func<RotatingFileLogger> _logger;
    private readonly UpdateDownloadLimits _limits;
    private readonly object _gate = new();

    private UpdateDownloadSnapshot _current = UpdateDownloadSnapshot.Idle;
    private MirrorOffer? _mirrorOffer;
    private int _mirrorOffersMade;
    private Job? _job;
    private long _generation;
    private long? _withdrawn;
    private TimeSpan? _launchedAt;
    private TimeSpan? _verifiedAt;
    private bool _disposed;

    /// <summary>Creates the service. Sends nothing and touches no file.</summary>
    /// <param name="check">The update check: whether it is switched on, and the newest version it learned.</param>
    /// <param name="client">Sends the two requests of a download; the kill switch is read through it.</param>
    /// <param name="files">The <c>updates</c> folder in the Collector's data directory.</param>
    /// <param name="clock">Measures how long a download took, for the log, and the start interval.</param>
    /// <param name="logger">The local diagnostic log, read at every write; none when null.</param>
    /// <param name="limits">
    /// Size cap, time limits and start interval; <see cref="UpdateDownloadLimits.Default"/> when null.
    /// </param>
    public UpdateDownloadService(
        UpdateCheckService check,
        UpdateCheckClient client,
        UpdateDownloadFiles files,
        IClock clock,
        Func<RotatingFileLogger>? logger = null,
        UpdateDownloadLimits? limits = null)
    {
        ArgumentNullException.ThrowIfNull(check);
        ArgumentNullException.ThrowIfNull(client);
        ArgumentNullException.ThrowIfNull(files);
        ArgumentNullException.ThrowIfNull(clock);

        _check = check;
        _client = client;
        _files = files;
        _clock = clock;
        _logger = logger ?? (static () => RotatingFileLogger.Disabled);
        _limits = limits ?? UpdateDownloadLimits.Default;
    }

    /// <summary>
    /// Called on the background task when a download or a re-check has ended, before its outcome is published. A seam
    /// for the tests that cancel or withdraw in the instant before READY; null in the shipping Collector.
    /// </summary>
    internal Action? BeforeOutcome { get; set; }

    /// <summary>The background task of the last download or re-check started; null until one is.</summary>
    internal Task? Running
    {
        get
        {
            lock (_gate)
            {
                return _job?.Task;
            }
        }
    }

    /// <summary>The download as it stands. Touches nothing.</summary>
    public UpdateDownloadSnapshot Snapshot()
    {
        lock (_gate)
        {
            return SnapshotLocked();
        }
    }

    /// <summary>Resolves the matching offer once. Late responses return the current state without changing it.</summary>
    /// <param name="offerId">ID from the current download snapshot.</param>
    /// <param name="useGitCode">True to attempt the switch, false to continue GitHub.</param>
    public UpdateDownloadSnapshot ResolveMirrorOffer(string offerId, bool useGitCode)
    {
        WithdrawUnlessCurrent(_check.Snapshot());
        lock (_gate)
        {
            if (_mirrorOffer is { } offer &&
                string.Equals(SnapshotLocked().MirrorOfferId, offerId, StringComparison.OrdinalIgnoreCase))
            {
                _mirrorOffer = null;
                offer.Decision.TrySetResult(useGitCode);
            }
            return SnapshotLocked();
        }
    }

    /// <summary>
    /// Mirror offers put to the player since the service was created, answered or not. A snapshot shows an offer only
    /// while its download runs, so this is how the tests tell "none was ever made" from "none is open now".
    /// </summary>
    internal int MirrorOffersMade => Volatile.Read(ref _mirrorOffersMade);

    private UpdateDownloadSnapshot SnapshotLocked() =>
        _current.State == UpdateDownloadState.Downloading && _mirrorOffer is { } offer &&
        offer.Generation == _generation
            ? _current with { MirrorOfferId = offer.Id }
            : _current;

    // Null when the offer could not be put to the player at all: not a decline (audit 2026-11-20, F-2).
    private async Task<bool?> OfferMirrorAsync(long generation, CancellationToken cancellation)
    {
        var offer = new MirrorOffer(generation);
        lock (_gate)
        {
            if (_disposed || generation != _generation || _current.State != UpdateDownloadState.Downloading ||
                cancellation.IsCancellationRequested)
            {
                return null;
            }
            _mirrorOffer = offer;
            Interlocked.Increment(ref _mirrorOffersMade);
        }

        try
        {
            return await offer.Decision.Task.WaitAsync(cancellation).ConfigureAwait(false);
        }
        finally
        {
            lock (_gate)
            {
                if (ReferenceEquals(_mirrorOffer, offer)) _mirrorOffer = null;
            }
        }
    }

    /// <summary>
    /// <c>StartUpdateDownload</c>. Answers at once with the state it leaves behind: the running download when one is
    /// running; FAILED (DISABLED) when the check is switched off or the kill switch is set, and FAILED (NO_UPDATE)
    /// when no version newer than this build is known - <paramref name="reinstall"/> waives "newer", not "known" -
    /// in both cases with nothing sent; READY at once when the installer of that version was verified less than the
    /// start interval ago; the state as it stands, with nothing started, while the last download is still finishing
    /// or when one was started less than the start interval ago; VERIFYING when the installer of that version is
    /// READY and is being hashed once more; otherwise DOWNLOADING, with the download started on a background task.
    /// </summary>
    /// <param name="reinstall">Download the newest published version whatever this build is (maintainer tools).</param>
    /// <param name="expectedVersion">用户看到的版本。区服或版本变化后需重新确认；旧客户端可以省略。</param>
    public UpdateDownloadSnapshot Start(bool reinstall = false, string? expectedVersion = null)
    {
        var check = _check.Snapshot();
        WithdrawUnlessCurrent(check, out var withdrawn);

        lock (_gate)
        {
            if (_disposed || _current.IsRunning)
            {
                return SnapshotLocked();
            }

            if (Refusal(check, reinstall, expectedVersion) is { } refusal)
            {
                // A delayed request for a superseded offer cannot revoke the current verified file.
                if (refusal.Failure == UpdateDownloadFailure.NoUpdate && expectedVersion is not null
                    && expectedVersion != check.LatestVersion && _current.State == UpdateDownloadState.Ready
                    && _current.Version == check.LatestVersion)
                    return _current;

                // FAILED keeps nothing usable: an installer that was READY is no longer offered.
                Discard(_current);
                _current = refusal;
                return _current;
            }

            var version = check.LatestVersion!;
            var ready = _current is { State: UpdateDownloadState.Ready } current && current.Version == version &&
                        _files.InstallerLength(version) == current.ReceivedBytes
                ? current
                : null;
            if (ready is null && _current.State == UpdateDownloadState.Ready)
            {
                // Its file has gone or changed, or a newer version is out: that READY no longer holds, even if
                // nothing new may start yet.
                _current = UpdateDownloadSnapshot.Idle;
            }

            // Only a replacement can queue behind the job this request withdrew. An explicit cancel
            // still requires that job to finish before the user can start another download.
            if ((ready is not null && IsRecent(_verifiedAt)) || IsRecent(_launchedAt)
                || (_job is { Task.IsCompleted: false } && _job.Task != withdrawn))
            {
                return _current;
            }

            Launch(version, reinstall, ready, withdrawn);
            return _current;
        }
    }

    /// <summary>
    /// <c>CancelUpdateDownload</c>. Stops a running download: IDLE at once, the read in flight abandoned and the
    /// <c>.part</c> removed as the background task unwinds. Changes nothing in any other state.
    /// </summary>
    public UpdateDownloadSnapshot Cancel()
    {
        Job? job;
        lock (_gate)
        {
            if (!_current.IsRunning)
            {
                return _current;
            }

            job = _job;
            _generation++;
            _current = UpdateDownloadSnapshot.Idle;
        }

        _ = job?.TryCancelAsync();
        return UpdateDownloadSnapshot.Idle;
    }

    /// <summary>
    /// The update check was switched off, and then nothing is offered (docs/privacy-boundary.md §8.4). A running
    /// download or re-check is stopped the way <see cref="Cancel"/> stops it, an installer that was READY - or was
    /// being checked again - is deleted, and the download reports FAILED (DISABLED) with a sentence saying so.
    /// Changes nothing when no download was running or ready. Answers at once.
    /// </summary>
    public UpdateDownloadSnapshot Withdraw() => WithdrawUnlessCurrent(null);

    /// <summary>
    /// 在状态和检查应答中撤回已不适用的下载，防止角色被删除后继续提供旧安装包。
    /// <para>
    /// 适用版本变了（<paramref name="check"/> 仍开启）时只改状态：停止进行中的下载（后台任务按取消的方式清理它写下的
    /// <c>.part</c>），READY 回到 IDLE，不在 IPC 读循环里删文件；Desktop 可能正在对那个文件求哈希，删除失败也会让状态与
    /// 磁盘不一致。不再提供的安装包由下一次下载或启动时的 <see cref="RemoveLeftovers"/> 清除（评审 2026-12-14 第 14 项）。
    /// 关闭更新检查（<paramref name="check"/> 为 null 或已关闭）时按 <see cref="Withdraw"/> 的约定删除。
    /// </para>
    /// </summary>
    /// <param name="check">当前的检查状态；null 表示更新检查已关闭。</param>
    internal UpdateDownloadSnapshot WithdrawUnlessCurrent(UpdateCheckSnapshot? check) => WithdrawUnlessCurrent(check, out _);

    /// <param name="check">当前的检查状态；null 表示更新检查已关闭。</param>
    /// <param name="stopped">这次停止的下载任务，仍在收尾；没有停止任何下载时为 null。</param>
    private UpdateDownloadSnapshot WithdrawUnlessCurrent(UpdateCheckSnapshot? check, out Task? stopped)
    {
        stopped = null;
        Job? job = null;
        UpdateDownloadSnapshot withdrawn;
        var superseded = check is { Enabled: true };
        lock (_gate)
        {
            var previous = _current;
            if (_disposed || !(previous.IsRunning || previous.State == UpdateDownloadState.Ready)
                || (superseded && check!.LatestVersion == previous.Version))
            {
                return SnapshotLocked();
            }

            if (previous.IsRunning)
            {
                // The background task deletes what it wrote when it unwinds; when the check is switched off,
                // DiscardIfWithdrawn the rest.
                job = _job;
                if (!superseded)
                {
                    _withdrawn = _generation;
                }

                _generation++;
            }
            else if (!superseded)
            {
                Discard(previous);
            }

            _current = withdrawn = superseded
                ? UpdateDownloadSnapshot.Idle
                : UpdateDownloadSnapshot.Failed(previous.Version, UpdateDownloadFailure.Disabled, UpdateDownloadMessages.Withdrawn);
        }

        _ = job?.TryCancelAsync();
        stopped = job?.Task;
        return withdrawn;
    }

    /// <summary>
    /// Removes what an earlier run left in <c>updates\</c> - <c>.part</c> files, installers of versions no longer
    /// offered - and only that (<see cref="UpdateDownloadFiles.RemoveLeftovers"/>). Called once at startup; the
    /// installer of the newest version, while it is still newer than this build, stays.
    /// </summary>
    /// <returns>How many files were removed.</returns>
    public int RemoveLeftovers()
    {
        lock (_gate)
        {
            if (_disposed || _current.IsRunning)
            {
                return 0;
            }
        }

        var check = _check.Snapshot();
        return _files.RemoveLeftovers(check.UpdateAvailable ? check.LatestVersion : null);
    }

    /// <summary>
    /// Stops the Collector's side: a running download is cancelled the way <see cref="Cancel"/> does it and waited for,
    /// up to <see cref="StopTimeout"/>, so the process does not exit with a partial file. Nothing starts afterwards.
    /// </summary>
    public void Dispose()
    {
        Job? job;
        lock (_gate)
        {
            if (_disposed)
            {
                return;
            }

            _disposed = true;
            _generation++;
            if (_current.IsRunning)
            {
                _current = UpdateDownloadSnapshot.Idle;
            }

            job = _job;
        }

        if (job is null)
        {
            return;
        }

        try
        {
            Task.WhenAll(job.TryCancelAsync(), job.Task).Wait(StopTimeout);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            // The task handles its own failures; a wait that faults anyway must not stop the rest of the shutdown.
        }
    }

    private UpdateDownloadSnapshot? Refusal(UpdateCheckSnapshot check, bool reinstall, string? expectedVersion)
    {
        if (_client.IsDisabledNow)
        {
            return UpdateDownloadSnapshot.Failed(null, UpdateDownloadFailure.Disabled);
        }

        if (!check.Enabled)
        {
            return UpdateDownloadSnapshot.Failed(null, UpdateDownloadFailure.Disabled, UpdateDownloadMessages.SettingOff);
        }

        return check.LatestVersion is null || (!reinstall && !check.UpdateAvailable)
            || (expectedVersion is not null && expectedVersion != check.LatestVersion)
            ? UpdateDownloadSnapshot.Failed(null, UpdateDownloadFailure.NoUpdate)
            : null;
    }

    private void Discard(UpdateDownloadSnapshot previous)
    {
        if (previous is { State: UpdateDownloadState.Ready, Version: { } version })
        {
            _files.DiscardInstaller(version);
        }
    }

    // Called under the lock. A moment ago means less than the start interval on the monotonic clock.
    private bool IsRecent(TimeSpan? at) => at is { } moment && _clock.Elapsed - moment < _limits.StartInterval;

    // Reserve the new generation under the lock so Cancel, Withdraw and Dispose can revoke it even while queued.
    private void Launch(string version, bool reinstall, UpdateDownloadSnapshot? ready, Task? withdrawn)
    {
        var generation = ++_generation;
        var cancel = new CancellationTokenSource();
        _launchedAt = _clock.Elapsed;
        _current = ready is null
            ? UpdateDownloadSnapshot.Downloading(version, 0, null)
            : UpdateDownloadSnapshot.Verifying(version, ready.ReceivedBytes ?? 0, ready.TotalBytes);
        var task = Task.Run(() => RunAsync(generation, version, reinstall, ready, cancel, withdrawn));
        _job = new Job(task, cancel);
    }

    private async Task<bool> CanReplaceAsync(
        Task withdrawn, long generation, string version, bool reinstall, CancellationToken cancellation)
    {
        try
        {
            await withdrawn.WaitAsync(WithdrawnUnwindWait, CancellationToken.None).ConfigureAwait(false);
        }
        catch (TimeoutException)
        {
            Publish(generation, UpdateDownloadSnapshot.Idle);
            // Keep ownership until cleanup actually ends, even on cancellation or timeout.
            await withdrawn.ConfigureAwait(false);
            return false;
        }

        cancellation.ThrowIfCancellationRequested();
        var check = _check.Snapshot();
        lock (_gate)
        {
            if (_disposed || generation != _generation)
                return false;
            // Pin the offer even for older clients that omitted expected_version.
            if (Refusal(check, reinstall, version) is { } refusal)
            {
                _current = refusal;
                return false;
            }

            _launchedAt = _clock.Elapsed;
            return true;
        }
    }

    private async Task RunAsync(
        long generation,
        string version,
        bool reinstall,
        UpdateDownloadSnapshot? ready,
        CancellationTokenSource cancel,
        Task? withdrawn)
    {
        try
        {
            if (withdrawn is not null &&
                !await CanReplaceAsync(withdrawn, generation, version, reinstall, cancel.Token).ConfigureAwait(false))
                return;

            cancel.Token.ThrowIfCancellationRequested();
            if (ready is not null && await IsIntactAsync(ready, cancel.Token).ConfigureAwait(false))
            {
                BeforeOutcome?.Invoke();
                // No offer was put to the player in this re-check.
                Publish(generation, ready with { MirrorOutcome = null });
                return;
            }

            await DownloadAsync(generation, version, reinstall, cancel.Token).ConfigureAwait(false);
        }
        catch (OperationCanceledException) when (cancel.IsCancellationRequested)
        {
            // Cancel, Withdraw or Dispose has already reported the state.
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            // A download is a background convenience and must never surface as an unobserved task exception.
            _logger().WriteError(LogComponent, "update_download_crashed", ex);
            Publish(generation, UpdateDownloadSnapshot.Failed(version, UpdateDownloadFailure.TransportFailed));
        }
        finally
        {
            DiscardIfWithdrawn(generation, version);
            cancel.Dispose();
        }
    }

    // Withdraw took this task's download away while it ran: an installer it was checking again, or had just verified
    // and renamed, goes too. A queued replacement waits until this cleanup has finished.
    private void DiscardIfWithdrawn(long generation, string version)
    {
        lock (_gate)
        {
            if (_withdrawn == generation)
            {
                _files.DiscardInstaller(version);
            }
        }
    }

    private async Task<bool> IsIntactAsync(UpdateDownloadSnapshot ready, CancellationToken cancellationToken) =>
        ready.Sha256 is { } expected &&
        await _files.HashInstallerAsync(ready.Version!, cancellationToken).ConfigureAwait(false) == expected;

    private async Task DownloadAsync(long generation, string version, bool reinstall, CancellationToken cancellation)
    {
        if (!Publish(generation, UpdateDownloadSnapshot.Downloading(version, 0, null)))
            return;
        var started = _clock.Elapsed;
        _logger().Write(LogLevel.Info, LogComponent, "update_download_started", new Dictionary<string, object?>
        {
            ["version"] = version,
            ["reinstall"] = reinstall,
        });

        var transfer = new UpdateDownloadTransfer(
            _client, _files, _limits, version, snapshot => Publish(generation, snapshot),
            token => OfferMirrorAsync(generation, token));
        UpdateDownloadSnapshot outcome;
        string? errorType = null;
        try
        {
            outcome = await transfer.RunAsync(cancellation).ConfigureAwait(false);
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            LogFinished(version, "CANCELLED", transfer.ReceivedBytes, started, null, transfer.MirrorOutcome);
            throw;
        }
        catch (UpdateDownloadFailedException failed)
        {
            outcome = UpdateDownloadSnapshot.Failed(version, failed.Failure);
            errorType = failed.ErrorType;
        }

        // The player who chose GitCode learns whether the switch happened (audit 2026-11-20, F-2).
        outcome = outcome with { MirrorOutcome = transfer.MirrorOutcome };
        BeforeOutcome?.Invoke();
        if (!Publish(generation, outcome) && outcome.FilePath is not null)
        {
            // Cancelled, or the Collector stopping, between the rename and this line: what IDLE reports is what
            // stays on disk, so the installer goes too.
            _files.DiscardInstaller(version);
            LogFinished(version, "CANCELLED", transfer.ReceivedBytes, started, null, transfer.MirrorOutcome);
            return;
        }

        var token = outcome.Failure is { } failure
            ? EnumWire<UpdateDownloadFailure>.Format(failure)
            : EnumWire<UpdateDownloadState>.Format(outcome.State);
        LogFinished(version, token, transfer.ReceivedBytes, started, errorType, transfer.MirrorOutcome);
    }

    private void LogFinished(
        string version, string outcome, long bytes, TimeSpan started, string? errorType, string? mirrorOffer = null)
    {
        var fields = new Dictionary<string, object?>
        {
            ["version"] = version,
            ["outcome"] = outcome,
            ["bytes"] = bytes,
            ["duration_ms"] = (long)Math.Max(0, (_clock.Elapsed - started).TotalMilliseconds),
        };
        if (errorType is not null)
        {
            fields["error_type"] = errorType;
        }

        if (mirrorOffer is not null)
        {
            fields["mirror_offer"] = mirrorOffer;
        }

        _logger().Write(outcome is "READY" or "CANCELLED" ? LogLevel.Info : LogLevel.Warn, LogComponent,
            "update_download_finished", fields);
    }

    // A state from a download that has since been cancelled, replaced or stopped is dropped; false then.
    private bool Publish(long generation, UpdateDownloadSnapshot next)
    {
        lock (_gate)
        {
            if (generation != _generation || _disposed)
            {
                return false;
            }

            _current = next;
            if (next.State == UpdateDownloadState.Ready)
            {
                _verifiedAt = _clock.Elapsed;
            }

            return true;
        }
    }

    private sealed record MirrorOffer(long Generation)
    {
        public string Id { get; } = Guid.NewGuid().ToString();
        public TaskCompletionSource<bool> Decision { get; } = new(TaskCreationOptions.RunContinuationsAsynchronously);
    }

    private sealed record Job(Task Task, CancellationTokenSource Cancellation)
    {
        public async Task TryCancelAsync()
        {
            try
            {
                // The pipe reader must not run transport cancellation callbacks inline.
                await Cancellation.CancelAsync().ConfigureAwait(false);
            }
            catch (ObjectDisposedException)
            {
                // The download had already ended and released its source.
            }
            catch (AggregateException)
            {
                // A callback failed while the read was being abandoned; the task still unwinds and cleans up.
            }
        }
    }
}
