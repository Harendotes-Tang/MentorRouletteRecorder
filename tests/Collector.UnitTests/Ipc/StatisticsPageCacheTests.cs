using System.Text.Json.Nodes;
using MentorRecorder.Collector.Domain.Queries;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Ipc;

namespace MentorRecorder.Collector.UnitTests;

[Collection(DisplayTimeZoneCollection.Name)]
public sealed class StatisticsPageCacheTests : IDisposable
{
    private readonly TestDatabase _fixture = new();
    private readonly StatisticsPageCache<int> _cache;
    private int _loads;

    public StatisticsPageCacheTests() => _cache = new(_fixture.Database, _fixture.Clock);

    private JsonObject Page(int number, int size = 1, RunFilter? filter = null, StatsSort? sort = null) =>
        _cache.Page(filter, new PageRequest(number, size), sort ?? StatsSort.Default, zone =>
        {
            Assert.Same(DisplayTimeZone.Current, zone);
            ++_loads;
            return [10, 20, 30];
        }, Render).Page;

    private static JsonObject Render(int id) => new() { ["id"] = id };

    [Fact]
    public void EqualFiltersShareOneRankingAcrossPagesAndPageSizesButNeverJsonNodes()
    {
        var first = Page(1, filter: new RunFilter { ContentIds = [1, 2] });
        first["items"]![0]!["id"] = -1;
        var again = Page(1, filter: new RunFilter { ContentIds = [1, 2] });
        Assert.Equal(10, again["items"]![0]!["id"]!.GetValue<int>());
        var second = Page(2, 2, new RunFilter { ContentIds = [1, 2] });
        Assert.Equal(30, Assert.Single(second["items"]!.AsArray())!["id"]!.GetValue<int>());
        Assert.Equal(first["snapshot_id"]!.GetValue<string>(), second["snapshot_id"]!.GetValue<string>());
        Assert.Null(Page(1, 3, new RunFilter { ContentIds = [1, 2] })["snapshot_id"]);
        Assert.Equal(1, _loads);
    }

    [Fact]
    public void AFilterSortZoneOrElapsedTimeChangeRequiresANewRanking()
    {
        using var restore = DisplayTimeZone.Use("Asia/Tokyo");
        Page(1);
        var filter = new RunFilter { JobIds = [19] };
        Page(2, filter: filter);
        Assert.Equal(2, _loads);
        var sort = new StatsSort("completed_count", SortDirection.Asc);
        Page(2, filter: filter, sort: sort);
        Assert.Equal(3, _loads);
        DisplayTimeZone.Set("America/New_York");
        Page(2, filter: filter, sort: sort);
        Assert.Equal(4, _loads);
        _fixture.Clock.Elapsed += TimeSpan.FromMinutes(1);
        Page(2, filter: filter, sort: sort);
        Assert.Equal(5, _loads);
    }

    [Fact]
    public void CommitDuringAggregationCannotLabelOlderRowsWithTheNewVersion()
    {
        var stale = _cache.Page(null, new PageRequest(1, 1), StatsSort.Default, _ =>
        {
            _fixture.InsertRuns(TestDatabase.Run());
            return [10, 20];
        }, Render);
        var fresh = Page(2);
        Assert.Equal(1, _loads);
        Assert.Equal(3, fresh["page_info"]!["total"]!.GetValue<int>());
        Assert.NotEqual(stale.Page["snapshot_id"]!.GetValue<string>(), fresh["snapshot_id"]!.GetValue<string>());
    }

    [Fact]
    public async Task BusyWriterAndNestedTransactionsBypassTheCache()
    {
        Page(1);
        await _fixture.WhileTheWriterGateIsHeldAsync(() => Page(2));
        _fixture.Database.RunInTransaction(_ => { Page(2); });
        Assert.Equal(3, _loads);
    }

    public void Dispose() => _fixture.Dispose();
}
