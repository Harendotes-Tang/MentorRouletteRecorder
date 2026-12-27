using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.Update;

/// <summary>
/// One explicitly selected source and one new temporary file. A successful transfer is still
/// untrusted and must pass the component store's embedded inventory check before use.
/// </summary>
internal static class OcrComponentDownload
{
    internal const long MaxBytes = 160L * 1024 * 1024;

    internal static Task DownloadAsync(
        string version, bool mirror, string destination, Action<long, long> progress, CancellationToken token) =>
        DownloadAsync(version, mirror, destination, progress, token, UpdateCheckClient.CreateDefault(),
            UpdateDownloadLimits.Default with { MaxBytes = MaxBytes });

    internal static async Task DownloadAsync(
        string version, bool mirror, string destination, Action<long, long> progress, CancellationToken token,
        UpdateCheckClient client, UpdateDownloadLimits limits)
    {
        using var overall = CancellationTokenSource.CreateLinkedTokenSource(token);
        overall.CancelAfter(limits.TotalTimeout);
        using var idle = CancellationTokenSource.CreateLinkedTokenSource(overall.Token);
        idle.CancelAfter(limits.IdleTimeout);
        var created = false;
        var complete = false;
        try
        {
            using (var response = await client.OpenOcrComponentAsync(version, mirror, limits.MaxBytes, idle.Token)
                .ConfigureAwait(false))
            {
                token.ThrowIfCancellationRequested();
                if (response.Body is not { } body)
                    throw new IOException("OCR component request refused: " + response.Result.Outcome);

                var total = response.ContentLength ?? 0;
                var reader = new UpdateAssetReader(client, limits, token, idle);
                await using var file = DataRootFile.Open(destination, FileMode.CreateNew, FileAccess.Write, FileShare.None,
                    UpdateAssetReader.BufferBytes, FileOptions.Asynchronous | FileOptions.SequentialScan);
                created = true;
                progress(0, total);
                await reader.CopyAsync(body, file, response.ContentLength, received => progress(received, total), overall.Token)
                    .ConfigureAwait(false);
                if (file.Length == 0) throw new IOException("Empty OCR component archive");
                await file.FlushAsync(overall.Token).ConfigureAwait(false);
            }
            overall.Token.ThrowIfCancellationRequested();
            complete = true;
        }
        catch (UpdateDownloadFailedException ex)
        {
            throw new IOException("OCR component transfer failed: " + ex.Failure, ex);
        }
        catch (OperationCanceledException ex) when (!token.IsCancellationRequested)
        {
            throw new IOException("OCR component transfer timed out", ex);
        }
        finally
        {
            if (created && !complete) UpdateDownloadFiles.TryDelete(destination);
        }
    }
}
