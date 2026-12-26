using System.Globalization;
using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Queries;
using MentorRecorder.Collector.Domain.Statistics;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Reference;

namespace MentorRecorder.Collector.Storage.Repositories;

/// <summary>Executes the fixed statistics definitions over the local database.</summary>
public sealed class StatisticsRepository
{
    private readonly SqliteDatabase _database;
    private readonly SettingsRepository _settings;
    private readonly JobCatalog _jobs;
    private readonly DutyCatalog _duties;
    private readonly IClock _clock;

    /// <summary>Creates the repository over an open database.</summary>
    /// <param name="database">Open database.</param>
    /// <param name="settings">Achievement settings source.</param>
    /// <param name="jobs">Job display mapping; the default catalogue when omitted.</param>
    /// <param name="duties">Duty display mapping; the default catalogue when omitted.</param>
    /// <param name="clock">
    /// Clock the trend window ends on. Injected so a test can pin "now", like every other
    /// statistic (review finding L-17).
    /// </param>
    public StatisticsRepository(
        SqliteDatabase database,
        SettingsRepository settings,
        JobCatalog? jobs = null,
        DutyCatalog? duties = null,
        IClock? clock = null)
    {
        ArgumentNullException.ThrowIfNull(database);
        ArgumentNullException.ThrowIfNull(settings);
        _database = database;
        _settings = settings;
        _jobs = jobs ?? JobCatalog.Default;
        _duties = duties ?? DutyCatalog.Default;
        _clock = clock ?? SystemClock.Instance;
    }

    /// <summary>How many day buckets the trend covers.</summary>
    public const int TrendDayBuckets = 30;

    /// <summary>How many week buckets the trend covers.</summary>
    public const int TrendWeekBuckets = 12;

    /// <summary>How many month buckets the trend covers.</summary>
    public const int TrendMonthBuckets = 6;

    /// <summary>Returns the dashboard using the optional listing filter.</summary>
    /// <param name="filter">Listing filter; null means no constraint.</param>
    /// <param name="granularity">Bucket width of the completion trend series.</param>
    /// <param name="trendTimeZone">Calendar for the trend, or null for legacy UTC grouping.</param>
    public DashboardStatistics GetDashboard(
        RunFilter? filter = null, TrendGranularity granularity = TrendGranularity.Day,
        TimeZoneInfo? trendTimeZone = null) =>
        _database.ReadConsistent((view, transaction) =>
        {
            // Runs, trend, profiles and settings must all see the same capture commit. Bind
            // the dependent repositories to the reader too, so none takes the writer gate.
            var statistics = ReferenceEquals(view, _database) ? this
                : new StatisticsRepository(view, new SettingsRepository(view, _clock), _jobs, _duties, _clock);
            return statistics.BuildDashboard(filter, granularity, trendTimeZone, transaction);
        });

    private DashboardStatistics BuildDashboard(
        RunFilter? filter, TrendGranularity granularity, TimeZoneInfo? trendTimeZone, SqliteTransaction transaction)
    {
        var rows = LoadRows(filter);
        var breakdown = BuildBreakdown(rows);
        var attemptCount = breakdown.AttemptCount;
        var completedCount = rows.Count(row => row.Result == RunResult.Completed);
        var leaveCount = rows.Count(row => row.Result == RunResult.LeftOrAbandoned && IsAttempt(row));
        var average = AverageDuration(rows);
        // Joined in progress: counted over attempts, and its share over the attempts whose entry the
        // software saw at all - a run that says nothing about it is neither kind
        // (docs/statistics-definitions.md section 12.2).
        var joinedInProgress = rows.Count(JoinedInProgress);
        var entryKnown = rows.Count(row => IsAttempt(row) && row.JoinedInProgress is not null);

        var profiles = GetProfiles(transaction);
        var achievements = GetAchievements(filter?.Region, profiles, transaction);
        var achievement = achievements.Single(value => value.Region == (filter?.Region ?? Region.Cn));
        // A listing narrowed to one character shows that character's progress; any other listing
        // shows the progress of the region's current profile.
        var selected = filter?.ProfileId is { } selectedId
            ? profiles.FirstOrDefault(value => value.Profile.ProfileId == selectedId)
            : null;

        // Progress deliberately ignores the dashboard date/filter and always uses the full
        // confirmed, live data set. The baseline counts the completions from before the software
        // was installed, so every recorded completion is added on top, whenever it ended; the
        // baseline's effective time only records when its count last changed (audit 2026-10-03,
        // B3-1: a cutoff at that time dropped the recorded runs whenever the count was edited).
        // The wire contract remains Int32. A later completion or an older oversized
        // baseline must not make every dashboard request fail; preserve the stored
        // counts and cap only the displayed aggregate at the representable maximum.
        var progress = selected?.AchievementProgress ?? achievement.AchievementProgress;
        var goal = selected?.Profile.GoalCount ?? achievement.GoalCount;

        return new DashboardStatistics(
            attemptCount,
            completedCount,
            selected?.Profile.BaselineCompletedCount ?? achievement.BaselineCompletedCount,
            progress,
            goal,
            Math.Max(goal - progress, 0),
            Ratio(completedCount, attemptCount),
            Ratio(leaveCount, attemptCount),
            average,
            breakdown,
            rows.Count(row => row.PendingReview && !row.ImportedHistory),
            GetTrend(filter, granularity, trendTimeZone),
            joinedInProgress,
            Ratio(joinedInProgress, entryKnown), achievements, profiles, GetIdentities(transaction));
    }

    /// <summary>
    /// One entry per region: the achievement of the region's current profile, which is the whole
    /// region's for a player with one character.
    /// </summary>
    private IReadOnlyList<RegionalAchievementStatistics> GetAchievements(
        Region? selected, IReadOnlyList<CharacterProfileStatistics> profiles, SqliteTransaction transaction)
    {
        var regions = selected is { } region ? new[] { region } : _settings.GetAchievementRegions();
        var unassigned = CountGrouped(
            "SELECT region, COUNT(*) FROM mentor_runs WHERE soft_deleted = 0 AND profile_id IS NULL GROUP BY region;");
        var identification = IdentificationEnabled(transaction);
        return regions.Select(owner =>
        {
            var mode = CharacterIdentification.ModeFor(owner, identification);
            var ofRegion = profiles.Where(value => value.Profile.Region == owner).ToArray();
            var unassignedCount = unassigned.TryGetValue(EnumWire<Region>.Format(owner), out var loose)
                ? (int)Math.Min(loose, int.MaxValue)
                : 0;
            if (ofRegion.FirstOrDefault(value => value.Profile.IsCurrent) is { } current)
            {
                return new RegionalAchievementStatistics(owner, current.Profile.GoalCount,
                    current.Profile.BaselineCompletedCount, current.AchievementProgress, current.Remaining,
                    current.CompletedCount, current.Profile.ProfileId, ofRegion.Length, unassignedCount, mode);
            }

            // A region nobody has recorded or set anything for is shown with the defaults.
            var settings = _settings.GetAchievementSettings(transaction, owner);
            return new RegionalAchievementStatistics(owner, settings.GoalCount, settings.BaselineCompletedCount,
                settings.BaselineCompletedCount, Math.Max(settings.GoalCount - settings.BaselineCompletedCount, 0),
                0, null, 0, unassignedCount, mode);
        }).ToArray();
    }

    /// <summary>
    /// <c>capture.character_identification_enabled</c> as it stands; on when it was never written
    /// or cannot be read, like every other reader of it.
    /// </summary>
    private bool IdentificationEnabled(SqliteTransaction transaction)
    {
        try
        {
            return _settings.GetSetting(CharacterIdentification.EnabledSetting, transaction) is not { } raw ||
                   !string.Equals(raw.Trim(), "false", StringComparison.Ordinal);
        }
        catch (CollectorException)
        {
            return true;
        }
    }

    /// <summary>
    /// Unbound characters and characters awaiting confirmation for an upgraded profile, with
    /// their unowned runs. Upgraded-profile registration precedes ordinary questions.
    /// </summary>
    public IReadOnlyList<CharacterIdentityStatistics> GetIdentities() => _database.Read(_ => GetIdentities(null));

    private IReadOnlyList<CharacterIdentityStatistics> GetIdentities(SqliteTransaction? transaction)
    {
        var runs = _settings.Identities.CountUnassignedRuns(transaction);
        return _settings.Identities.List(transaction)
            .Where(identity => identity.State != CharacterIdentityState.Bound || identity.RegistrationProfileId is not null)
            .OrderBy(identity => identity.Region == Region.Cn ? 0 : identity.Region == Region.Tc ? 1 : 2)
            .ThenBy(identity => identity.Region)
            .ThenBy(identity => identity.RegistrationProfileId is null)
            .ThenBy(identity => identity.Ignored)
            .ThenBy(identity => identity.IdentityId)
            .Select(identity => new CharacterIdentityStatistics(
                identity, runs.TryGetValue(identity.IdentityId, out var count) ? count : 0))
            .ToArray();
    }

    /// <summary>
    /// Every character profile with its progress: the profile's baseline plus every confirmed,
    /// contributing completion that belongs to it, whenever it ended
    /// (docs/statistics-definitions.md). A run assigned to no profile counts for none.
    /// </summary>
    public IReadOnlyList<CharacterProfileStatistics> GetProfiles() => _database.Read(_ => GetProfiles(null));

    private IReadOnlyList<CharacterProfileStatistics> GetProfiles(SqliteTransaction? transaction)
    {
        var filter = RunFilterSql.Build(RunFilter.Empty, forStatistics: true);
        var completed = CountGrouped(
            $"SELECT profile_id, COUNT(*) FROM mentor_runs WHERE {filter.Where} "
            + "AND result = 'COMPLETED' AND contributes_to_goal = 1 AND profile_id IS NOT NULL GROUP BY profile_id;",
            filter);
        var runs = CountGrouped(
            "SELECT profile_id, COUNT(*) FROM mentor_runs WHERE soft_deleted = 0 AND profile_id IS NOT NULL "
            + "GROUP BY profile_id;");
        var identities = _settings.Identities.CountByProfile(transaction);
        return _settings.Profiles.List(transaction).Select(profile =>
        {
            var key = profile.ProfileId.ToString(CultureInfo.InvariantCulture);
            var count = completed.TryGetValue(key, out var done) ? done : 0;
            var progress = profile.BaselineCompletedCount + (int)Math.Min(count,
                int.MaxValue - (long)profile.BaselineCompletedCount);
            return new CharacterProfileStatistics(profile, (int)Math.Min(count, int.MaxValue), progress,
                Math.Max(profile.GoalCount - progress, 0),
                runs.TryGetValue(key, out var all) ? (int)Math.Min(all, int.MaxValue) : 0,
                identities.TryGetValue(profile.ProfileId, out var bound) ? bound : 0);
        }).ToArray();
    }

    private Dictionary<string, long> CountGrouped(string sql, RunFilterSql.Fragment? filter = null)
    {
        using var command = _database.CreateCommand();
        command.CommandText = sql;
        if (filter is not null)
        {
            RunFilterSql.Bind(command, filter);
        }

        using var reader = command.ExecuteReader();
        var counts = new Dictionary<string, long>(StringComparer.Ordinal);
        while (reader.Read())
        {
            counts[Convert.ToString(reader.GetValue(0), CultureInfo.InvariantCulture)!] = reader.GetInt64(1);
        }

        return counts;
    }

    /// <summary>
    /// Counts confirmed, non-deleted completions that contribute to the achievement.
    /// Baseline validation shares this query with the dashboard so both use the same
    /// formal-record boundary. The caller may supply its update transaction.
    /// </summary>
    /// <param name="transaction">Existing baseline update transaction, or null for a gated read.</param>
    internal long CountContributingCompleted(SqliteTransaction? transaction = null, Region region = Region.Cn)
    {
        if (transaction is null)
        {
            return _database.Read(_ => CountContributingCompletedCore(null, region));
        }

        return CountContributingCompletedCore(transaction, region);
    }

    /// <summary>The same count for one character profile: the completions its progress adds to its baseline.</summary>
    /// <param name="profileId">Profile whose runs are counted.</param>
    /// <param name="transaction">Existing update transaction, or null for a gated read.</param>
    internal long CountContributingCompleted(long profileId, SqliteTransaction? transaction = null)
    {
        var filter = new RunFilter { ProfileId = profileId };
        return transaction is null
            ? _database.Read(_ => CountContributingCompletedCore(null, filter))
            : CountContributingCompletedCore(transaction, filter);
    }

    /// <summary>Counts progress-eligible completions among selected records in one region.</summary>
    internal long CountContributingCompleted(IReadOnlyList<string> runIds, SqliteTransaction transaction, Region region)
    {
        return runIds.Chunk(500).Sum(ids => CountContributingCompletedCore(transaction,
            new RunFilter { Region = region, RunIds = ids }));
    }

    private long CountContributingCompletedCore(SqliteTransaction? transaction, Region region) =>
        CountContributingCompletedCore(transaction, new RunFilter { Region = region });

    private long CountContributingCompletedCore(SqliteTransaction? transaction, RunFilter scope)
    {
        var filter = RunFilterSql.Build(scope, forStatistics: true);
        using var command = _database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = $"SELECT COUNT(*) FROM mentor_runs WHERE {filter.Where} "
            + "AND result = 'COMPLETED' AND contributes_to_goal = 1;";
        RunFilterSql.Bind(command, filter);
        return Convert.ToInt64(command.ExecuteScalar(), CultureInfo.InvariantCulture);
    }

    /// <summary>
    /// Returns the completion trend defined by docs/statistics-definitions.md section 12.1.
    ///
    /// Each bucket uses the actual-or-source history date in the requested calendar.
    /// Only COMPLETED runs are counted, soft-deleted rows are excluded unconditionally, and
    /// the caller's filter is applied on top of the trailing window.
    /// </summary>
    /// <param name="filter">Listing filter; null means no constraint.</param>
    /// <param name="granularity">Bucket width.</param>
    /// <param name="trendTimeZone">Calendar for the trend, or null for legacy UTC grouping.</param>
    public TrendSeries GetTrend(
        RunFilter? filter = null, TrendGranularity granularity = TrendGranularity.Day,
        TimeZoneInfo? trendTimeZone = null)
    {
        var now = _clock.UtcNow;
        var today = DateOnly.FromDateTime(TimeZoneInfo.ConvertTime(now, trendTimeZone ?? TimeZoneInfo.Utc).DateTime);
        var days = BucketDays(granularity, today);
        var counts = trendTimeZone is null
            ? LoadTrendCounts(filter, granularity, MidnightUtc(days[0]))
            : LoadDisplayTrendCounts(filter, granularity, days[0], trendTimeZone);

        var buckets = new List<TrendBucket>(days.Count);
        foreach (var day in days)
        {
            var start = trendTimeZone is null ? MidnightUtc(day) : DisplayTimeZone.DayStartUtc(day, trendTimeZone);
            var count = counts.GetValueOrDefault(day.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture));
            buckets.Add(new TrendBucket(start, count, trendTimeZone is null ? null : day));
        }

        return new TrendSeries(granularity, buckets);
    }

    /// <summary>
    /// The inclusive start of every bucket of a series that ends with the one containing
    /// <paramref name="now"/>, oldest first.
    /// </summary>
    /// <param name="granularity">Bucket width.</param>
    /// <param name="now">Instant the series ends on.</param>
    public static IReadOnlyList<DateTimeOffset> BucketStarts(
        TrendGranularity granularity, DateTimeOffset now) =>
        BucketDays(granularity, DateOnly.FromDateTime(now.UtcDateTime)).Select(MidnightUtc).ToArray();

    private static DateTimeOffset MidnightUtc(DateOnly day) =>
        new(day.ToDateTime(TimeOnly.MinValue), TimeSpan.Zero);

    private static DateOnly PeriodStart(DateOnly day, TrendGranularity granularity) =>
        granularity switch
        {
            TrendGranularity.Week => day.AddDays(-(((int)day.DayOfWeek + 6) % 7)),
            TrendGranularity.Month => new DateOnly(day.Year, day.Month, 1),
            _ => day,
        };

    private static IReadOnlyList<DateOnly> BucketDays(TrendGranularity granularity, DateOnly today)
    {
        var starts = new List<DateOnly>();
        var current = PeriodStart(today, granularity);

        switch (granularity)
        {
            case TrendGranularity.Week:
                for (var i = TrendWeekBuckets - 1; i >= 0; i--)
                {
                    starts.Add(current.AddDays(-7 * i));
                }

                break;

            case TrendGranularity.Month:
                for (var i = TrendMonthBuckets - 1; i >= 0; i--)
                {
                    starts.Add(current.AddMonths(-i));
                }

                break;

            default:
                for (var i = TrendDayBuckets - 1; i >= 0; i--)
                {
                    starts.Add(current.AddDays(-i));
                }

                break;
        }

        return starts;
    }

    private IReadOnlyDictionary<string, int> LoadTrendCounts(
        RunFilter? filter, TrendGranularity granularity, DateTimeOffset windowStart)
    {
        var fragment = RunFilterSql.Build(filter, forStatistics: true, _duties);
        var historyDate = RunFilterSql.HistoryDateExpression;

        // The bucket expression is chosen from a closed set of enum values, never composed
        // from anything a client sent; every value in the query is a bound parameter.
        var bucket = granularity switch
        {
            TrendGranularity.Week => $"date(substr({historyDate}, 1, 10), '-6 days', 'weekday 1')",
            TrendGranularity.Month => $"substr({historyDate}, 1, 7) || '-01'",
            _ => $"substr({historyDate}, 1, 10)",
        };

        return _database.Read(_ =>
        {
            using var command = _database.CreateCommand();
            command.CommandText =
                $"SELECT {bucket} AS bucket_start, COUNT(*) FROM mentor_runs WHERE (" +
                fragment.Where +
                $") AND result = 'COMPLETED' AND {historyDate} IS NOT NULL " +
                $"AND {historyDate} >= $trend_from GROUP BY bucket_start;";
            RunFilterSql.Bind(command, fragment);
            command.Parameters.AddWithValue("$trend_from", UtcTimestamp.ToText(windowStart));

            using var reader = command.ExecuteReader();
            var counts = new Dictionary<string, int>(StringComparer.Ordinal);
            while (reader.Read())
            {
                if (!reader.IsDBNull(0))
                {
                    counts[reader.GetString(0)] = reader.GetInt32(1);
                }
            }

            return (IReadOnlyDictionary<string, int>)counts;
        });
    }

    private IReadOnlyDictionary<string, int> LoadDisplayTrendCounts(
        RunFilter? filter, TrendGranularity granularity, DateOnly firstDay, TimeZoneInfo zone)
    {
        const string instant = RunFilterSql.HistoryInstant;
        const string sourceDay = RunFilterSql.HistorySourceDay;
        var fragment = RunFilterSql.Build(filter, forStatistics: true, _duties);
        return _database.Read<IReadOnlyDictionary<string, int>>(_ =>
        {
            using var command = _database.CreateCommand();
            command.CommandText = $"SELECT {instant}, {sourceDay} FROM mentor_runs WHERE ({fragment.Where}) "
                + $"AND result = 'COMPLETED' AND (({instant}) >= $trend_from OR ({sourceDay}) >= $trend_from_day);";
            RunFilterSql.Bind(command, fragment);
            command.Parameters.AddWithValue("$trend_from", UtcTimestamp.ToText(DisplayTimeZone.DayStartUtc(firstDay, zone)));
            command.Parameters.AddWithValue("$trend_from_day", firstDay.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture));

            var counts = new Dictionary<string, int>(StringComparer.Ordinal);
            using var reader = command.ExecuteReader();
            while (reader.Read())
            {
                // A source-only calendar date is the original date in every zone.
                var date = reader.IsDBNull(0) ? reader.GetString(1) : DisplayZoneSqlFunctions.DayOf(reader.GetString(0), zone);
                if (!DateOnly.TryParseExact(date, "yyyy-MM-dd", CultureInfo.InvariantCulture, DateTimeStyles.None, out var day))
                    continue;
                var key = PeriodStart(day, granularity).ToString("yyyy-MM-dd", CultureInfo.InvariantCulture);
                counts[key] = counts.GetValueOrDefault(key) + 1;
            }

            return counts;
        });
    }

    /// <summary>
    /// Returns all six result buckets, including zero-count buckets.
    ///
    /// Zero-count buckets are part of the contract: the enum is enumerated rather than the
    /// rows grouped, so a never-recorded result still arrives as an explicit 0
    /// (docs/statistics-definitions.md section 9).
    /// </summary>
    public ResultStatistics GetResultStats(RunFilter? filter = null) => BuildBreakdown(LoadRows(filter));

    /// <summary>
    /// Aggregates by duty identity, never by mutable display name.
    ///
    /// The key is the observed <c>content_id</c> when the run has one. Capture does not
    /// back-infer a content id from a territory (review finding M-5), so a run that only saw
    /// its zone is keyed by the one duty the reference file puts in that zone, which is the
    /// same key the runs that did see the content id use: one duty, one row, however each
    /// run identified it. A zone several duties share cannot say which, so those runs stay
    /// keyed by the territory in its own key space, with a null wire <c>content_id</c>.
    /// Grouping on <c>content_id</c> alone would fold every territory-identified run into one
    /// nameless "unknown duty" bucket; grouping on the raw territory listed the same duty
    /// twice.
    /// </summary>
    /// <param name="filter">Listing filter; null means no constraint.</param>
    public IReadOnlyList<DungeonStatisticsRow> GetDungeonStats(RunFilter? filter = null) =>
        GetDungeonStats(filter, DisplayTimeZone.Current);

    internal IReadOnlyList<DungeonStatisticsRow> GetDungeonStats(RunFilter? filter, TimeZoneInfo displayZone)
    {
        return LoadRankingRows(filter, displayZone)
            .GroupBy(DutyKey)
            .Select(group =>
            {
                var attempts = group.Count(IsAttempt);
                // The (null, null) group has no duty identity, so no run in it names the row: it is 未知副本 whatever an
                // imported row's free text says (statistics-definitions §10; re-review 2026-10-20, RV2-4).
                var unidentified = group.Key.ContentId is null && group.Key.TerritoryId is null;
                var recent = unidentified
                    ? null
                    : group.OrderByDescending(row => row.UpdatedAtUtc)
                        .FirstOrDefault(row => !string.IsNullOrWhiteSpace(row.DutyName));
                var region = recent?.Region ?? group.First().Region;
                var mapped = group.Key.ContentId is { } contentId
                    ? _duties.Find(contentId, region)
                    : _duties.FindByTerritory(group.Key.TerritoryId, region);
                // The chart counts clears. Only a category shared by all of them
                // describes this row; a mixed row needs per-run classification.
                // A tie-break may supply a name, but must never guess a filterable identity.
                string? CategoryOf(StatRow row) => _duties.Categories.Resolve(
                    row.DutyCategory, row.ContentId, row.TerritoryId, row.Region);

                var completed = 0;
                string? category = null;
                foreach (var row in group)
                {
                    if (row.Result != RunResult.Completed) continue;
                    ++completed;
                    if (unidentified) continue;
                    if (completed == 1)
                        category = CategoryOf(row);
                    else if (category is not null && category != CategoryOf(row))
                        category = null;
                }
                if (completed == 0 && !unidentified)
                    category = CategoryOf(recent ?? group.OrderByDescending(row => row.UpdatedAtUtc).First());
                return new DungeonStatisticsRow(
                    group.Key.ContentId,
                    recent?.DutyName ?? mapped?.LocalizedName ?? DutyCatalog.UnknownDutyName,
                    category,
                    attempts,
                    completed,
                    Ratio(completed, attempts),
                    AverageDuration(group),
                    // MAX(matched_at_utc): when this duty was last matched into, not when its
                    // row was last touched, so a correction does not make an old duty recent.
                    group.Max(row => row.MatchedAtUtc),
                    group.Count(JoinedInProgress), group.Key.Region);
            })
            .OrderByDescending(row => row.AttemptCount)
            .ThenBy(row => row.ContentId)
            .ThenBy(row => row.DutyName, StringComparer.Ordinal)
            .ToArray();
    }

    /// <summary>
    /// Aggregation key of one run: <c>content_id</c> when observed, else the content id of
    /// the one duty the observed <c>territory_id</c> hosts, else the <c>territory_id</c>
    /// itself when several duties share it, and (null, null) for a run with no duty identity
    /// at all - including a zone the reference file does not know, which names no duty either
    /// and so joins the one 未知副本 row (audit 2026-10-20 H1-4).
    /// </summary>
    /// <param name="row">Row read for the statistics.</param>
    private (Region Region, int? ContentId, int? TerritoryId) DutyKey(StatRow row)
    {
        if (_duties.ResolveContentId(row.ContentId, row.TerritoryId, row.Region) is { } contentId)
        {
            return (row.Region, contentId, null);
        }

        return _duties.FindByTerritory(row.TerritoryId, row.Region) is null
            ? (row.Region, null, null) : (row.Region, null, row.TerritoryId);
    }

    /// <summary>Aggregates by job id, keeping null as a visible unknown group.</summary>
    public IReadOnlyList<JobStatisticsRow> GetJobStats(RunFilter? filter = null) =>
        GetJobStats(filter, DisplayTimeZone.Current);

    internal IReadOnlyList<JobStatisticsRow> GetJobStats(RunFilter? filter, TimeZoneInfo displayZone)
    {
        return LoadRankingRows(filter, displayZone)
            .GroupBy(row => row.JobId)
            .Select(group =>
            {
                var attempts = group.Count(IsAttempt);
                var completed = group.Count(row => row.Result == RunResult.Completed);
                var job = _jobs.Find(group.Key);
                return new JobStatisticsRow(
                    group.Key,
                    job?.NameZh ?? JobCatalog.UnknownJobName,
                    job?.Role ?? Role.Unknown,
                    attempts,
                    completed,
                    Ratio(completed, attempts),
                    AverageDuration(group),
                    group.Count(JoinedInProgress));
            })
            .OrderByDescending(row => row.AttemptCount)
            .ThenBy(row => row.JobId)
            .ToArray();
    }

    private IReadOnlyList<StatRow> LoadRankingRows(RunFilter? filter, TimeZoneInfo displayZone) =>
        _database.ReadConsistent((view, _) => LoadRows(filter, view), displayZone);

    private IReadOnlyList<StatRow> LoadRows(RunFilter? filter, SqliteDatabase? view = null)
    {
        var fragment = RunFilterSql.Build(filter, forStatistics: true, _duties);
        return (view ?? _database).Read(connection =>
        {
            using var command = connection.CreateCommand();
            command.CommandText =
                "SELECT content_id, job_id, duty_name, duty_category, entered_at_utc, ended_at_utc, " +
                "duration_ms, result, detection_confidence, contributes_to_goal, manually_corrected, " +
                "region, updated_at_utc, pending_review, matched_at_utc" +
                ", territory_id, " + RunFilterSql.ImportedHistoryPredicate + ", joined_in_progress, source " +
                "FROM mentor_runs WHERE " + fragment.Where + ";";
            RunFilterSql.Bind(command, fragment);
            using var reader = command.ExecuteReader();
            var rows = new List<StatRow>();
            while (reader.Read())
            {
                rows.Add(new StatRow(
                    reader.IsDBNull(0) ? null : reader.GetInt32(0),
                    reader.IsDBNull(1) ? null : reader.GetInt32(1),
                    reader.IsDBNull(2) ? null : reader.GetString(2),
                    reader.IsDBNull(3) ? null : reader.GetString(3),
                    reader.IsDBNull(4) ? null : UtcTimestamp.Parse(reader.GetString(4)),
                    reader.IsDBNull(5) ? null : UtcTimestamp.Parse(reader.GetString(5)),
                    reader.IsDBNull(6) ? null : reader.GetInt64(6),
                    EnumWire<RunResult>.Parse(reader.GetString(7)),
                    EnumWire<DetectionConfidence>.Parse(reader.GetString(8)),
                    reader.GetInt32(9) == 1,
                    reader.GetInt32(10) == 1,
                    EnumWire<Region>.Parse(reader.GetString(11)),
                    UtcTimestamp.Parse(reader.GetString(12)),
                    reader.GetInt32(13) == 1,
                    reader.IsDBNull(14) ? null : UtcTimestamp.Parse(reader.GetString(14)),
                    reader.IsDBNull(15) ? null : reader.GetInt32(15),
                    reader.GetInt32(16) == 1,
                    reader.IsDBNull(17) ? null : reader.GetInt32(17) == 1,
                    EnumWire<RunSource>.Parse(reader.GetString(18))));
            }

            return (IReadOnlyList<StatRow>)rows;
        });
    }

    private static ResultStatistics BuildBreakdown(IReadOnlyList<StatRow> rows)
    {
        var counts = new Dictionary<RunResult, (int Total, int Attempts)>();
        foreach (var row in rows)
        {
            var (total, attempts) = counts.GetValueOrDefault(row.Result);
            counts[row.Result] = (total + 1, attempts + (IsAttempt(row) ? 1 : 0));
        }

        var attemptCount = counts.Values.Sum(count => count.Attempts);
        var buckets = Enum.GetValues<RunResult>()
            .Select(result =>
            {
                var (total, attempts) = counts.GetValueOrDefault(result);
                var share = result == RunResult.CancelledBeforeEntry ? null : Ratio(attempts, attemptCount);
                return new ResultBucket(result, total, share);
            })
            .ToArray();
        return new ResultStatistics(attemptCount, buckets);
    }

    /// <summary>
    /// A run the player actually entered: one with an entry time, or one whose result says it was
    /// entered. An imported or hand-entered record may have no recalled times, and since 2026-10-21
    /// neither need a capture the player corrected (docs/manual-correction.md §7), so its known result
    /// stands in for them (docs/statistics-definitions.md §2). The capture itself never ends a run it
    /// did not see entered with any result but CANCELLED_BEFORE_ENTRY or UNKNOWN, so only a person's
    /// correction reaches the second half for one; every completion is then an attempt, and the
    /// completion rate cannot exceed 1 (audit 2026-11-03 D1-2).
    /// </summary>
    private static bool IsAttempt(StatRow row) =>
        // A legacy cancellation can still carry a stale entry timestamp.
        row.Result != RunResult.CancelledBeforeEntry &&
        (row.EnteredAtUtc is not null || row.Result != RunResult.Unknown);

    /// <summary>An attempt whose duty was already under way when the player entered it.</summary>
    private static bool JoinedInProgress(StatRow row) => IsAttempt(row) && row.JoinedInProgress == true;

    private static double? AverageDuration(IEnumerable<StatRow> rows)
    {
        var values = rows
            .Where(row => row.Result == RunResult.Completed &&
                          row.DurationMs is >= 0 &&
                          row.EnteredAtUtc is not null &&
                          row.EndedAtUtc is not null &&
                          row.EnteredAtUtc <= row.EndedAtUtc)
            .Select(row => (double)row.DurationMs!.Value)
            .ToArray();
        return values.Length == 0 ? null : values.Average();
    }

    private static double? Ratio(int numerator, int denominator) =>
        denominator == 0 ? null : (double)numerator / denominator;

    private sealed record StatRow(
        int? ContentId,
        int? JobId,
        string? DutyName,
        string? DutyCategory,
        DateTimeOffset? EnteredAtUtc,
        DateTimeOffset? EndedAtUtc,
        long? DurationMs,
        RunResult Result,
        DetectionConfidence Confidence,
        bool ContributesToGoal,
        bool ManuallyCorrected,
        Region Region,
        DateTimeOffset UpdatedAtUtc,
        bool PendingReview,
        DateTimeOffset? MatchedAtUtc,
        int? TerritoryId,
        bool ImportedHistory,
        bool? JoinedInProgress,
        RunSource Source);
}
