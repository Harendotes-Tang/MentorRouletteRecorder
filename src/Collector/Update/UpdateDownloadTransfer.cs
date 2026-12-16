using System.Diagnostics;
using System.Security.Cryptography;

namespace MentorRecorder.Collector.Update;

/// <summary>
/// One download of one installer, as <see cref="UpdateDownloadService"/> runs it on its background task.
///
/// In order: <c>updates\</c> is made ready, held until the download is done with it, and cleared of leftovers; the
/// published checksum is fetched; the installer is asked for and streamed into <c>&lt;name&gt;.part</c>, opened for
/// this process alone, hashed while it is written and abandoned the moment it passes the size cap; the file is flushed
/// to disk, its hash compared with the published one, and only then renamed to its final name - where it is hashed
/// once more, because READY describes the file kept, not the bytes written. Nothing is sent before the folder is
/// known to be usable.
///
/// The limits (<see cref="UpdateDownloadLimits"/>): a declared length over the cap is refused before a byte is read;
/// no byte for the idle limit, or the whole download past the overall limit, is TIMEOUT. A failure ends in
/// <see cref="UpdateDownloadFailedException"/>, the caller's cancel in <see cref="OperationCanceledException"/>; on
/// every way out but success the <c>.part</c> is deleted, and so is the file under the final name when it got that
/// far. Never names an address: the client builds them all.
/// </summary>
internal sealed class UpdateDownloadTransfer
{
    private const int BufferBytes = 81920;
    private const int SlowBytesPerSecond = 256 * 1024;
    private const int ProbeBytes = 256 * 1024;
    private static readonly TimeSpan ProbeTimeout = TimeSpan.FromSeconds(5);

    /// <summary>The log's <c>error_type</c> when GitCode publishes another checksum than GitHub's.</summary>
    internal const string MirrorChecksumDiffers = "MIRROR_CHECKSUM_DIFFERS";

    private readonly UpdateCheckClient _client;
    private readonly UpdateDownloadFiles _files;
    private readonly UpdateDownloadLimits _limits;
    private readonly string _version;
    private readonly Action<UpdateDownloadSnapshot> _publish;
    private readonly Func<CancellationToken, Task<bool?>> _offerMirror;
    private long? _total;
    private long _receivedBytes;

    /// <summary>Prepares a download; starts nothing.</summary>
    /// <param name="client">Sends the two requests.</param>
    /// <param name="files">The <c>updates</c> folder.</param>
    /// <param name="limits">Size cap, idle and overall limits.</param>
    /// <param name="version">A published version: three plain numbers.</param>
    /// <param name="publish">Receives every change of state: progress, then VERIFYING.</param>
    /// <param name="offerMirror">
    /// Asks the Desktop to resolve a faster-mirror offer until the attempt ends: true to switch, false declined,
    /// null when the offer could not be made at all (the download had already left DOWNLOADING).
    /// </param>
    public UpdateDownloadTransfer(
        UpdateCheckClient client,
        UpdateDownloadFiles files,
        UpdateDownloadLimits limits,
        string version,
        Action<UpdateDownloadSnapshot> publish,
        Func<CancellationToken, Task<bool?>> offerMirror)
    {
        _client = client;
        _files = files;
        _limits = limits;
        _version = UpdateMetadata.IsVersion(version)
            ? version
            : throw new ArgumentException("not a published version", nameof(version));
        _publish = publish;
        _offerMirror = offerMirror;
    }

    /// <summary>
    /// What became of the GitCode offer, for the local log and the attempt's final <c>download.mirror_outcome</c>:
    /// null while none was answered by the player, else
    /// <c>declined</c>, <c>switched</c> (the rest of the file really came from GitCode),
    /// <c>not_switched_faster_primary</c> (GitHub caught up while the player decided),
    /// <c>not_switched_mirror_unavailable</c> (the mirror could not be re-opened in time, or no longer matched) or
    /// <c>not_switched_primary_ended</c> (GitHub finished, failed or the download was stopped before the switch
    /// took effect). The download is correct either way; without this nothing says that a switch the player chose
    /// did not happen (audit 2026-11-19 F-2, 2026-11-20 F-2). Cleared again when GitHub then fails and the
    /// download falls back to GitCode by itself, which no answer to the offer describes.
    /// </summary>
    public string? MirrorOutcome { get; private set; }

    /// <summary>Bytes written to the <c>.part</c> so far.</summary>
    public long ReceivedBytes => Interlocked.Read(ref _receivedBytes);

    /// <summary>Runs the download to its end.</summary>
    /// <param name="cancellation">The user's cancel, or the Collector stopping.</param>
    /// <returns>The READY state, with the verified file.</returns>
    public async Task<UpdateDownloadSnapshot> RunAsync(CancellationToken cancellation)
    {
        using var overall = CancellationTokenSource.CreateLinkedTokenSource(cancellation);
        overall.CancelAfter(_limits.TotalTimeout);
        using var folder = OnDisk(() => _files.Prepare());
        OnDisk(() => _files.RemoveLeftovers());

        string? expected = null;
        UpdateDownloadFailedException? primaryFailure = null;
        UpdateInstallerResponse? selectedMirror = null;
        foreach (var source in new[] { UpdateSource.GitHub, UpdateSource.GitCode })
        {
            cancellation.ThrowIfCancellationRequested();
            if (overall.IsCancellationRequested) throw new UpdateDownloadFailedException(UpdateDownloadFailure.Timeout);
            if (_client.IsDisabledNow) throw new UpdateDownloadFailedException(UpdateDownloadFailure.Disabled);
            try
            {
                var published = await ChecksumAsync(source, cancellation, overall.Token).ConfigureAwait(false);
                if (expected is not null && expected != published)
                {
                    // Only GitCode, once GitHub has failed, can disagree with a checksum already read. The mirror is
                    // refused, but no installer was compared: the player is told why GitHub failed, and the log
                    // says why the mirror did not stand in (audit 2026-12-06, F-1).
                    throw new UpdateDownloadFailedException(
                        primaryFailure?.Failure ?? UpdateDownloadFailure.ChecksumMismatch, MirrorChecksumDiffers);
                }
                expected ??= published;
                using var idle = CancellationTokenSource.CreateLinkedTokenSource(overall.Token);
                idle.CancelAfter(_limits.IdleTimeout);
                using var installer = await OpenAsync(source, cancellation, idle.Token).ConfigureAwait(false);
                if (source == UpdateSource.GitHub && installer.ContentLength is > 0)
                {
                    var (ready, mirror) = await StorePrimaryAsync(installer, expected, cancellation, overall.Token, idle)
                        .ConfigureAwait(false);
                    if (ready is not null) return ready;
                    selectedMirror = mirror;
                    break;
                }

                return await StoreResponseAsync(installer, expected, cancellation, overall.Token, idle).ConfigureAwait(false);
            }
            catch (UpdateDownloadFailedException ex) when (source == UpdateSource.GitHub &&
                ex.Failure is not UpdateDownloadFailure.DiskFailed and not UpdateDownloadFailure.Disabled &&
                !overall.IsCancellationRequested && !cancellation.IsCancellationRequested && ex.ErrorType != "KEPT_FILE_CHANGED")
            {
                primaryFailure = ex;
                // The download now goes to GitCode on its own, whatever the player answered: an earlier
                // answer no longer says where the file comes from (re-review 2026-11-20, R2-1).
                MirrorOutcome = null;
            }
            catch (UpdateDownloadFailedException ex) when (source == UpdateSource.GitCode && primaryFailure is not null &&
                ex.ErrorType != MirrorChecksumDiffers &&
                ex.Failure is not UpdateDownloadFailure.DiskFailed and not UpdateDownloadFailure.Disabled and not UpdateDownloadFailure.ChecksumMismatch)
            {
                throw primaryFailure;
            }
        }
        using (selectedMirror)
        using (var idle = CancellationTokenSource.CreateLinkedTokenSource(overall.Token))
        {
            cancellation.ThrowIfCancellationRequested();
            if (overall.IsCancellationRequested) throw new UpdateDownloadFailedException(UpdateDownloadFailure.Timeout);
            return await StoreResponseAsync(selectedMirror!, expected!, cancellation, overall.Token, idle).ConfigureAwait(false);
        }
    }

    private Task<UpdateDownloadSnapshot> StoreResponseAsync(
        UpdateInstallerResponse installer, string expected, CancellationToken cancellation,
        CancellationToken overall, CancellationTokenSource idle)
    {
        _total = installer.ContentLength;
        Interlocked.Exchange(ref _receivedBytes, 0);
        _publish(UpdateDownloadSnapshot.Downloading(_version, 0, _total));
        return StoreAsync(installer.Body!, expected, cancellation, overall, idle);
    }

    // Keep one writer. Only a successful mirror re-open can interrupt the primary's read. If the
    // primary is already verifying, let it finish. Neither normal completion nor cancel waits on user input.
    private async Task<(UpdateDownloadSnapshot? Ready, UpdateInstallerResponse? Mirror)> StorePrimaryAsync(
        UpdateInstallerResponse installer, string expected, CancellationToken cancellation,
        CancellationToken overall, CancellationTokenSource primaryIdle)
    {
        using var stopProbe = CancellationTokenSource.CreateLinkedTokenSource(overall);
        var primary = StoreResponseAsync(installer, expected, cancellation, overall, primaryIdle);
        var probe = TryPrepareMirrorAsync(expected, installer.ContentLength!.Value, stopProbe.Token, cancellation);
        var switched = false;
        try
        {
            if (await Task.WhenAny(primary, probe).ConfigureAwait(false) == probe &&
                await probe.ConfigureAwait(false) is { } mirror && !primary.IsCompleted)
            {
                await primaryIdle.CancelAsync().ConfigureAwait(false);
                try
                {
                    return (await primary.ConfigureAwait(false), null);
                }
                catch (UpdateDownloadFailedException ex) when (
                    ex.Failure == UpdateDownloadFailure.Timeout && !overall.IsCancellationRequested)
                {
                    // Only here does the mirror take over; every other way out keeps GitHub's result.
                    switched = true;
                    MirrorOutcome = "switched";
                    return (null, mirror);
                }
            }

            return (await primary.ConfigureAwait(false), null);
        }
        finally
        {
            await stopProbe.CancelAsync().ConfigureAwait(false);
            var unused = await probe.ConfigureAwait(false);
            if (!switched) unused?.Dispose();
        }
    }

    private async Task<UpdateInstallerResponse?> TryPrepareMirrorAsync(
        string expected, long total, CancellationToken cancellation, CancellationToken userCancellation)
    {
        try
        {
            var primaryRate = await WaitForSlowPrimaryAsync(cancellation).ConfigureAwait(false);
            if (userCancellation.IsCancellationRequested || ReceivedBytes >= total) return null;
            var sampleStart = Stopwatch.GetTimestamp();
            var primaryBytes = ReceivedBytes;
            var sample = await ProbeMirrorAsync(expected, total, cancellation, userCancellation).ConfigureAwait(false);
            primaryRate = Math.Max(primaryRate, Rate(ReceivedBytes - primaryBytes, sampleStart, minimumSeconds: 1));
            if (sample is not { } mirror || !MirrorFinishesSooner(total, ReceivedBytes, primaryRate,
                    mirror.BytesPerSecond, mirror.SetupSeconds))
            {
                return null;
            }

            var decisionStart = Stopwatch.GetTimestamp();
            primaryBytes = ReceivedBytes;
            switch (await _offerMirror(cancellation).ConfigureAwait(false))
            {
                case null:
                    return null;
                case false:
                    MirrorOutcome = "declined";
                    return null;
            }

            var received = ReceivedBytes;
            if (userCancellation.IsCancellationRequested || received >= total)
            {
                MirrorOutcome = "not_switched_primary_ended";
                return null;
            }

            primaryRate = Math.Max(primaryRate, Rate(received - primaryBytes, decisionStart, minimumSeconds: 1));
            if (!MirrorFinishesSooner(total, received, primaryRate, mirror.BytesPerSecond, mirror.SetupSeconds))
            {
                MirrorOutcome = "not_switched_faster_primary";
                return null;
            }

            MirrorOutcome = "not_switched_mirror_unavailable";

            // Reuse the pinned GitHub digest. The first request verified the mirror's published
            // digest, and the full file is still hashed against the original after the switch.
            using var reopen = CancellationTokenSource.CreateLinkedTokenSource(cancellation);
            reopen.CancelAfter(ProbeTimeout);
            var installer = await OpenAsync(UpdateSource.GitCode, cancellation, reopen.Token).ConfigureAwait(false);
            received = ReceivedBytes;
            if (userCancellation.IsCancellationRequested || cancellation.IsCancellationRequested || received >= total)
            {
                MirrorOutcome = "not_switched_primary_ended";
            }
            else if (installer.ContentLength == total)
            {
                primaryRate = Math.Max(primaryRate, Rate(received - primaryBytes, decisionStart, minimumSeconds: 1));
                if (MirrorFinishesSooner(total, received, primaryRate, mirror.BytesPerSecond, setupSeconds: 0))
                {
                    // StorePrimaryAsync changes the outcome to "switched" if GitHub is still reading.
                    MirrorOutcome = "not_switched_primary_ended";
                    return installer;
                }
                MirrorOutcome = "not_switched_faster_primary";
            }
            installer.Dispose();
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            // GitHub completed, or the download was cancelled or timed out.
            if (MirrorOutcome == "not_switched_mirror_unavailable") MirrorOutcome = "not_switched_primary_ended";
        }
        catch (UpdateDownloadFailedException)
        {
            // An optional probe or re-open failure leaves the primary download in flight.
        }
        return null;
    }

    private async Task<double> WaitForSlowPrimaryAsync(CancellationToken cancellation)
    {
        var samples = new Queue<(long Time, long Bytes)>();
        var interval = _limits.SlowWindow / 15;
        while (true)
        {
            cancellation.ThrowIfCancellationRequested();
            var now = Stopwatch.GetTimestamp();
            var bytes = ReceivedBytes;
            while (samples.TryPeek(out var oldest))
            {
                var elapsed = Stopwatch.GetElapsedTime(oldest.Time, now);
                if (elapsed < _limits.SlowWindow) break;
                samples.Dequeue();
                var rate = (bytes - oldest.Bytes) / elapsed.TotalSeconds;
                if (rate < SlowBytesPerSecond) return rate;
            }
            samples.Enqueue((now, bytes));
            await Task.Delay(interval, cancellation).ConfigureAwait(false);
        }
    }

    private async Task<MirrorSample?> ProbeMirrorAsync(
        string expected, long total, CancellationToken cancellation, CancellationToken userCancellation)
    {
        var start = Stopwatch.GetTimestamp();
        using var budget = CancellationTokenSource.CreateLinkedTokenSource(cancellation);
        budget.CancelAfter(ProbeTimeout);
        if (await ChecksumAsync(UpdateSource.GitCode, cancellation, budget.Token).ConfigureAwait(false) != expected ||
            userCancellation.IsCancellationRequested)
            return null;

        using var installer = await OpenAsync(UpdateSource.GitCode, cancellation, budget.Token).ConfigureAwait(false);
        if (installer.ContentLength != total) return null;

        var sampleStart = Stopwatch.GetTimestamp();
        var setupSeconds = Stopwatch.GetElapsedTime(start, sampleStart).TotalSeconds;
        using var idle = CancellationTokenSource.CreateLinkedTokenSource(budget.Token);
        var take = (int)Math.Min(ProbeBytes, total);
        var buffer = new byte[Math.Min(BufferBytes, take)];
        var received = 0;
        while (received < take)
        {
            var read = await ReadAsync(installer.Body!, buffer.AsMemory(0, Math.Min(buffer.Length, take - received)),
                cancellation, idle).ConfigureAwait(false);
            if (read == 0) return null;
            received += read;
        }

        return budget.IsCancellationRequested ? null : new MirrorSample(Rate(received, sampleStart), setupSeconds);
    }

    private readonly record struct MirrorSample(double BytesPerSecond, double SetupSeconds);

    private static double Rate(long bytes, long start, double minimumSeconds = 0.001) =>
        bytes / Math.Max(Stopwatch.GetElapsedTime(start).TotalSeconds, minimumSeconds);

    internal static bool MirrorFinishesSooner(
        long total, long received, double primaryRate, double mirrorRate, double setupSeconds)
    {
        // Compare durations without dividing by a possibly stalled primary's rate.
        var remaining = total - received;
        return remaining > 0 && mirrorRate > primaryRate &&
            (setupSeconds + total / mirrorRate) * primaryRate < remaining;
    }

    /// <summary>
    /// What a request outcome comes to for the download. A refusal of the checksum that means "there is no usable
    /// checksum" - not there, too large, not a checksum, or an answer that broke off - is CHECKSUM_UNAVAILABLE; every
    /// other outcome keeps its name. A broken-off checksum is not TRANSPORT_FAILED, whose sentence speaks of a broken
    /// download: without a checksum no installer is asked for at all (audit 2026-11-03, F-2).
    /// </summary>
    /// <param name="outcome">The client's outcome; never OK or CANCELLED by the caller.</param>
    /// <param name="checksum">True for the checksum request.</param>
    internal static UpdateDownloadFailure Map(UpdateCheckOutcome outcome, bool checksum) => outcome switch
    {
        UpdateCheckOutcome.NotFound or UpdateCheckOutcome.TooLarge or UpdateCheckOutcome.Malformed or
            UpdateCheckOutcome.TransportFailed when checksum =>
            UpdateDownloadFailure.ChecksumUnavailable,
        UpdateCheckOutcome.NotFound => UpdateDownloadFailure.NotFound,
        UpdateCheckOutcome.RateLimited => UpdateDownloadFailure.RateLimited,
        UpdateCheckOutcome.HttpStatus => UpdateDownloadFailure.HttpStatus,
        UpdateCheckOutcome.RedirectRefused => UpdateDownloadFailure.RedirectRefused,
        UpdateCheckOutcome.HostRefused => UpdateDownloadFailure.HostRefused,
        UpdateCheckOutcome.TooLarge => UpdateDownloadFailure.TooLarge,
        UpdateCheckOutcome.Timeout or UpdateCheckOutcome.Cancelled => UpdateDownloadFailure.Timeout,
        UpdateCheckOutcome.DnsOrConnect => UpdateDownloadFailure.DnsOrConnect,
        UpdateCheckOutcome.TlsFailed => UpdateDownloadFailure.TlsFailed,
        UpdateCheckOutcome.Disabled => UpdateDownloadFailure.Disabled,
        _ => UpdateDownloadFailure.TransportFailed,
    };

    private async Task<string> ChecksumAsync(UpdateSource source, CancellationToken cancellation, CancellationToken overall)
    {
        var result = await _client.FetchChecksumAsync(_version, source, overall).ConfigureAwait(false);
        return result.Outcome == UpdateCheckOutcome.Ok
            ? result.Sha256!
            : throw Refused(result.Outcome, result.Detail, checksum: true, cancellation);
    }

    private async Task<UpdateInstallerResponse> OpenAsync(UpdateSource source, CancellationToken cancellation, CancellationToken idle)
    {
        // CancelAsync 可能尚未把取消传到关联的超时令牌。发起安装包请求前直接检查调用方令牌。
        cancellation.ThrowIfCancellationRequested();
        var installer = await _client.OpenInstallerAsync(_version, _limits.MaxBytes, source, idle).ConfigureAwait(false);
        if (installer.Result.Outcome == UpdateCheckOutcome.Ok)
        {
            return installer;
        }

        installer.Dispose();
        throw Refused(installer.Result.Outcome, installer.Result.Detail, checksum: false, cancellation);
    }

    // A request the client gave up on because its token was cancelled is the user's cancel when they asked for it,
    // and the idle or overall limit otherwise.
    private static Exception Refused(
        UpdateCheckOutcome outcome, string? detail, bool checksum, CancellationToken cancellation) =>
        outcome == UpdateCheckOutcome.Cancelled && cancellation.IsCancellationRequested
            ? new OperationCanceledException(cancellation)
            : new UpdateDownloadFailedException(Map(outcome, checksum), detail);

    private async Task<UpdateDownloadSnapshot> StoreAsync(
        Stream body,
        string published,
        CancellationToken cancellation,
        CancellationToken overall,
        CancellationTokenSource idle)
    {
        var promoted = false;
        var kept = false;
        try
        {
            string written;
            await using (var part = OnDisk(() => _files.CreatePart(_version)))
            {
                written = await CopyAsync(body, part, cancellation, overall, idle).ConfigureAwait(false);
                _publish(UpdateDownloadSnapshot.Verifying(_version, ReceivedBytes, _total));
                await part.FlushAsync(overall).ConfigureAwait(false);
                part.Flush(flushToDisk: true);
            }

            if (!string.Equals(written, published, StringComparison.Ordinal))
            {
                throw new UpdateDownloadFailedException(UpdateDownloadFailure.ChecksumMismatch);
            }

            var path = _files.Promote(_version);
            promoted = true;

            // Between the close above and the rename another process could have changed the file, so what READY
            // reports is the file now under its final name, hashed while nothing else may write to it. One that
            // cannot be held that way - someone still has it open for writing - is not kept either.
            var actual = await _files.HashInstallerAsync(_version, overall).ConfigureAwait(false);
            if (actual is null)
            {
                throw new UpdateDownloadFailedException(UpdateDownloadFailure.DiskFailed, "KEPT_FILE_UNREADABLE");
            }

            if (!string.Equals(actual, published, StringComparison.Ordinal))
            {
                throw new UpdateDownloadFailedException(UpdateDownloadFailure.ChecksumMismatch, "KEPT_FILE_CHANGED");
            }

            kept = true;
            return UpdateDownloadSnapshot.Ready(_version, ReceivedBytes, _total, path, actual);
        }
        catch (OperationCanceledException) when (!cancellation.IsCancellationRequested)
        {
            // The overall limit ran out while a block was being written.
            throw new UpdateDownloadFailedException(UpdateDownloadFailure.Timeout);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            // Read failures were turned into outcomes in ReadAsync, so whatever is left here is the disk's.
            throw new UpdateDownloadFailedException(UpdateDownloadFailure.DiskFailed, inner: ex);
        }
        finally
        {
            if (!kept)
            {
                UpdateDownloadFiles.TryDelete(_files.PartPath(_version));
                if (promoted)
                {
                    UpdateDownloadFiles.TryDelete(_files.InstallerPath(_version));
                }
            }
        }
    }

    private async Task<string> CopyAsync(
        Stream body, FileStream part, CancellationToken cancellation, CancellationToken overall, CancellationTokenSource idle)
    {
        using var hash = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        var buffer = new byte[BufferBytes];
        while (await ReadAsync(body, buffer, cancellation, idle).ConfigureAwait(false) is var read and > 0)
        {
            if (ReceivedBytes + read > _limits.MaxBytes)
            {
                throw new UpdateDownloadFailedException(UpdateDownloadFailure.TooLarge);
            }

            hash.AppendData(buffer, 0, read);
            await part.WriteAsync(buffer.AsMemory(0, read), overall).ConfigureAwait(false);
            Interlocked.Add(ref _receivedBytes, read);
            _publish(UpdateDownloadSnapshot.Downloading(_version, ReceivedBytes, _total));
        }

        if (_total is { } declared && declared != ReceivedBytes)
        {
            // The connection ended before the length it announced: not the file that was published.
            throw new UpdateDownloadFailedException(UpdateDownloadFailure.TransportFailed, "TRUNCATED");
        }

        return Convert.ToHexString(hash.GetHashAndReset()).ToLowerInvariant();
    }

    /// <summary>
    /// One read under the idle limit, armed for the read alone: the time spent writing the block to disk is not time
    /// spent waiting for the network.
    /// </summary>
    private async Task<int> ReadAsync(
        Stream body, Memory<byte> buffer, CancellationToken cancellation, CancellationTokenSource idle)
    {
        if (_client.IsDisabledNow) throw new UpdateDownloadFailedException(UpdateDownloadFailure.Disabled);
        idle.CancelAfter(_limits.IdleTimeout);
        try
        {
            var read = await body.ReadAsync(buffer, idle.Token).ConfigureAwait(false);
            idle.CancelAfter(Timeout.InfiniteTimeSpan);
            return read;
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            throw;
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            var described = UpdateCheckClient.Describe(ex, CancellationToken.None);
            throw new UpdateDownloadFailedException(
                Map(described.Outcome, checksum: false), described.Detail ?? ex.GetType().Name);
        }
    }

    private static T OnDisk<T>(Func<T> action)
    {
        try
        {
            return action();
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            throw new UpdateDownloadFailedException(UpdateDownloadFailure.DiskFailed, inner: ex);
        }
    }

    private static void OnDisk(Action action) => OnDisk(() =>
    {
        action();
        return true;
    });
}
