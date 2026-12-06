using System.Text.Json.Nodes;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Ipc;

namespace MentorRecorder.Collector.IntegrationTests;

/// <summary>
/// <c>SetDisplayTimeZone</c> over a real pipe: the zone is put in force and the calendar of days with
/// records follows it, null goes back to the computer's zone, and an id this computer does not know is
/// refused with its catalogue reference while the zone in force stays. The zone is process-wide, so the
/// class runs alone and leaves the computer's zone in force.
/// </summary>
[Collection(DisplayTimeZoneCollection.Name)]
public sealed class DisplayTimeZoneIpcTests
{
    [Fact]
    public async Task CompletionTrendSeparatesTheTwoDisplayedDatesWithinOneUtcDay()
    {
        await using var fixture = ServerFixture.Start(clock: new TrendClock(
            new DateTimeOffset(2026, 12, 6, 4, 0, 0, TimeSpan.Zero)));
        await using var client = await fixture.ConnectAsync();
        await AddCompletion(client, "2026-12-05T09:00:24.000Z", "2026-12-05T09:17:13.000Z");
        await AddCompletion(client, "2026-12-05T17:19:08.000Z", "2026-12-05T17:31:26.000Z");

        var dashboard = ContractSchema.Answered(await client.SendAsync("GetDashboardStats", new JsonObject
        {
            ["trend_time_zone"] = "Asia/Singapore",
        }), "completion trend in the display time zone");
        var trend = dashboard["trend"]!.AsObject();
        var buckets = trend["buckets"]!.AsArray();
        Assert.Equal(30, buckets.Count);
        Assert.Equal("2026-12-05", buckets[^2]!["start_day"]!.GetValue<string>());
        Assert.Equal("2026-12-06", buckets[^1]!["start_day"]!.GetValue<string>());
        Assert.Equal("2026-12-05T16:00:00.000Z", buckets[^1]!["start_utc"]!.GetValue<string>());
        Assert.Equal(new[] { 1, 1 }, buckets.Skip(28).Select(CompletedCount));
        Assert.All(buckets.Take(28), bucket => Assert.Equal(0, CompletedCount(bucket)));

        var legacy = (await client.SendAsync("GetDashboardStats")).Require()["trend"]!["buckets"]!.AsArray();
        Assert.Equal(2, CompletedCount(legacy[^2]));
        Assert.Null(legacy[^2]!["start_day"]);
        var invalid = await client.SendAsync("GetDashboardStats", new JsonObject { ["trend_time_zone"] = "Mars/Olympus_Mons" });
        Assert.Equal(ErrorCodes.BadRequest, invalid.ErrorCode);
        Assert.Equal("trend_time_zone", invalid.Payload["field"]!.GetValue<string>());

        var evidenceDirectory = Environment.GetEnvironmentVariable("MR_TREND_QML_EVIDENCE");
        if (!string.IsNullOrEmpty(evidenceDirectory))
            File.WriteAllText(Path.Combine(evidenceDirectory, "collector-trend.json"), dashboard.ToJsonString());
    }

    [Theory]
    [InlineData("week", "2026-12-06T15:30:00.000Z", "2026-12-06T16:30:00.000Z", "2026-11-30", "2026-12-07")]
    [InlineData("month", "2026-11-30T15:30:00.000Z", "2026-11-30T16:30:00.000Z", "2026-11-01", "2026-12-01")]
    public async Task CompletionTrendUsesLocalWeekAndMonthBoundaries(
        string mode, string previous, string next, string previousDay, string nextDay)
    {
        await using var fixture = ServerFixture.Start(clock: new TrendClock(
            new DateTimeOffset(2026, 12, 7, 4, 0, 0, TimeSpan.Zero)));
        await using var client = await fixture.ConnectAsync();
        await AddCompletion(client, previous, previous.Replace(":30:00", ":45:00", StringComparison.Ordinal));
        await AddCompletion(client, next, next.Replace(":30:00", ":45:00", StringComparison.Ordinal));
        var trend = (await client.SendAsync("GetDashboardStats", new JsonObject
        {
            ["trend_granularity"] = mode, ["trend_time_zone"] = "Asia/Singapore",
        })).Require()["trend"]!;
        var populated = trend["buckets"]!.AsArray().Where(bucket => CompletedCount(bucket) > 0).ToArray();
        Assert.Equal(new[] { previousDay, nextDay }, populated.Select(item => item!["start_day"]!.GetValue<string>()));
        Assert.Equal(new[] { 1, 1 }, populated.Select(CompletedCount));
    }

    private sealed class TrendClock(DateTimeOffset now) : IClock
    {
        public DateTimeOffset UtcNow => now;
        public TimeSpan Elapsed => TimeSpan.Zero;
    }

    private static int CompletedCount(JsonNode? bucket) => bucket!["completed_count"]!.GetValue<int>();

    private static async Task AddCompletion(PipeClient client, string start, string end)
    {
        (await client.SendAsync("CreateManualRun", new JsonObject
        {
            ["result"] = "COMPLETED", ["contributes_to_goal"] = true,
            ["content_id"] = 5, ["job_id"] = 19, ["reason"] = "完成趋势时区验证",
            ["matched_at_utc"] = start, ["entered_at_utc"] = start, ["ended_at_utc"] = end,
        })).Require();
    }

    [Fact]
    public async Task TheCalendarFollowsTheZoneTheDesktopSends()
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();
        try
        {
            (await client.SendAsync("CreateManualRun", new JsonObject
            {
                ["result"] = "COMPLETED", ["contributes_to_goal"] = true,
                ["content_id"] = 5, ["job_id"] = 19, ["reason"] = "显示时区验证",
                ["matched_at_utc"] = "2026-09-15T16:29:00.000Z",
                ["entered_at_utc"] = "2026-09-15T16:30:00.000Z",
                ["ended_at_utc"] = "2026-09-15T16:50:00.000Z",
            })).Require();

            var tokyo = await SetAsync(client, "Asia/Tokyo");
            Assert.Equal("Asia/Tokyo", tokyo["time_zone"]!.GetValue<string>());
            Assert.Equal(540, tokyo["utc_offset_minutes"]!.GetValue<int>());
            Assert.Equal(new[] { "2026-09-16" }, await DaysAsync(client));

            var newYork = await SetAsync(client, "America/New_York");
            Assert.Equal("America/New_York", newYork["time_zone"]!.GetValue<string>());
            Assert.Equal(
                (int)TimeZoneInfo.FindSystemTimeZoneById("America/New_York").GetUtcOffset(DateTimeOffset.UtcNow).TotalMinutes,
                newYork["utc_offset_minutes"]!.GetValue<int>());
            Assert.Equal(new[] { "2026-09-15" }, await DaysAsync(client));

            // Unknown: refused with its reference, and New York stays in force.
            var refused = await client.SendAsync("SetDisplayTimeZone", new JsonObject { ["time_zone"] = "Mars/Olympus_Mons" });
            CollectorTextCatalogue.AssertRefusal(refused, "ipc.request.time_zone_unknown");
            Assert.Equal(ErrorCodes.BadRequest, refused.ErrorCode);
            Assert.Equal("time_zone", refused.Payload["field"]!.GetValue<string>());
            Assert.Equal("America/New_York", DisplayTimeZone.Id);
            Assert.Equal(new[] { "2026-09-15" }, await DaysAsync(client));

            // The field is required and nothing else is accepted.
            Assert.Equal(ErrorCodes.BadRequest, (await client.SendAsync("SetDisplayTimeZone", new JsonObject())).ErrorCode);
            Assert.Equal(ErrorCodes.BadRequest, (await client.SendAsync("SetDisplayTimeZone", new JsonObject
            {
                ["time_zone"] = null, ["persist"] = true,
            })).ErrorCode);

            // null: the computer's zone again.
            var system = await SetAsync(client, null);
            Assert.Null(system["time_zone"]);
            Assert.Equal((int)TimeZoneInfo.Local.GetUtcOffset(DateTimeOffset.UtcNow).TotalMinutes,
                system["utc_offset_minutes"]!.GetValue<int>());
            Assert.Null(DisplayTimeZone.Id);
            var localDay = new DateTimeOffset(2026, 9, 15, 16, 30, 0, TimeSpan.Zero).ToLocalTime()
                .ToString("yyyy-MM-dd", System.Globalization.CultureInfo.InvariantCulture);
            Assert.Equal(new[] { localDay }, await DaysAsync(client));
        }
        finally
        {
            DisplayTimeZone.Set(null);
        }
    }

    private static async Task<JsonObject> SetAsync(PipeClient client, string? zone) =>
        ContractSchema.Answered(
            await client.SendAsync("SetDisplayTimeZone", new JsonObject { ["time_zone"] = zone }), "SetDisplayTimeZone response");

    private static async Task<string[]> DaysAsync(PipeClient client)
    {
        var payload = (await client.SendAsync("QueryRunCalendarDays", new JsonObject { ["month"] = "2026-09" })).Require();
        return payload["days"]!.AsArray().Select(day => day!.GetValue<string>()).ToArray();
    }
}
