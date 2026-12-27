using System.Text.Json;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Storage;
using MentorRecorder.Collector.Update;

namespace MentorRecorder.Collector.Import;

/// <summary>
/// One component operation per child. Only a local component ZIP (never the
/// screenshot) can be passed to import. Progress and terminal messages are
/// newline-delimited JSON without raw paths on failure or exception text.
/// </summary>
internal static class OcrComponentCli
{
    internal static async Task<int> RunAsync(string[] args)
    {
        if (args is not (["--ocr-component", "probe" or "github" or "gitcode"] or
            ["--ocr-component", "import" or "verify-legacy", _]))
            return Error("arguments", 2);

        var action = args[1];
        var failure = "invalid";
        try
        {
            // Setup calls only this read-only check on its own backup. No
            // user cache, inference or transfer runs under elevated Setup.
            if (action == "verify-legacy")
                return Path.IsPathFullyQualified(args[2]) &&
                       OcrComponentStore.VerifyDirectory(args[2], CancellationToken.None) ? 0 : 3;

            using var stop = new CancellationTokenSource();
            if (Console.IsInputRedirected)
                _ = Task.Run(() => WatchCancellation(stop));
            var token = stop.Token;
            var app = AppContext.BaseDirectory;
            if (WindowsNpcapEnvironment.SplitTokenElevated)
            {
                // Never execute from, or populate, a lower-integrity user's cache.
                if (action == "probe" && OcrComponentStore.VerifyDirectory(Path.Combine(app, "ocr"), token))
                    return Ready(app);
                return Error("elevated");
            }

            var data = DatabasePaths.RootDirectory;
            var store = new OcrComponentStore(app, data);
            if (action == "probe")
            {
                if (store.Probe(token) is { } root)
                    return Ready(root);
                Report(new { state = "missing" });
                return 0;
            }

            if (action == "import")
            {
                if (!Path.IsPathFullyQualified(args[2]))
                    return Error("invalid");
                Report(new { state = "verifying" });
                return Ready(store.Install(args[2], token));
            }

            if (UpdateCheckClient.IsDisabled(Environment.GetEnvironmentVariable(UpdateCheckClient.DisableVariable)))
                return Error("disabled");

            failure = "download";
            var cache = OcrComponentStore.PrepareCache(data);
            using var held = DataRootFile.HoldUnlinked(cache) ?? throw new IOException();
            // Keep the lease through validation. A stopped process leaves at most
            // one bounded partial, reclaimed before the next explicit download.
            using var lease = new FileStream(Path.Combine(cache, ".download.lock"), FileMode.CreateNew,
                FileAccess.Write, FileShare.None, 1, FileOptions.DeleteOnClose);
            var zip = Path.Combine(cache, "component.partial");
            if (DataRootFile.EntryExists(zip) && ((File.GetAttributes(zip) & FileAttributes.ReparsePoint) != 0 ||
                !UpdateDownloadFiles.TryDelete(zip)))
                throw new IOException();
            long last = -1;
            await OcrComponentDownload.DownloadAsync(Program.Version, action == "gitcode", zip,
                (bytes, total) =>
                {
                    // Bound progress traffic independently of the HTTP chunk size.
                    if (last >= 0 && bytes - last < 256 * 1024 && bytes != total)
                        return;
                    last = bytes;
                    Report(new { state = "downloading", bytes, total });
                }, token).ConfigureAwait(false);
            string installed;
            try
            {
                failure = "invalid";
                token.ThrowIfCancellationRequested();
                Report(new { state = "verifying" });
                installed = store.Install(zip, token);
            }
            finally
            {
                UpdateDownloadFiles.TryDelete(zip);
            }
            return Ready(installed);
        }
        catch (OperationCanceledException)
        {
            return Error("cancelled");
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidDataException
            or ArgumentException or NotSupportedException or JsonException or HttpRequestException
            or System.Security.Cryptography.CryptographicException)
        {
            return Error(failure);
        }
    }

    private static void WatchCancellation(CancellationTokenSource stop)
    {
        try
        {
            // A single byte from the owning QProcess requests cancellation.
            // Standalone commands may also start with an already closed stdin.
            if (Console.OpenStandardInput().ReadByte() >= 0 ||
                Environment.GetEnvironmentVariable("MR_OCR_SUPERVISED") == "1")
                stop.Cancel();
        }
        catch (Exception ex) when (ex is IOException or ObjectDisposedException)
        {
            // The process is already settling.
        }
    }

    private static int Ready(string root)
    {
        Report(new { state = "ready", root = Path.GetFullPath(root) });
        return 0;
    }

    private static int Error(string code, int exitCode = 3)
    {
        Report(new { state = "error", code });
        return exitCode;
    }

    private static void Report<T>(T value) => Console.WriteLine(JsonSerializer.Serialize(value));
}
