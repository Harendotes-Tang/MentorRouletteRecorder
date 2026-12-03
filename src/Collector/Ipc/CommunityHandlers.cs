using System.Text.Json;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Community;

namespace MentorRecorder.Collector.Ipc;

internal static class CommunityHandlers
{
    internal static async Task<JsonObject> HandleAsync(CollectorHost host, IpcRequest request, CancellationToken token)
    {
        try
        {
            var payload = request.Payload;
            var action = CommunityContent.String(payload, "action", 20);
            var result = action switch
            {
                "list" => host.CommunityWorkspace.List(Offset(payload)),
                "browse" => host.CommunityLibrary.Browse(Offset(payload)),
                "refresh" => await host.CommunityLibrary.RefreshAsync(token).ConfigureAwait(false),
                "review_refresh" => host.CommunityGithub.ReviewConfigured
                    ? await host.CommunityLibrary.RefreshAsync(token, force: true).ConfigureAwait(false)
                    : CommunityWorkspace.Result("review_unconfigured"),
                "online" => SetOnline(host, payload),
                "save" or "delete" or "fork" or "install" or "apply" or "import_file" =>
                    host.CommunityWorkspace.Change(action, request.RequestId, payload),
                // A submission names each entry the library would refuse, with its reason, instead of
                // failing as a whole on the first one (audit 2026-12-02, R2b-1/R2b-2).
                "submit" or "prepare_issue" when host.CommunityWorkspace.SubmissionProblems(payload) is { } refused => refused,
                "account" or "sign_in" or "poll" or "cancel" or "sign_out" or "submit" or "issue_status"
                    or "review_info" or "review_dispatch" or "review_run" or "like_state" or "like_set" =>
                    await GithubAsync(host, action, payload, token).ConfigureAwait(false),
                // The block the player pastes into the GitHub Issue form: a submission, or the
                // withdrawal of entries they published.
                "prepare_issue" or "prepare_withdrawal" => new JsonObject
                {
                    ["status"] = "prepared",
                    ["body"] = action == "prepare_issue"
                        ? CommunityGithub.BuildIssueBody(payload)
                        : CommunityGithub.BuildWithdrawalBody(payload),
                },
                "copy" => Copy(payload),
                _ => CommunityWorkspace.Result("invalid_action"),
            };
            result["app_configured"] = host.CommunityGithub.Configured;
            return result;
        }
        catch (FormatException error)
        {
            return CommunityWorkspace.Result(error.Message);
        }
        catch (JsonException)
        {
            return CommunityWorkspace.Result("invalid_json");
        }
    }

    // The diagnostics report states the most recent community request of either kind; the
    // library keeps that record, so a GitHub request is handed to it once it has ended.
    private static async Task<JsonObject> GithubAsync(CollectorHost host, string action, JsonObject payload,
        CancellationToken token)
    {
        try
        {
            return await host.CommunityGithub.RequestAsync(action, payload, token, host.CommunityLibrary).ConfigureAwait(false);
        }
        finally
        {
            host.CommunityLibrary.RecordRequest(host.CommunityGithub.LastRequest);
        }
    }

    private static int Offset(JsonObject payload)
    {
        var offset = payload["offset"] is null ? 0 : CommunityContent.Integer(payload, "offset");
        return offset is >= 0 and <= CommunityContent.MaxEntries ? offset : throw new FormatException("invalid_offset");
    }

    private static JsonObject SetOnline(CollectorHost host, JsonObject payload)
    {
        host.CommunityLibrary.SetOnline(CommunityContent.Boolean(payload, "enabled"));
        return host.CommunityLibrary.Browse();
    }

    private static JsonObject Copy(JsonObject payload)
    {
        var body = CommunityContent.String(payload, "body", 1600, multiline: true);
        var mode = CommunityContent.String(payload, "mode", 8);
        if (string.IsNullOrWhiteSpace(body))
            return CommunityWorkspace.Result("empty_body");
        if (mode is not ("reminder" or "chat" or "macro"))
            return CommunityWorkspace.Result("invalid_mode");
        if (mode != "reminder" && CommunityContent.MacroError(body, mode) is { } error)
            return CommunityWorkspace.Result(error);
        return new JsonObject { ["status"] = "copy_ready", ["body"] = body };
    }
}
