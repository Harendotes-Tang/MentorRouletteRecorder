using System.Text.Json.Nodes;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Pipeline;
using MentorRecorder.Collector.Protocol.Sharing;

namespace MentorRecorder.Collector.Ipc;

/// <summary>
/// The five shared-calibration requests: the share code of the local calibration in force (or of another player's
/// calibration this machine proved),
/// 立即检查, 导入校准码, accepting queue inference once, and 不用共享的，我自己校准. Normal answers are
/// outcome tokens. A refusal that could not be saved fails the request and can be retried. The renderers are
/// public so the contract tests can hold every success shape against the schema.
/// </summary>
public static class SharedCalibrationHandlers
{
    /// <summary>Longest <c>code</c> a request may carry at all; a longer one is a malformed request, not a malformed code.</summary>
    public const int MaxCodeRequestLength = 65536;

    /// <summary>Handles <c>GetCalibrationShareCode</c>.</summary>
    /// <param name="host">Collector host.</param>
    /// <param name="reader">Request payload.</param>
    public static JsonObject GetShareCode(CollectorHost host, PayloadReader reader)
    {
        var result = EmptyRequest(host, reader).GetCalibrationShareCode();
        if (result.ShareCode is { } code)
        {
            return ShareCodeResponse(code);
        }

        throw new CollectorException(
            ErrorCodes.ShareCodeUnavailable,
            result.Text ?? CollectorTexts.SharingShareCodeUnavailable(),
            new Dictionary<string, object?>
            {
                ["reason"] = EnumWire<SharedShareCodeRefusal>.Format(result.Refusal ?? SharedShareCodeRefusal.NotShareable),
            });
    }

    /// <summary>Handles <c>CheckSharedCalibration</c>.</summary>
    /// <param name="host">Collector host.</param>
    /// <param name="reader">Request payload.</param>
    public static JsonObject Check(CollectorHost host, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(host);
        ArgumentNullException.ThrowIfNull(reader);
        if (reader.IsEmpty) return CheckResponse(RequirePipeline(host).CheckSharedCalibration());

        reader.RejectUnknown("reset_unreadable", "region", "game_build", "state_recovery_token");
        if (reader.Bool("reset_unreadable") != true)
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldOnlyValues("reset_unreadable", "true"), "payload.reset_unreadable");
        var region = reader.RequiredEnum<Region>("region");
        var build = reader.RequiredString("game_build", 128);
        var token = reader.RequiredString("state_recovery_token", 64);
        if (region == Region.Unknown || !SharedCalibrationIndex.IsBuild(build) || !SharedCalibrationIndex.IsSha256(token))
            throw CollectorException.BadRequest(CollectorTexts.SharingCheckResetFailed(), "payload");
        return CheckResponse(RequirePipeline(host).RecoverSharedState(region, build, token));
    }

    /// <summary>Handles <c>ImportCalibrationCode</c>. The length is checked before anything decodes the text.</summary>
    /// <param name="host">Collector host.</param>
    /// <param name="reader">Request payload.</param>
    public static JsonObject Import(CollectorHost host, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(host);
        ArgumentNullException.ThrowIfNull(reader);
        reader.RejectUnknown("code");
        var code = reader.String("code", MaxCodeRequestLength)
            ?? throw CollectorException.BadRequest(CollectorTexts.IpcFieldMissing("code"), "payload.code");
        var pipeline = RequirePipeline(host);
        var result = code.AsSpan().Trim().Length > ShareCode.MaxCodeLength
            ? new SharedImportResult(
                SharedImportOutcome.Malformed,
                ShareCodeRejection.TooLong,
                CollectorTexts.SharingImportCodeTooLong(ShareCode.MaxCodeLength))
            : pipeline.ImportCalibrationCode(code);
        return ImportResponse(result);
    }

    /// <summary>Handles <c>AcceptSharedQueueInference</c>.</summary>
    /// <param name="host">Collector host.</param>
    /// <param name="reader">Request payload.</param>
    public static JsonObject AcceptQueueInference(CollectorHost host, PayloadReader reader) =>
        OutcomeResponse(EnumWire<SharedConsentOutcome>.Format(EmptyRequest(host, reader).AcceptSharedQueueInference()));

    /// <summary>
    /// Handles <c>RejectSharedCalibration</c>. Refused, under the pipeline's gate, while a run is under way and the shared
    /// calibration it would withdraw is the one recording it (audit 2026-10-20, K2-2; re-review RV2-3); dropping codes that
    /// are still being checked cuts nothing and goes ahead.
    /// </summary>
    /// <param name="host">Collector host.</param>
    /// <param name="reader">Request payload.</param>
    public static JsonObject Reject(CollectorHost host, PayloadReader reader) =>
        RejectResponse(EmptyRequest(host, reader).RejectSharedCalibration(refuseWhileARunIsUnderWay: true));

    /// <summary>The <c>GetCalibrationShareCode</c> response.</summary>
    /// <param name="code">The share code.</param>
    public static JsonObject ShareCodeResponse(SharedShareCode code)
    {
        ArgumentNullException.ThrowIfNull(code);
        return new JsonObject
        {
            ["code"] = code.Code,
            ["code_sha256"] = code.CodeSha256,
            ["issue_url"] = code.IssueUrl,
            ["code_in_url"] = code.CodeInUrl,
            ["basis"] = EnumWire<SharedShareBasis>.Format(code.Basis),
        };
    }

    /// <summary>The <c>ImportCalibrationCode</c> response.</summary>
    /// <param name="result">What importing came to.</param>
    public static JsonObject ImportResponse(SharedImportResult result)
    {
        ArgumentNullException.ThrowIfNull(result);
        return new JsonObject
        {
            ["outcome"] = EnumWire<SharedImportOutcome>.Format(result.Outcome),
            ["reason"] = result.Reason,
            ["message"] = result.Message,
            ["message_ref"] = result.Text.ToJson(),
            ["code_sha256"] = result.CodeSha256,
            ["provenance"] = result.Provenance is { } provenance ? EnumWire<SharedCandidateProvenance>.Format(provenance) : null,
        };
    }

    /// <summary>The <c>RejectSharedCalibration</c> response.</summary>
    /// <param name="result">What the refusal did.</param>
    public static JsonObject RejectResponse(SharedRejectResult result)
    {
        ArgumentNullException.ThrowIfNull(result);
        return new JsonObject
        {
            ["withdrawn_profile_id"] = result.WithdrawnProfileId,
            ["dropped_candidates"] = result.DroppedCandidates,
        };
    }

    /// <summary>The <c>CheckSharedCalibration</c> and <c>AcceptSharedQueueInference</c> responses.</summary>
    /// <param name="token">Outcome token.</param>
    public static JsonObject OutcomeResponse(string token) => new() { ["outcome"] = token };

    /// <summary>
    /// The <c>CheckSharedCalibration</c> response: the outcome token and, only when the answer carries one, the sentence
    /// the Desktop shows in place of its own for that outcome (<c>message</c> and <c>message_ref</c>; re-review RV5-5).
    /// </summary>
    /// <param name="answer">What 立即检查 came to.</param>
    public static JsonObject CheckResponse(SharedCheckAnswer answer)
    {
        ArgumentNullException.ThrowIfNull(answer);
        var response = OutcomeResponse(EnumWire<SharedCheckOutcome>.Format(answer.Outcome));
        if (answer.Text is { } text)
        {
            response["message"] = text.Chinese;
            response["message_ref"] = text.ToJson();
        }

        return response;
    }

    private static LiveProtocolPipeline EmptyRequest(CollectorHost host, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(host);
        ArgumentNullException.ThrowIfNull(reader);
        reader.RequireEmpty();
        return RequirePipeline(host);
    }

    private static LiveProtocolPipeline RequirePipeline(CollectorHost host) =>
        host.LiveProtocol ?? throw new CollectorException(ErrorCodes.CalibrationNotReady, CollectorTexts.CalibrationPipelineNotReady());
}
