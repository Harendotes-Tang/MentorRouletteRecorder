using MentorRecorder.Collector.Domain;

namespace MentorRecorder.Collector.Reference;

/// <summary>
/// Derives the effective display category from preferred catalogue facts without
/// changing stored history or the catalogue's raw category. Identity and SQL membership
/// use the same regional indexes, so UNKNOWN cannot silently choose a conflicting service.
/// </summary>
public sealed class DutyCategoryProjection
{
    /// <summary>Raw category shared by standard eight- and twenty-four-player raids.</summary>
    public const string RaidCategory = "大型任务";

    /// <summary>Display category for the standard twenty-four-player raids.</summary>
    public const string AllianceCategory = "团队任务";

    private readonly IReadOnlyDictionary<(Region Region, int Id), DutyInfo> _content;
    private readonly IReadOnlyDictionary<(Region Region, int Id), DutyInfo> _territories;

    internal DutyCategoryProjection(IEnumerable<DutyInfo> preferredRows)
    {
        var rows = preferredRows.ToArray();
        var content = new Dictionary<(Region, int), DutyInfo>();
        var territories = new Dictionary<(Region, int), DutyInfo>();
        foreach (var row in rows) content[(row.Region, row.ContentId)] = row;
        foreach (var group in rows.Where(row => row.TerritoryId.HasValue)
                     .GroupBy(row => (row.Region, row.TerritoryId!.Value)))
        {
            if (group.Select(row => row.ContentId).Distinct().Count() == 1)
                territories[group.Key] = group.First();
        }

        // UNKNOWN means no service was recorded. Every installed service which knows the
        // identity must agree on the raw category and party size; names may be translated.
        foreach (var group in rows.GroupBy(row => row.ContentId))
        {
            if (Consistent(group)) content[(Region.Unknown, group.Key)] = Representative(group);
            else content.Remove((Region.Unknown, group.Key));
        }
        foreach (var group in rows.Where(row => row.TerritoryId.HasValue).GroupBy(row => row.TerritoryId!.Value))
        {
            if (Consistent(group)) territories[(Region.Unknown, group.Key)] = Representative(group);
            else territories.Remove((Region.Unknown, group.Key));
        }
        _content = content;
        _territories = territories;
    }

    /// <summary>
    /// Returns the effective category. Explicit custom categories are preserved. An observed
    /// content id, even an unknown one, prevents territory fallback; territory-only evidence
    /// must identify exactly one duty in the applicable service(s).
    /// </summary>
    public string? Resolve(string? recordedCategory, int? contentId, int? territoryId, Region region)
    {
        if (!string.IsNullOrWhiteSpace(recordedCategory) && recordedCategory != RaidCategory)
            return recordedCategory;
        var index = contentId.HasValue ? _content : _territories;
        var id = contentId ?? territoryId;
        if (id is not { } key || !index.TryGetValue((region, key), out var duty))
            return recordedCategory;
        return Project(duty, recordedCategory);
    }

    /// <summary>Content identities that resolve to standard alliance raids in one service.</summary>
    public IReadOnlyList<int> AllianceContentIds(Region region) => Members(_content, region, IsAlliance);

    /// <summary>Unambiguous territory identities that resolve to alliance raids in one service.</summary>
    public IReadOnlyList<int> AllianceTerritoryIds(Region region) => Members(_territories, region, IsAlliance);

    /// <summary>Identities whose missing recorded category projects into the requested set.</summary>
    internal (IReadOnlyList<int> Content, IReadOnlyList<int> Territories) MissingCategoryMatches(
        Region region, IReadOnlySet<string> categories)
    {
        bool Matches(DutyInfo duty) => Project(duty, null) is { } category && categories.Contains(category);
        return (Members(_content, region, Matches), Members(_territories, region, Matches));
    }

    private static IReadOnlyList<int> Members(IReadOnlyDictionary<(Region Region, int Id), DutyInfo> index,
        Region region, Func<DutyInfo, bool> matches) =>
        index.Where(pair => pair.Key.Region == region && matches(pair.Value))
            .Select(pair => pair.Key.Id).OrderBy(id => id).ToArray();

    private static bool IsAlliance(DutyInfo duty) => duty.PartySize == 24 && duty.DutyCategory == RaidCategory;

    private static string? Project(DutyInfo duty, string? recordedCategory)
    {
        if (IsAlliance(duty)) return AllianceCategory;
        return string.IsNullOrWhiteSpace(recordedCategory) ? duty.DutyCategory : recordedCategory;
    }

    /// <summary>
    /// Whether the regions that know an identity agree on it. A missing party size is no information rather than
    /// a disagreement (the TC table has none; audit 2026-11-03 H2-2), so only the sizes the rows do carry must agree.
    /// </summary>
    private static bool Consistent(IEnumerable<DutyInfo> candidates)
    {
        var first = candidates.First();
        return candidates.All(row => row.ContentId == first.ContentId && row.DutyCategory == first.DutyCategory)
            && candidates.Where(row => row.PartySize is not null).Select(row => row.PartySize).Distinct().Count() <= 1;
    }

    /// <summary>The row that speaks for a consistent group: one that carries a party size when any does.</summary>
    private static DutyInfo Representative(IEnumerable<DutyInfo> candidates) =>
        candidates.FirstOrDefault(row => row.PartySize is not null) ?? candidates.First();
}
