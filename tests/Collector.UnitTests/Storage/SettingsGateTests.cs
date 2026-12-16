using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Queries;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Settings on the shared connection must respect the writer gate. Statistics use a separate
/// reader and must remain consistent even if a capture transaction commits during aggregation.
/// </summary>
public sealed class SettingsGateTests : IDisposable
{
    private readonly TestDatabase _database = new();
    private readonly SettingsRepository _settings;

    public SettingsGateTests()
    {
        _settings = _database.Settings();
    }

    [Fact]
    public async Task TheAchievementRowWaitsForAnOpenTransactionInsteadOfFailing()
    {
        await AssertWaitsForTheGateAsync(() => _settings.GetAchievementSettings(), TimeSpan.FromSeconds(20));
    }

    [Fact]
    public async Task TheBaselineHistoryWaitsForAnOpenTransactionToo()
    {
        await AssertWaitsForTheGateAsync(() => _settings.ReadBaselineAudit(), TimeSpan.FromSeconds(20));
    }

    [Fact]
    public async Task TheDashboardStillAnswersWhileTheCaptureThreadIsWriting()
    {
        var owner = _database.CurrentProfile();
        _database.InsertRuns(TestDatabase.Run() with { ProfileId = owner });
        var statistics = new StatisticsRepository(_database.Database, _settings, clock: _database.Clock);
        using var release = new ManualResetEventSlim();
        using var writing = new ManualResetEventSlim();
        var writer = Task.Run(() => _database.Database.RunInTransaction(tx =>
        {
            new RunRepository(_database.Database).Insert(TestDatabase.Run() with { ProfileId = owner }, tx);
            writing.Set();
            Assert.True(release.Wait(TimeSpan.FromSeconds(20)));
        }));
        try
        {
            Assert.True(writing.Wait(TimeSpan.FromSeconds(10)));
            await Task.Run(() =>
            {
                var dashboard = statistics.GetDashboard();
                Assert.Equal(1, dashboard.AchievementProgress);
                Assert.Equal(1, dashboard.Trend.Buckets[^1].CompletedCount);
                Assert.Equal(1, Assert.Single(statistics.GetDungeonStats()).CompletedCount);
                Assert.Equal(1, Assert.Single(statistics.GetJobStats()).CompletedCount);
            }).WaitAsync(TimeSpan.FromSeconds(10));
        }
        finally
        {
            release.Set();
            await writer.WaitAsync(TimeSpan.FromSeconds(20));
        }
        Assert.Equal(2, statistics.GetDashboard().CompletedCount);
    }

    [Fact]
    public async Task LiveCaptureCanCommitBetweenTheDashboardCountsAndTrendWithoutChangingThatTrend()
    {
        var owner = _database.CurrentProfile();
        _database.InsertRuns(TestDatabase.Run() with { ProfileId = owner });
        using var countingTrend = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        var clock = new TrendClock(_database.Clock.UtcNow, countingTrend, release);
        var statistics = new StatisticsRepository(_database.Database, _settings, clock: clock);
        var filter = new RunFilter { Region = Region.Cn };
        var reading = Task.Run(() => statistics.GetDashboard(filter));
        try
        {
            Assert.True(countingTrend.Wait(TimeSpan.FromSeconds(10)));
            var runs = new RunRepository(_database.Database);
            await Task.Run(() => _database.Database.RunLiveCaptureTransaction(tx =>
                runs.Insert(TestDatabase.Run() with { ProfileId = owner }, tx))).WaitAsync(TimeSpan.FromSeconds(10));
        }
        finally
        {
            release.Set();
        }

        var dashboard = await reading.WaitAsync(TimeSpan.FromSeconds(20));
        Assert.Equal(1, dashboard.CompletedCount);
        Assert.Equal(1, dashboard.AchievementProgress);
        Assert.Equal(1, dashboard.Trend.Buckets[^1].CompletedCount);
        var next = statistics.GetDashboard(filter);
        Assert.Equal(2, next.CompletedCount);
        Assert.Equal(2, next.AchievementProgress);
        Assert.Equal(2, next.Trend.Buckets[^1].CompletedCount);
    }

    private sealed class TrendClock(DateTimeOffset now, ManualResetEventSlim counting, ManualResetEventSlim release) : IClock
    {
        public DateTimeOffset UtcNow
        {
            get
            {
                counting.Set();
                Assert.True(release.Wait(TimeSpan.FromSeconds(20)));
                return now;
            }
        }

        public TimeSpan Elapsed => TimeSpan.Zero;
    }

    [Fact]
    public void NestedStatisticsSeeTheirOwnTransactionButCannotPublishItsVersion()
    {
        var statistics = new StatisticsRepository(_database.Database, _settings, clock: _database.Clock);
        var owner = _database.CurrentProfile();
        _database.Database.RunInTransaction(tx =>
        {
            new RunRepository(_database.Database).Insert(TestDatabase.Run() with { ProfileId = owner }, tx);
            Assert.Null(_database.Database.TryGetChangeVersion());
            var dashboard = statistics.GetDashboard();
            Assert.Equal(1, dashboard.AchievementProgress);
            Assert.Equal(1, dashboard.Trend.Buckets[^1].CompletedCount);
            Assert.Equal(1, Assert.Single(statistics.GetDungeonStats()).CompletedCount);
            Assert.Equal(1, Assert.Single(statistics.GetJobStats()).CompletedCount);
        });
        Assert.NotNull(_database.Database.TryGetChangeVersion());
    }

    [Fact]
    public void StatisticsCreatedOnASnapshotStayOnThatSnapshot()
    {
        _database.InsertRuns(TestDatabase.Run());
        _database.Database.ReadSnapshot((view, _) =>
        {
            var statistics = new StatisticsRepository(view, new SettingsRepository(view, _database.Clock));
            Assert.Null(view.TryGetChangeVersion());
            Assert.Equal(1, statistics.GetDashboard().CompletedCount);
            _database.InsertRuns(TestDatabase.Run());
            Assert.Equal(1, statistics.GetDashboard().CompletedCount);
            Assert.Equal(1, Assert.Single(statistics.GetDungeonStats()).CompletedCount);
            Assert.Equal(1, Assert.Single(statistics.GetJobStats()).CompletedCount);
            return true;
        });
    }

    /// <summary>
    /// Audit 2026-10-03 OG-2. Every repository shares one SQLite connection, and every status
    /// poll opens a transaction on it from the IPC thread. The transaction-less form used to run
    /// straight on that connection: ADO.NET refused it while the other thread's transaction was
    /// open, the shared bind swallowed the refusal and recorded nothing for the session, and a
    /// confirmed calibration failed after its file was written. It must wait its turn instead.
    /// </summary>
    [Fact]
    public async Task ACaptureSessionProfileUpdateWaitsForAnOpenTransactionToo()
    {
        var sessions = new CaptureSessionRepository(_database.Database);
        var sessionId = _database.OpenCaptureSession(Region.Cn, "2026.08.05.0000.0000", ProfileStatus.Verified);
        var changed = false;

        await AssertWaitsForTheGateAsync(
            () => changed = sessions.UpdateProfile(sessionId, "cn.2026.09.01.local", ProfileStatus.Verified),
            TimeSpan.FromSeconds(30));

        Assert.True(changed);
        Assert.Equal("cn.2026.09.01.local", sessions.Get(sessionId)!.ProtocolProfileId);
    }

    /// <summary>
    /// Runs <paramref name="read"/> while a transaction is open and asserts that it blocks on
    /// the gate rather than throwing, and completes once the writer commits.
    /// </summary>
    /// <param name="read">The transaction-less repository call under test.</param>
    /// <param name="patience">How long each side may take to start or finish.</param>
    private async Task AssertWaitsForTheGateAsync(Func<object> read, TimeSpan patience)
    {
        using var writing = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();

        var writer = Task.Run(() => _database.Database.RunInTransaction(_ =>
        {
            writing.Set();
            release.Wait(patience);
        }));
        Assert.True(writing.Wait(patience));

        // Waits until the read is either queued on the gate or done - not a fixed window it might not even have
        // started in (review R4, M9). Done first means it ran beside the open transaction, outside the gate.
        var reading = Task.Run(read);
        var database = _database.Database;
        await Poll.UntilAsync(() => database.GateWaiters > 0 || reading.IsCompleted,
            "the read neither waited for the gate nor finished", patience);
        Assert.False(reading.IsCompleted, "the read did not wait for the open transaction; it is running outside the gate");

        release.Set();
        await writer.WaitAsync(patience);
        Assert.NotNull(await reading.WaitAsync(patience));
    }

    public void Dispose() => _database.Dispose();
}
