using System.Text.Json.Nodes;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Mutations;
using MentorRecorder.Collector.Domain.Queries;
using MentorRecorder.Collector.Ipc;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Payload validation: the guard that keeps a malformed or over-large request from ever
/// reaching storage.
/// </summary>
public sealed class PayloadValidationTests
{
    private static PayloadReader Reader(string json) =>
        new(JsonNode.Parse(json)!.AsObject());

    [Fact]
    public void PageSize_AboveTwoHundred_IsRefused()
    {
        var error = Assert.Throws<CollectorException>(() =>
            RequestParsers.Paging(Reader("{\"page\":1,\"page_size\":201}")));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
        Assert.Equal("payload.page_size", error.Field);
    }

    [Fact]
    public void PageSize_AtTheCap_IsAccepted() =>
        Assert.Equal(200, RequestParsers.Paging(Reader("{\"page_size\":200}")).PageSize);

    [Fact]
    public void Paging_DefaultsToPageOneAndFifty()
    {
        var paging = RequestParsers.Paging(Reader("{}"));

        Assert.Equal(1, paging.Page);
        Assert.Equal(Paging.DefaultPageSize, paging.PageSize);
    }

    [Fact]
    public void Page_BelowOne_IsRefused()
    {
        var error = Assert.Throws<CollectorException>(() =>
            RequestParsers.Paging(Reader("{\"page\":0}")));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
    }

    [Fact]
    public void UnknownProperty_IsRefusedRatherThanIgnored()
    {
        var error = Assert.Throws<CollectorException>(() =>
            Reader("{\"page\":1,\"surprise\":true}").RejectUnknown("page"));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
        Assert.Equal("payload.surprise", error.Field);
    }

    /// <summary>
    /// An array field caps how many elements it takes; it must cap how long each one is too,
    /// or sixteen elements of a megabyte each are a legal request (review finding L4).
    /// </summary>
    [Fact]
    public void AnArrayElementLongerThanTheCapIsRefused()
    {
        var payload = new JsonObject
        {
            ["event_types"] = new JsonArray(new string('x', 200)),
        };

        var error = Assert.Throws<CollectorException>(
            () => new PayloadReader(payload).StringArray("event_types", 16, maxLength: 64));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
        Assert.Equal("payload.event_types", error.Field);
    }

    [Fact]
    public void AnArrayElementInsideTheCapIsAccepted()
    {
        var payload = new JsonObject { ["event_types"] = new JsonArray("RunStarted", "Heartbeat") };

        var values = new PayloadReader(payload).StringArray("event_types", 16, maxLength: 64);

        Assert.Equal(new[] { "RunStarted", "Heartbeat" }, values);
    }

    [Fact]
    public void WrongJsonType_IsRefusedRatherThanCoerced()
    {
        var error = Assert.Throws<CollectorException>(() => Reader("{\"page\":\"1\"}").Int("page"));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
    }

    [Theory]
    [InlineData("2026-09-04T11:22:33Z")]
    [InlineData("2026-09-04 11:22:33.456Z")]
    [InlineData("2026-09-04T11:22:33.456+08:00")]
    [InlineData("not a timestamp")]
    public void NonUtcTimestamps_AreRefused(string value)
    {
        var error = Assert.Throws<CollectorException>(() =>
            Reader($"{{\"at\":\"{value}\"}}").Timestamp("at"));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
    }

    [Fact]
    public void UtcTimestampWithMilliseconds_IsAccepted() =>
        Assert.Equal(
            new DateTimeOffset(2026, 9, 4, 11, 22, 33, 456, TimeSpan.Zero),
            Reader("{\"at\":\"2026-09-04T11:22:33.456Z\"}").Timestamp("at"));

    [Fact]
    public void UnknownEnumToken_IsRefused()
    {
        var error = Assert.Throws<CollectorException>(() =>
            Reader("{\"result\":\"ALMOST_COMPLETED\"}").Enum<RunResult>("result"));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
    }

    [Fact]
    public void Filter_ReadsEveryDeclaredField()
    {
        var filter = RequestParsers.Filter(Reader(
            "{\"from_utc\":\"2026-09-01T00:00:00.000Z\",\"to_utc\":\"2026-09-30T00:00:00.000Z\"," +
            "\"date_field\":\"ended_at_utc\",\"content_id\":[900001,900002],\"job_id\":[19]," +
            "\"duty_category\":[\"迷宫挑战\"],\"result\":[\"COMPLETED\"],\"source\":[\"MANUAL\"]," +
            "\"corrected_only\":true,\"include_deleted\":true,\"text\":\"样例\"}"))!;

        Assert.Equal(RunDateField.EndedAtUtc, filter.DateField);
        Assert.Equal(new[] { 900001, 900002 }, filter.ContentIds);
        Assert.Equal(new[] { 19 }, filter.JobIds);
        Assert.Equal(new[] { RunResult.Completed }, filter.Results);
        Assert.Equal(new[] { RunSource.Manual }, filter.Sources);
        Assert.True(filter.CorrectedOnly);
        Assert.True(filter.IncludeDeleted);
        Assert.Equal("样例", filter.Text);
    }

    [Fact]
    public void Filter_WithReversedRange_IsRefused()
    {
        var error = Assert.Throws<CollectorException>(() => RequestParsers.Filter(Reader(
            "{\"from_utc\":\"2026-09-30T00:00:00.000Z\",\"to_utc\":\"2026-09-01T00:00:00.000Z\"}")));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
    }

    [Fact]
    public void Filter_WithTooManyContentIds_IsRefused()
    {
        var ids = string.Join(',', Enumerable.Range(1, 501));

        var error = Assert.Throws<CollectorException>(() =>
            RequestParsers.Filter(Reader($"{{\"content_id\":[{ids}]}}")));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
    }

    [Fact]
    public void Sort_WithAnUndeclaredField_IsRefused()
    {
        var error = Assert.Throws<CollectorException>(() =>
            RequestParsers.Sort(Reader("{\"field\":\"run_id\"}")));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
    }

    [Fact]
    public void Changes_RecordExplicitNullsAsSpecified()
    {
        var changes = RequestParsers.Changes(Reader("{\"content_id\":null,\"duty_name\":\"甲\"}"));

        Assert.True(changes.Has(RunFields.ContentId));
        Assert.Null(changes.ContentId);
        Assert.True(changes.Has(RunFields.DutyName));
        Assert.False(changes.Has(RunFields.JobId));
    }

    [Fact]
    public void Changes_WithAnUncorrectableField_AreRefused()
    {
        var error = Assert.Throws<CollectorException>(() =>
            RequestParsers.Changes(Reader("{\"source\":\"MANUAL\"}")));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
    }

    /// <summary>
    /// Audit 2026-10-20, G-4: result, contributes_to_goal and pending_review cannot be cleared - the contract does not
    /// allow null for them - so an explicit null is refused rather than read as "specified", which for result would
    /// acknowledge a 待复核 record without changing anything.
    /// </summary>
    [Theory]
    [InlineData("result", "payload.changes.result")]
    [InlineData("contributes_to_goal", "payload.changes.contributes_to_goal")]
    [InlineData("pending_review", "changes.pending_review")]
    public void Changes_WithAnExplicitNullForANonNullableField_AreRefused(string name, string field)
    {
        var error = Assert.Throws<CollectorException>(() =>
            RequestParsers.Changes(new PayloadReader(new JsonObject { [name] = null }, "payload.changes")));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
        Assert.Equal(field, error.Field);
    }

    [Fact]
    public void Changes_WithANegativeDuration_AreRefusedWithTheDurationCode()
    {
        var error = Assert.Throws<CollectorException>(() =>
            RequestParsers.Changes(Reader("{\"duration_ms\":-5}")));

        Assert.Equal(ErrorCodes.NegativeDuration, error.Code);
    }

    [Fact]
    public void CreateManualRun_WithoutAReason_IsRefusedBeforeStorage()
    {
        var error = Assert.Throws<CollectorException>(() => RequestParsers.CreateManualRun(
            Guid.NewGuid().ToString("D"), Reader("{\"result\":\"COMPLETED\"}")));

        Assert.Equal(ErrorCodes.ReasonRequired, error.Code);
    }

    [Fact]
    public void CorrectRun_WithANonUuidRunId_IsRefused()
    {
        var error = Assert.Throws<CollectorException>(() => RequestParsers.CorrectRun(
            Guid.NewGuid().ToString("D"),
            Reader("{\"run_id\":\"abc\",\"expected_revision\":1,\"reason\":\"x\",\"changes\":{}}")));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
    }

    /// <summary>
    /// Review 2026-12-14, maintainability D: every UUID field reads by one rule. <c>Guid.TryParseExact</c> alone also
    /// took a signed or <c>0x</c>-prefixed group, which only the mirror offer refused until now.
    /// </summary>
    [Theory]
    [InlineData("+0000001-0000-0000-0000-000000000000", false)]
    [InlineData("0x000001-0000-0000-0000-000000000000", false)]
    [InlineData("00000000-0000-4000-8000-00000000000A", true)]
    [InlineData("00000000-0000-4000-8000-00000000000a", true)]
    public void EveryUuidFieldTakesOnlyTheCanonicalForm(string id, bool accepted)
    {
        Assert.Equal(accepted, WireUuid.IsValid(id));
        var read = Record.Exception(() => Reader("{\"run_id\":\"" + id + "\"}").RequiredUuid("run_id"));
        Assert.Equal(accepted, read is null);
    }

    [Fact]
    public void UpdateBaseline_WithAGoalBelowOne_IsRefused()
    {
        var error = Assert.Throws<CollectorException>(() => RequestParsers.UpdateBaseline(
            Guid.NewGuid().ToString("D"),
            Reader("{\"goal_count\":0,\"baseline_completed_count\":1," +
                "\"baseline_effective_at\":\"2026-01-01T00:00:00.000Z\",\"reason\":\"x\"}")));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
    }

    [Fact]
    public void EmptyOnlyMessages_RejectAnyArgument()
    {
        var error = Assert.Throws<CollectorException>(() => Reader("{\"x\":1}").RequireEmpty());

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
    }

    [Fact]
    public void StatsSort_RejectsAnUndeclaredColumn()
    {
        var error = Assert.Throws<CollectorException>(() =>
            StatsSorting.Read(Reader("{\"field\":\"; DROP TABLE mentor_runs\"}")));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
    }

    [Fact]
    public void StatsSort_DefaultsToMostAttemptsFirst()
    {
        var sort = StatsSorting.Read(null);

        Assert.Equal("attempt_count", sort.Field);
        Assert.Equal(SortDirection.Desc, sort.Direction);
    }

    private const string DesktopState =
        "{\"graphics_api\":\"DIRECT3D11\",\"gpu_vendor\":\"NVIDIA\",\"animations\":true," +
        "\"floating_window\":{\"visible\":true,\"form\":\"MINI\",\"locked\":false}}";

    [Fact]
    public void DiagnosticsReport_ReadsTheDesktopState()
    {
        var request = RequestParsers.DiagnosticsReport(Reader("{\"desktop\":" + DesktopState + "}"));

        Assert.Equal(
            new DesktopReportState(DesktopGraphicsApi.Direct3d11, DesktopGpuVendor.Nvidia, true,
                new FloatingWindowState(true, FloatingWindowForm.Mini, false)),
            request.Desktop);
    }

    [Fact]
    public void DiagnosticsReport_WithoutADesktopState_HasNone() =>
        Assert.Null(RequestParsers.DiagnosticsReport(Reader("{\"overwrite\":true}")).Desktop);

    /// <summary>
    /// The desktop state lands in a report users attach to a public issue (issue #69), so only the
    /// declared tokens and flags are accepted, all of them present: no adapter name, no free text.
    /// </summary>
    /// <param name="name">Field to change; <c>floating_window.</c> names one inside the window object.</param>
    /// <param name="value">JSON to put there, or null to leave the field out.</param>
    /// <param name="field">Field the refusal must name.</param>
    [Theory]
    [InlineData("gpu_name", "\"NVIDIA GeForce RTX 4070\"", "payload.desktop.gpu_name")]
    [InlineData("graphics_api", "\"METAL\"", "payload.desktop.graphics_api")]
    [InlineData("gpu_vendor", "4318", "payload.desktop.gpu_vendor")]
    [InlineData("animations", "\"yes\"", "payload.desktop.animations")]
    [InlineData("animations", null, "payload.desktop.animations")]
    [InlineData("floating_window", null, "payload.desktop.floating_window")]
    [InlineData("floating_window.form", "\"FLOATING\"", "payload.desktop.floating_window.form")]
    [InlineData("floating_window.locked", null, "payload.desktop.floating_window.locked")]
    [InlineData("floating_window.title", "\"x\"", "payload.desktop.floating_window.title")]
    public void DiagnosticsReport_WithAnUndeclaredOrMissingDesktopField_IsRefused(
        string name, string? value, string field)
    {
        var desktop = JsonNode.Parse(DesktopState)!.AsObject();
        var owner = name.StartsWith("floating_window.", StringComparison.Ordinal)
            ? desktop["floating_window"]!.AsObject()
            : desktop;
        var key = name[(name.LastIndexOf('.') + 1)..];
        if (value is null)
            owner.Remove(key);
        else
            owner[key] = JsonNode.Parse(value);

        var error = Assert.Throws<CollectorException>(() =>
            RequestParsers.DiagnosticsReport(new PayloadReader(new JsonObject { ["desktop"] = desktop })));

        Assert.Equal(ErrorCodes.BadRequest, error.Code);
        Assert.Equal(field, error.Field);
    }
}
