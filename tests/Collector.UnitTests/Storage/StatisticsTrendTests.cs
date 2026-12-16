using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Statistics;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The completion trend of docs/statistics-definitions.md section 12.1.
///
/// Two properties are pinned: the window is complete regardless of how many runs exist, and
/// empty periods are present rather than skipped. A series paged out of <c>QueryRuns</c>
/// satisfies neither, because it stops counting past one page.
///
/// In the display-time-zone collection: the boundary case sets the process-wide display zone.
/// </summary>
[Collection(DisplayTimeZoneCollection.Name)]
public sealed class StatisticsTrendTests
{
    [Fact]
    public void AnEmptyDatabaseStillReturnsTheWholeWindow()
    {
        using var fixture = new TestDatabase();
        var statistics = Repository(fixture);

        var day = statistics.GetTrend(granularity: TrendGranularity.Day);
        var week = statistics.GetTrend(granularity: TrendGranularity.Week);
        var month = statistics.GetTrend(granularity: TrendGranularity.Month);

        Assert.Equal(StatisticsRepository.TrendDayBuckets, day.Buckets.Count);
        Assert.Equal(StatisticsRepository.TrendWeekBuckets, week.Buckets.Count);
        Assert.Equal(StatisticsRepository.TrendMonthBuckets, month.Buckets.Count);
        Assert.All(day.Buckets, bucket => Assert.Equal(0, bucket.CompletedCount));
        Assert.All(week.Buckets, bucket => Assert.Equal(0, bucket.CompletedCount));
        Assert.All(month.Buckets, bucket => Assert.Equal(0, bucket.CompletedCount));
    }

    [Fact]
    public void EveryBucketStartsAtMidnightUtcAndTheSeriesIsOrderedAndGapFree()
    {
        using var fixture = new TestDatabase();

        var buckets = Repository(fixture).GetTrend(granularity: TrendGranularity.Day).Buckets;

        Assert.All(buckets, bucket =>
        {
            Assert.Equal(TimeSpan.Zero, bucket.StartUtc.Offset);
            Assert.Equal(TimeSpan.Zero, bucket.StartUtc.TimeOfDay);
        });

        for (var i = 1; i < buckets.Count; i++)
        {
            Assert.Equal(buckets[i - 1].StartUtc.AddDays(1), buckets[i].StartUtc);
        }

        // The window ends on the bucket that contains "now", never on a future one.
        Assert.Equal(fixture.Clock.UtcNow.UtcDateTime.Date, buckets[^1].StartUtc.UtcDateTime.Date);
    }

    [Fact]
    public void CountsCompletedRunsIntoTheUtcDayOfTheirMatch()
    {
        using var fixture = new TestDatabase();
        // Anchored at noon UTC, not at the fixture's 01:02 UTC: a run two hours before that would belong to
        // yesterday's bucket.
        var today = new DateTimeOffset(fixture.Clock.UtcNow.UtcDateTime.Date, TimeSpan.Zero).AddHours(12);
        fixture.Clock.UtcNow = today;

        // Two today, one three days ago.
        fixture.InsertRuns(
            TestDatabase.Run(enteredAt: today.AddHours(-1)),
            TestDatabase.Run(enteredAt: today.AddHours(-2)),
            TestDatabase.Run(enteredAt: today.AddDays(-3)));

        var buckets = Repository(fixture).GetTrend(granularity: TrendGranularity.Day).Buckets;

        Assert.Equal(2, buckets[^1].CompletedCount);
        Assert.Equal(1, buckets[^4].CompletedCount);
        Assert.Equal(3, buckets.Sum(bucket => bucket.CompletedCount));
    }

    [Fact]
    public void CountsOnlyCompletedRuns()
    {
        using var fixture = new TestDatabase();
        var today = fixture.Clock.UtcNow;

        fixture.InsertRuns(
            TestDatabase.Run(result: RunResult.Completed, enteredAt: today.AddHours(-1)),
            TestDatabase.Run(result: RunResult.LeftOrAbandoned, enteredAt: today.AddHours(-2)),
            TestDatabase.Run(result: RunResult.Disconnected, enteredAt: today.AddHours(-3)),
            TestDatabase.Run(result: RunResult.Interrupted, enteredAt: today.AddHours(-4)));

        Assert.Equal(1, Repository(fixture).GetTrend().Buckets.Sum(bucket => bucket.CompletedCount));
    }

    [Fact]
    public void ASoftDeletedRunIsCountedNowhere()
    {
        using var fixture = new TestDatabase();
        var today = fixture.Clock.UtcNow;

        fixture.InsertRuns(TestDatabase.Run(enteredAt: today.AddHours(-1), softDeleted: true));

        Assert.Equal(0, Repository(fixture).GetTrend().Buckets.Sum(bucket => bucket.CompletedCount));
    }

    [Fact]
    public void ARunWithNoMatchTimeUsesItsActualEntryDateInTheSeries()
    {
        using var fixture = new TestDatabase();
        var today = fixture.Clock.UtcNow;

        fixture.InsertRuns(TestDatabase.Run(enteredAt: today.AddHours(-1)) with { MatchedAtUtc = null });

        var dashboard = Repository(fixture).GetDashboard();

        Assert.Equal(1, dashboard.CompletedCount);
        Assert.Equal(1, dashboard.Trend.Buckets.Sum(bucket => bucket.CompletedCount));
    }

    [Fact]
    public void ARunOlderThanTheDayWindowIsStillInTheMonthWindow()
    {
        using var fixture = new TestDatabase();
        var old = fixture.Clock.UtcNow.AddDays(-40);

        fixture.InsertRuns(TestDatabase.Run(enteredAt: old));
        var statistics = Repository(fixture);

        Assert.Equal(
            0, statistics.GetTrend(granularity: TrendGranularity.Day).Buckets.Sum(b => b.CompletedCount));
        Assert.Equal(
            1, statistics.GetTrend(granularity: TrendGranularity.Month).Buckets.Sum(b => b.CompletedCount));
    }

    [Fact]
    public void WeekBucketsStartOnMonday()
    {
        var starts = StatisticsRepository.BucketStarts(
            TrendGranularity.Week, new DateTimeOffset(2026, 9, 4, 15, 0, 0, TimeSpan.Zero));

        Assert.Equal(StatisticsRepository.TrendWeekBuckets, starts.Count);
        Assert.All(starts, start => Assert.Equal(DayOfWeek.Monday, start.UtcDateTime.DayOfWeek));

        // 2026-09-04 is a Friday; its ISO week began on Monday the 31st of August.
        Assert.Equal(new DateTimeOffset(2026, 8, 31, 0, 0, 0, TimeSpan.Zero), starts[^1]);
        Assert.Equal(starts[^1].AddDays(-7 * 11), starts[0]);
    }

    [Fact]
    public void MonthBucketsStartOnTheFirstAndWalkBackSixMonths()
    {
        var starts = StatisticsRepository.BucketStarts(
            TrendGranularity.Month, new DateTimeOffset(2026, 1, 17, 6, 0, 0, TimeSpan.Zero));

        Assert.Equal(StatisticsRepository.TrendMonthBuckets, starts.Count);
        Assert.All(starts, start => Assert.Equal(1, start.UtcDateTime.Day));
        Assert.Equal(new DateTimeOffset(2025, 8, 1, 0, 0, 0, TimeSpan.Zero), starts[0]);
        Assert.Equal(new DateTimeOffset(2026, 1, 1, 0, 0, 0, TimeSpan.Zero), starts[^1]);
    }

    /// <summary>
    /// Review 2026-12-16, M23 and R4 M11: the repository read the system clock while the data was anchored on its own
    /// reading of it, so the boundary was only tested when the suite happened to run just after midnight UTC, and no zone
    /// was ever changed, so a series cut by the display zone passed on every machine set to UTC. On the fixture's clock,
    /// set just after midnight, a run either side of it lands in its own UTC day whatever display zone is in force: the
    /// Los Angeles day of the first run is the day before, the Shanghai day of the second the day after.
    /// The operating system's own zone cannot be changed in-process; the series reads no local clock.
    /// </summary>
    [Theory]
    [InlineData(null)]
    [InlineData("America/Los_Angeles")]
    [InlineData("Asia/Shanghai")]
    public void ADayOnTheUtcBoundaryLandsInItsUtcBucketRegardlessOfTheServersTimeZone(string? displayZone)
    {
        // The bucket is a fact about the stored UTC timestamp, not about where the Collector
        // happens to be running. A client in another zone must see the same series.
        using var zone = DisplayTimeZone.Use(displayZone);
        using var fixture = new TestDatabase();
        var midnight = new DateTimeOffset(fixture.Clock.UtcNow.UtcDateTime.Date, TimeSpan.Zero);
        fixture.Clock.UtcNow = midnight.AddMinutes(21);

        fixture.InsertRuns(
            TestDatabase.Run(enteredAt: midnight.AddMinutes(20).AddSeconds(30)),
            TestDatabase.Run(enteredAt: midnight.AddSeconds(-30)));

        var buckets = Repository(fixture).GetTrend().Buckets;

        Assert.Equal(midnight, buckets[^1].StartUtc);
        Assert.Equal(1, buckets[^1].CompletedCount);
        Assert.Equal(midnight.AddDays(-1), buckets[^2].StartUtc);
        Assert.Equal(1, buckets[^2].CompletedCount);
        Assert.Equal(2, buckets.Sum(bucket => bucket.CompletedCount));
    }

    [Fact]
    public void TheDashboardCarriesTheGranularityItWasAskedFor()
    {
        using var fixture = new TestDatabase();
        var statistics = Repository(fixture);

        Assert.Equal(TrendGranularity.Day, statistics.GetDashboard().Trend.Granularity);
        Assert.Equal(
            TrendGranularity.Week,
            statistics.GetDashboard(granularity: TrendGranularity.Week).Trend.Granularity);
        Assert.Equal(
            TrendGranularity.Month,
            statistics.GetDashboard(granularity: TrendGranularity.Month).Trend.Granularity);
    }

    /// <summary>
    /// Review finding L-17. The trend window must end on the injected clock rather than on
    /// <c>DateTimeOffset.UtcNow</c>; otherwise its last bucket cannot be pinned by a test and
    /// the dashboard's four reads can straddle a capture commit.
    /// </summary>
    [Fact]
    public void TheTrendWindowEndsOnTheInjectedClock()
    {
        using var fixture = new TestDatabase();
        var pinned = new DateTimeOffset(2031, 3, 17, 22, 45, 0, TimeSpan.Zero);
        var statistics = new StatisticsRepository(
            fixture.Database, fixture.Settings(), clock: new TestClock(pinned));

        var trend = statistics.GetTrend();

        Assert.Equal(
            new DateTimeOffset(2031, 3, 17, 0, 0, 0, TimeSpan.Zero), trend.Buckets[^1].StartUtc);
        Assert.Equal(
            new DateTimeOffset(2031, 3, 17, 0, 0, 0, TimeSpan.Zero),
            statistics.GetDashboard().Trend.Buckets[^1].StartUtc);
    }

    // The fixture's clock, which every case anchors its data on: with the system clock, a case near midnight UTC
    // compared the repository's day with another (review 2026-12-16, M23).
    private static StatisticsRepository Repository(TestDatabase fixture) =>
        new(fixture.Database, fixture.Settings(), clock: fixture.Clock);
}
