using System.Security.Cryptography;

namespace MentorRecorder.Collector.Update;

/// <summary>
/// Bounded release body reader shared by installer and OCR downloads. The caller owns both
/// streams and the idle timer. Time spent writing to disk does not count as network inactivity.
/// </summary>
internal sealed class UpdateAssetReader(
    UpdateCheckClient client, UpdateDownloadLimits limits, CancellationToken cancellation, CancellationTokenSource idle)
{
    internal const int BufferBytes = 81920;

    internal async Task CopyAsync(Stream body, FileStream part, long? total, Action<long> progress,
        CancellationToken overall, IncrementalHash? hash = null)
    {
        var buffer = new byte[BufferBytes];
        long received = 0;
        while (await ReadAsync(body, buffer).ConfigureAwait(false) is var read and > 0)
        {
            if (received + read > limits.MaxBytes)
                throw new UpdateDownloadFailedException(UpdateDownloadFailure.TooLarge);

            hash?.AppendData(buffer, 0, read);
            await part.WriteAsync(buffer.AsMemory(0, read), overall).ConfigureAwait(false);
            received += read;
            progress(received);
        }

        if (total is { } declared && declared != received)
            throw new UpdateDownloadFailedException(UpdateDownloadFailure.TransportFailed, "TRUNCATED");
    }

    internal async Task<int> ReadAsync(Stream body, Memory<byte> buffer)
    {
        if (client.IsDisabledNow) throw new UpdateDownloadFailedException(UpdateDownloadFailure.Disabled);
        idle.CancelAfter(limits.IdleTimeout);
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
                UpdateDownloadTransfer.Map(described.Outcome, checksum: false), described.Detail ?? ex.GetType().Name);
        }
    }
}
