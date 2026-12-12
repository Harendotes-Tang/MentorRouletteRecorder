using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Domain.Queries;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.Ipc;

/// <summary>
/// One ordered, multi-page ranking per dispatcher and table. Only the aggregate and its digest
/// are shared across pipe requests. Each response gets fresh JSON nodes for the requested slice.
/// </summary>
internal sealed class StatisticsPageCache<T>(SqliteDatabase database, IClock clock)
{
    private static readonly TimeSpan Lifetime = TimeSpan.FromSeconds(10);
    private sealed record Entry(
        (long Local, long External) Version, TimeZoneInfo Zone, string FilterHash, StatsSort Sort,
        TimeSpan Created, IReadOnlyList<T> Rows, string SnapshotId);

    private Entry? _last;

    internal (JsonObject Page, int Total) Page(
        RunFilter? filter, PageRequest paging, StatsSort sort,
        Func<TimeZoneInfo, IReadOnlyList<T>> order, Func<T, JsonObject> render)
    {
        var zone = DisplayTimeZone.Current;
        // Take the version BEFORE the read. A commit during aggregation may prevent reuse
        // on the next request, but can never label older rows with a newer version.
        var version = database.TryGetChangeVersion();
        // RunFilter's arrays use reference equality. Compare values across separate IPC parses.
        var filterHash = version is null ? null : Digest(filter ?? RunFilter.Empty);
        var cached = Volatile.Read(ref _last);
        IReadOnlyList<T> rows;
        string? snapshotId;
        if (cached is not null && version is { } current && current == cached.Version && ReferenceEquals(zone, cached.Zone)
            && cached.FilterHash == filterHash && cached.Sort == sort && clock.Elapsed - cached.Created < Lifetime)
        {
            rows = cached.Rows;
            snapshotId = cached.SnapshotId;
        }
        else
        {
            rows = order(zone);
            snapshotId = rows.Count > paging.PageSize ? Digest(rows) : null;
            if (version is { } before && filterHash is not null && snapshotId is not null)
                Volatile.Write(ref _last, new Entry(before, zone, filterHash, sort, clock.Elapsed, rows, snapshotId));
        }

        var items = new JsonArray();
        // A valid page can be far beyond Int32 offsets. Check before casting.
        var offset = ((long)paging.Page - 1) * paging.PageSize;
        if (offset < rows.Count)
        {
            foreach (var row in rows.Skip((int)offset).Take(paging.PageSize))
                items.Add(render(row));
        }

        var page = Wire.PagedItems(items, paging.Page, paging.PageSize, rows.Count);
        if (rows.Count > paging.PageSize) page["snapshot_id"] = snapshotId;
        return (page, rows.Count);
    }

    private static string Digest<TValue>(TValue value) =>
        Convert.ToHexString(SHA256.HashData(JsonSerializer.SerializeToUtf8Bytes(value)));
}
