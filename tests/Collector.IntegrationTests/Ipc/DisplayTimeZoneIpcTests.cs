using System.Text.Json.Nodes;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Ipc;

namespace MentorRecorder.Collector.IntegrationTests;

/// <summary>
/// <c>SetDisplayTimeZone</c> over a real pipe: the zone is put in force and the calendar of days with
/// records follows it, null goes back to the computer's zone, and an id this computer does not know is
/// refused with its catalogue reference while the zone in force stays. The completion trend is cut in the
/// zone a dashboard request names, in the display zone for null or for a zone the Collector cannot resolve,
/// and the CSV export dates its rows in the display zone. The zone is process-wide, so the class runs alone
/// and leaves the computer's zone in force.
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
        Assert.Null(trend["time_zone_unresolved"]);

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

    /// <summary>
    /// Audit 2026-12-06, G2-1: a trend zone this Collector cannot resolve - one its runtime does not know, or a
    /// blank one - costs the trend its requested calendar, never the dashboard. The counts and achievements arrive
    /// as always, and the trend, cut in the display zone in force, says it fell back.
    /// </summary>
    [Fact]
    public async Task ATrendZoneTheCollectorCannotResolveCostsOnlyTheTrendCalendar()
    {
        await using var fixture = ServerFixture.Start(clock: new TrendClock(
            new DateTimeOffset(2026, 12, 6, 4, 0, 0, TimeSpan.Zero)));
        await using var client = await fixture.ConnectAsync();
        try
        {
            await AddCompletion(client, "2026-12-05T09:00:24.000Z", "2026-12-05T09:17:13.000Z");
            await AddCompletion(client, "2026-12-05T17:19:08.000Z", "2026-12-05T17:31:26.000Z");
            await SetAsync(client, "Asia/Singapore");

            foreach (var unknown in new[] { "Mars/Olympus_Mons", " " })
            {
                var dashboard = ContractSchema.Answered(await client.SendAsync("GetDashboardStats", new JsonObject
                {
                    ["trend_time_zone"] = unknown,
                }), "dashboard whose trend zone the Collector cannot resolve");
                Assert.Equal(2, dashboard["completed_count"]!.GetValue<int>());
                Assert.NotEmpty(dashboard["achievements"]!.AsArray());

                var trend = dashboard["trend"]!;
                Assert.True(trend["time_zone_unresolved"]!.GetValue<bool>());
                var buckets = trend["buckets"]!.AsArray();
                Assert.Equal("2026-12-06", buckets[^1]!["start_day"]!.GetValue<string>());
                Assert.Equal("2026-12-05T16:00:00.000Z", buckets[^1]!["start_utc"]!.GetValue<string>());
                Assert.Equal(new[] { 1, 1 }, buckets.Skip(28).Select(CompletedCount));
            }

            var known = (await client.SendAsync("GetDashboardStats", new JsonObject
            {
                ["trend_time_zone"] = "Asia/Tokyo",
            })).Require()["trend"]!;
            Assert.Null(known["time_zone_unresolved"]);
        }
        finally
        {
            DisplayTimeZone.Set(null);
        }
    }

    /// <summary>
    /// Audit 2026-12-06, G2-1 and D1a-3: <c>trend_time_zone: null</c> cuts the trend in the display zone in force,
    /// with no zone id to resolve. Following the computer, that is the computer's own zone as Windows has it
    /// configured, so the run sits on the same day in the trend as in the history calendar. The committed request
    /// sample of that shape is answered too.
    /// </summary>
    [Fact]
    public async Task ANullTrendZoneUsesTheCalendarOfTheDisplayZoneInForce()
    {
        var now = new DateTimeOffset(2026, 12, 6, 4, 0, 0, TimeSpan.Zero);
        await using var fixture = ServerFixture.Start(clock: new TrendClock(now));
        await using var client = await fixture.ConnectAsync();
        try
        {
            // 22:00 on 12-05 in New York, 11:00 on 12-06 in Singapore.
            await AddCompletion(client, "2026-12-06T03:00:00.000Z", "2026-12-06T03:20:00.000Z");

            await SetAsync(client, "America/New_York");
            var chosen = await DisplayZoneTrendAsync(client);
            Assert.Equal("2026-12-05", chosen[^1]!["start_day"]!.GetValue<string>());
            Assert.Equal("2026-12-05T05:00:00.000Z", chosen[^1]!["start_utc"]!.GetValue<string>());
            Assert.Equal(1, CompletedCount(chosen[^1]));
            Assert.Equal(new[] { "2026-12-05" }, await DaysAsync(client, "2026-12"));

            await SetAsync(client, null);
            var followed = await DisplayZoneTrendAsync(client);
            Assert.Equal(LocalDay(now), followed[^1]!["start_day"]!.GetValue<string>());
            var runDay = Assert.Single(followed, bucket => CompletedCount(bucket) == 1)!["start_day"]!.GetValue<string>();
            Assert.Equal(LocalDay(new DateTimeOffset(2026, 12, 6, 3, 0, 0, TimeSpan.Zero)), runDay);
            Assert.Equal(new[] { runDay }, await DaysAsync(client, "2026-12"));

            var sample = JsonNode.Parse(File.ReadAllText(Path.Combine(ContractSchema.RepositoryRoot, "tests", "Fixtures",
                "ipc-requests", "variants", "GetDashboardStats.trend-display-zone.json")))!["payload"]!.AsObject();
            var answered = ContractSchema.Answered(
                await client.SendAsync("GetDashboardStats", sample.DeepClone().AsObject()), "committed display-zone sample");
            Assert.Equal(LocalDay(now), answered["trend"]!["buckets"]!.AsArray()[^1]!["start_day"]!.GetValue<string>());
        }
        finally
        {
            DisplayTimeZone.Set(null);
        }
    }

    /// <summary>
    /// Audit 2026-12-06, H1b-2 (owner decision): the CSV <c>date</c> column is the run's day in the display zone,
    /// the day the trend counts it on, no longer the UTC day. Every timestamp column stays UTC.
    /// </summary>
    [Fact]
    public async Task TheCsvDateIsTheDayInTheDisplayZone()
    {
        await using var fixture = ServerFixture.Start(clock: new TrendClock(
            new DateTimeOffset(2026, 12, 6, 4, 0, 0, TimeSpan.Zero)));
        await using var client = await fixture.ConnectAsync();
        try
        {
            await AddCompletion(client, "2026-12-06T03:00:00.000Z", "2026-12-06T03:20:00.000Z");

            await SetAsync(client, "America/New_York");
            var newYork = await ExportCsvAsync(client, Path.Combine(fixture.DataDirectory, "new-york.csv"));
            Assert.Equal("2026-12-05", newYork[0]);
            Assert.Equal("2026-12-06T03:00:00.000Z", newYork[2]);
            var trend = await DisplayZoneTrendAsync(client);
            Assert.Equal(newYork[0],
                Assert.Single(trend, bucket => CompletedCount(bucket) == 1)!["start_day"]!.GetValue<string>());

            await SetAsync(client, "Asia/Singapore");
            Assert.Equal("2026-12-06", (await ExportCsvAsync(client, Path.Combine(fixture.DataDirectory, "singapore.csv")))[0]);
        }
        finally
        {
            DisplayTimeZone.Set(null);
        }
    }

    private static async Task<JsonArray> DisplayZoneTrendAsync(PipeClient client) =>
        ContractSchema.Answered(await client.SendAsync("GetDashboardStats", new JsonObject
        {
            ["trend_time_zone"] = null,
        }), "completion trend in the display zone")["trend"]!["buckets"]!.AsArray();

    /// <summary>The cells of the only data row of a CSV export.</summary>
    private static async Task<string[]> ExportCsvAsync(PipeClient client, string path)
    {
        (await client.SendAsync("ExportCsv", new JsonObject { ["target_path"] = path })).Require();
        var lines = File.ReadAllLines(path);
        Assert.Equal(2, lines.Length);
        return lines[1].Split(',');
    }

    private static string LocalDay(DateTimeOffset instant) =>
        TimeZoneInfo.ConvertTime(instant, TimeZoneInfo.Local).ToString("yyyy-MM-dd", System.Globalization.CultureInfo.InvariantCulture);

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

    private static async Task<string[]> DaysAsync(PipeClient client, string month = "2026-09")
    {
        var payload = (await client.SendAsync("QueryRunCalendarDays", new JsonObject { ["month"] = month })).Require();
        return payload["days"]!.AsArray().Select(day => day!.GetValue<string>()).ToArray();
    }
}
