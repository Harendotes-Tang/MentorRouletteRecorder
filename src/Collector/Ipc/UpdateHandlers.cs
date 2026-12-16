using System.Text.Json.Nodes;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Update;

namespace MentorRecorder.Collector.Ipc;

/// <summary>
/// The update requests a user can make by hand (docs/privacy-boundary.md §8.4):
/// <list type="bullet">
/// <item>立即检查更新 (<c>CheckUpdateNow</c>), answered off the connection's read loop, because it waits on the same
/// single <c>GET</c> the daily check sends; the setting and the kill switch are honoured exactly as for that check.</item>
/// <item>下载并安装 (<c>StartUpdateDownload</c>) and its 取消 (<c>CancelUpdateDownload</c>), answered at once on the
/// read loop: the download runs on its own background task and is followed through <c>GetStatus</c>.</item>
/// </list>
/// Every answer carries the cached status the next <c>GetStatus</c> would report too, the download included.
/// </summary>
public static class UpdateHandlers
{
    /// <summary>Handles <c>CheckUpdateNow</c>.</summary>
    /// <param name="host">Collector host.</param>
    /// <param name="reader">Request payload; must be empty.</param>
    /// <param name="cancellationToken">The connection's token.</param>
    public static async Task<JsonObject> CheckNowAsync(CollectorHost host, PayloadReader reader, CancellationToken cancellationToken)
    {
        ArgumentNullException.ThrowIfNull(host);
        ArgumentNullException.ThrowIfNull(reader);
        reader.RequireEmpty();
        // Joins or claims the check on the read loop, in receive order; the status it answers with reads the database,
        // so it is read off the loop even when the check ended at once - refused, or switched off (review 2026-12-16 M4).
        var outcome = await host.Updates.CheckNowIfAllowedAsync(cancellationToken)
            .ConfigureAwait(ConfigureAwaitOptions.ForceYielding);
        var update = host.Updates.Snapshot();
        return CheckNowResponse(outcome, update, host.UpdateDownloads.WithdrawUnlessCurrent(update));
    }

    /// <summary>The <c>CheckUpdateNow</c> response: the outcome token and the status as it now stands.</summary>
    /// <param name="outcome">What the request came to.</param>
    /// <param name="snapshot">The update check after it.</param>
    /// <param name="download">The download as it stands.</param>
    public static JsonObject CheckNowResponse(
        UpdateCheckRequestOutcome outcome, UpdateCheckSnapshot snapshot, UpdateDownloadSnapshot download)
    {
        ArgumentNullException.ThrowIfNull(snapshot);
        return new JsonObject
        {
            ["outcome"] = EnumWire<UpdateCheckRequestOutcome>.Format(outcome),
            ["update"] = UpdateWire.Status(snapshot, download),
        };
    }

    /// <summary>
    /// Handles <c>StartUpdateDownload</c>: starts the download of <c>latest_version</c>, or says why there is nothing
    /// to start, and answers with the status as it now stands. Never waits for the download.
    /// </summary>
    /// <param name="host">Collector host.</param>
    /// <param name="reader">Optional reinstall flag and the stable version confirmed on the desktop.</param>
    public static JsonObject StartDownload(CollectorHost host, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(host);
        ArgumentNullException.ThrowIfNull(reader);
        reader.RejectUnknown("reinstall", "expected_version");
        var expected = reader.OptionalString("expected_version", 20);
        if (expected is not null && !UpdateMetadata.IsVersion(expected))
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldOnlyValues("expected_version", "X.Y.Z"), "payload.expected_version");
        host.UpdateDownloads.Start(reader.Bool("reinstall") ?? false, expected);
        return Response(host);
    }

    /// <summary>Handles <c>CancelUpdateDownload</c>: stops a running download; changes nothing otherwise.</summary>
    /// <param name="host">Collector host.</param>
    /// <param name="reader">Request payload; must be empty.</param>
    public static JsonObject CancelDownload(CollectorHost host, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(host);
        ArgumentNullException.ThrowIfNull(reader);
        reader.RequireEmpty();
        host.UpdateDownloads.Cancel();
        return Response(host);
    }

    /// <summary>Resolves an installer download's pending mirror offer without waiting on the network.</summary>
    /// <param name="host">Collector host.</param>
    /// <param name="reader">Attempt-scoped offer UUID and whether to choose GitCode.</param>
    public static JsonObject ResolveMirrorOffer(CollectorHost host, PayloadReader reader)
    {
        reader.RejectUnknown("offer_id", "use_gitcode");
        var offerId = reader.RequiredUuid("offer_id");
        var useGitCode = reader.Bool("use_gitcode") ??
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldMissing("use_gitcode"), "payload.use_gitcode");
        host.UpdateDownloads.ResolveMirrorOffer(offerId, useGitCode);
        return Response(host);
    }

    private static JsonObject Response(CollectorHost host)
    {
        var update = host.Updates.Snapshot();
        return new() { ["update"] = UpdateWire.Status(update, host.UpdateDownloads.WithdrawUnlessCurrent(update)) };
    }
}
