using System.Reflection;
using System.Text.Json;
using System.Text.Json.Serialization;
using MentorRecorder.Collector.Domain;

namespace MentorRecorder.Collector.Reference;

/// <summary>One locally maintained display mapping for a duty.</summary>
/// <param name="ContentId">Stable content id used for aggregation.</param>
/// <param name="TerritoryId">Territory id, when supplied by the reference file.</param>
/// <param name="LocalizedName">Localized display name.</param>
/// <param name="DutyCategory">Localized category.</param>
/// <param name="Region">Region whose mapping supplied this row.</param>
/// <param name="IsSyntheticSample">True when this is test/sample data, never protocol evidence.</param>
/// <param name="PartySize">Reference party size, or null when the source does not supply it.</param>
/// <param name="PreferredForNameMatching">Audited preference used only when inferring an id from an exact name.</param>
public sealed record DutyInfo(
    int ContentId,
    int? TerritoryId,
    string LocalizedName,
    string? DutyCategory,
    Region Region,
    bool IsSyntheticSample,
    int? PartySize = null,
    bool PreferredForNameMatching = false);

/// <summary>One versioned reference document, as loaded from a file or an embedded resource.</summary>
/// <param name="Region">Region the document is for.</param>
/// <param name="DataVersion">Version label; files are named <c>&lt;region&gt;.&lt;version&gt;.json</c>.</param>
/// <param name="IsSample">True for a synthetic sample, which is always ranked last.</param>
/// <param name="Rows">Enabled rows, keyed by content id.</param>
public sealed record DutyDocument(
    Region Region,
    string DataVersion,
    bool IsSample,
    IReadOnlyDictionary<int, DutyInfo> Rows);

/// <summary>
/// Loads embedded duty display mappings. These mappings are presentation-only: they never
/// identify a roulette and never make a protocol profile usable.
///
/// The files are versioned per region (<c>cn.2026-09-04.json</c>,
/// <c>global.2026-09-04.json</c>, …). A lookup asks for a region and a data version; when
/// that exact version is not installed the newest one for the region is used instead, and a
/// content id that no installed version knows becomes <see cref="UnknownDutyName"/> rather
/// than a guess. Synthetic samples always rank below real data, so adding a sample file can
/// never shadow a real name.
/// </summary>
public sealed class DutyCatalog
{
    /// <summary>Display name for a null or unmapped content id.</summary>
    public const string UnknownDutyName = "未知副本";

    private const string ResourcePrefix = "MentorRecorder.Collector.Data.Duties.";
    /// <summary>
    /// The order an UNKNOWN lookup tries the named regions in: CN first, as every region-less record was a CN one
    /// before schema 12, then GLOBAL, then TC. Ranking by data version put the TC table first once it was installed,
    /// which changed the territory - and with it the import fingerprint - of rows 1.8.0 had stored (audit 2026-11-03 H2-3).
    /// </summary>
    private static readonly Region[] UnknownFallbackOrder = { Region.Cn, Region.Global, Region.Tc };
    private readonly IReadOnlyDictionary<(Region Region, int ContentId), DutyInfo> _byKey;
    private readonly IReadOnlyDictionary<(Region Region, int TerritoryId), DutyInfo> _byTerritory;
    private readonly IReadOnlySet<(Region Region, int TerritoryId)> _sharedTerritories;

    private DutyCatalog(
        IReadOnlyDictionary<(Region, int), DutyInfo> byKey,
        IReadOnlyList<DutyDocument> documents)
    {
        _byKey = byKey;
        (_byTerritory, _sharedTerritories) = IndexByTerritory(byKey.Values);
        Categories = new DutyCategoryProjection(byKey.Values);
        Documents = documents;
    }

    /// <summary>An empty mapping that always falls back to unknown.</summary>
    public static DutyCatalog Empty { get; } =
        new(new Dictionary<(Region, int), DutyInfo>(), Array.Empty<DutyDocument>());

    /// <summary>Every embedded document, most preferred first within each region.</summary>
    public static IReadOnlyList<DutyDocument> EmbeddedDocuments { get; } = LoadEmbeddedDocuments();

    /// <summary>The best installed mapping for every region.</summary>
    public static DutyCatalog Default { get; } = Compose(EmbeddedDocuments);

    /// <summary>Number of enabled mappings.</summary>
    public int Count => _byKey.Count;

    /// <summary>Documents that make up this catalogue, most preferred first.</summary>
    public IReadOnlyList<DutyDocument> Documents { get; }

    /// <summary>Read-only category projection over the preferred regional reference rows.</summary>
    public DutyCategoryProjection Categories { get; }

    /// <summary>
    /// Builds a catalogue for one region and data version: the exact version when it is
    /// installed, otherwise the newest one available for that region.
    /// </summary>
    /// <param name="region">Region to load.</param>
    /// <param name="dataVersion">Requested version label, or null for the newest.</param>
    public static DutyCatalog LoadFor(Region region, string? dataVersion) =>
        LoadFor(EmbeddedDocuments, region, dataVersion);

    /// <summary>Builds a catalogue for one region out of an explicit set of documents.</summary>
    /// <param name="documents">Documents to choose from.</param>
    /// <param name="region">Region to load.</param>
    /// <param name="dataVersion">Requested version label, or null for the newest.</param>
    public static DutyCatalog LoadFor(
        IReadOnlyList<DutyDocument> documents, Region region, string? dataVersion)
    {
        ArgumentNullException.ThrowIfNull(documents);
        var forRegion = Rank(documents.Where(document => document.Region == region)).ToArray();
        if (forRegion.Length == 0)
        {
            return Empty;
        }

        if (!string.IsNullOrWhiteSpace(dataVersion))
        {
            var exact = forRegion.FirstOrDefault(document =>
                string.Equals(document.DataVersion, dataVersion, StringComparison.OrdinalIgnoreCase));
            if (exact is not null)
            {
                // The requested version wins, and the remaining ones stay available underneath
                // it so a duty the new file dropped is still nameable.
                return Compose(new[] { exact }
                    .Concat(forRegion.Where(document => !ReferenceEquals(document, exact)))
                    .ToArray());
            }
        }

        return Compose(forRegion);
    }

    /// <summary>
    /// Finds an enabled mapping for one region, or null.
    ///
    /// The lookup does not fall back to another region's file: a mapping from a different
    /// service that happens to share a content id is not evidence about this one, and a CN
    /// table lagging behind the international one would otherwise give a CN record an English
    /// duty name (review finding L-10). A duty this region's file does not know keeps its id
    /// and no name, which a later reference-file version can still resolve. The one exception
    /// is UNKNOWN, which is the absence of a region rather than one of them.
    /// </summary>
    /// <param name="contentId">Content id to look up.</param>
    /// <param name="region">Region whose mapping must supply the answer.</param>
    public DutyInfo? Find(int? contentId, Region region)
    {
        if (contentId is not { } id)
        {
            return null;
        }

        if (_byKey.TryGetValue((region, id), out var exact))
        {
            return exact;
        }

        // UNKNOWN is not a service: it is what a hand-entered run carries when the user never
        // said which client they play. There is no region to stay inside, so any installed
        // mapping is an answer, taken in a fixed order rather than the newest table first.
        if (region != Region.Unknown)
        {
            return null;
        }

        foreach (var named in UnknownFallbackOrder)
        {
            if (_byKey.TryGetValue((named, id), out var row))
            {
                return row;
            }
        }

        return null;
    }

    /// <summary>
    /// Infers an identity from an exact name in the composed regional rows. A duplicate name
    /// resolves only when precisely one candidate declares an audited name preference. For
    /// UNKNOWN, every named region containing that name must independently resolve to the
    /// same id; preferences from different regions never compete with one another. The row returned
    /// for UNKNOWN is that of the first agreeing region in the UNKNOWN fallback order, so its facts
    /// (territory, category) are the ones <see cref="Find"/> gives for the id (audit 2026-11-03 H2-3).
    /// </summary>
    /// <remarks>
    /// The exact spelling is tried first. Only when no row carries it is a GLOBAL row matched loosely
    /// (<see cref="SameGlobalName"/>): the XIVAPI names start with a lowercase article and use an en dash
    /// ("the Thousand Maws of Toto–Rak"), while the game, the community and this software's own English
    /// interface write "The …" and a typed hyphen (audit 2026-11-26 H2-2). The unique-match rule is the same
    /// for both passes, so a loosely matched name that fits several duties still resolves to nothing. One
    /// exception: when the GLOBAL rows the name fits loosely include exactly one audited preference, the
    /// GLOBAL candidates are those rows even for an exact spelling, so the preference decides between names
    /// that differ only in case (audit 2026-12-06, H2-3).
    /// </remarks>
    /// <param name="name">Exact localized name; null, blank and unmatched names return null.</param>
    /// <param name="region">Region to search, or UNKNOWN when the source does not identify one.</param>
    /// <returns>The unique regional identity, or null for ambiguity or regional disagreement.</returns>
    public DutyInfo? FindByName(string? name, Region region)
    {
        if (string.IsNullOrWhiteSpace(name))
        {
            return null;
        }

        var searched = _byKey.Values.Where(row =>
            row.Region != Region.Unknown && (region == Region.Unknown || row.Region == region)).ToArray();
        var matches = searched.Where(row => string.Equals(row.LocalizedName, name, StringComparison.Ordinal)).ToArray();
        if (matches.Length == 0)
        {
            matches = LooseGlobal(searched, name);
        }
        else if (matches.Any(row => row.Region == Region.Global))
        {
            // Two GLOBAL duties whose names differ only in case ("The Gilded Araya" 69, "the Gilded Araya" 944):
            // the audited preference decides between them whichever spelling was typed (audit 2026-12-06, H2-3).
            var loose = LooseGlobal(searched, name);
            if (loose.Count(row => row.PreferredForNameMatching) == 1)
            {
                matches = matches.Where(row => row.Region != Region.Global).Concat(loose).ToArray();
            }
        }

        var resolved = new Dictionary<Region, DutyInfo>();
        foreach (var regionalMatches in matches.GroupBy(row => row.Region))
        {
            var candidates = regionalMatches.ToArray();
            var preferred = candidates.Where(row => row.PreferredForNameMatching).Take(2).ToArray();
            var candidate = candidates.Length == 1 ? candidates[0]
                : preferred.Length == 1 ? preferred[0] : null;
            if (candidate is null || resolved.Values.Any(other => other.ContentId != candidate.ContentId))
            {
                return null;
            }

            resolved[regionalMatches.Key] = candidate;
        }

        return UnknownFallbackOrder.Where(resolved.ContainsKey).Select(named => resolved[named]).FirstOrDefault()
            ?? resolved.Values.FirstOrDefault();

        static DutyInfo[] LooseGlobal(DutyInfo[] rows, string typed) =>
            rows.Where(row => row.Region == Region.Global && SameGlobalName(row.LocalizedName, typed)).ToArray();
    }

    /// <summary>
    /// True when a typed name is a GLOBAL catalogue name written another common way: letter case ignored,
    /// surrounding spaces ignored, and an en dash and a hyphen read as the same character.
    /// </summary>
    /// <param name="catalogueName">The catalogue row's name.</param>
    /// <param name="typed">The name as the source wrote it.</param>
    private static bool SameGlobalName(string catalogueName, string typed) => string.Equals(
        catalogueName.Trim().Replace('–', '-'), typed.Trim().Replace('–', '-'), StringComparison.OrdinalIgnoreCase);

    /// <summary>
    /// Finds the duty a territory belongs to, preferring the requested region.
    ///
    /// Territories are not unique: 21 of the 632 mapped CN territories host several duties,
    /// because a variant arena or a set of numbered stages shares one map. The tie is broken
    /// by the lowest content id, which is stable across reference-file versions and, for the
    /// shared-arena case, is a row whose name every duty on that territory also carries. It
    /// is still an inference from reference data rather than an observation, so the caller
    /// must not raise a run's detection confidence because of it.
    ///
    /// Like <see cref="Find"/>, the lookup stays inside the requested region, except for
    /// UNKNOWN, which is the absence of a region rather than one of them.
    /// </summary>
    /// <param name="territoryId">Territory id to look up.</param>
    /// <param name="region">Region whose mapping must supply the answer.</param>
    public DutyInfo? FindByTerritory(int? territoryId, Region region)
    {
        if (territoryId is not { } id)
        {
            return null;
        }

        if (_byTerritory.TryGetValue((region, id), out var exact))
        {
            return exact;
        }

        if (region != Region.Unknown)
        {
            return null;
        }

        // Each region's own tie-break stands; the regions are tried in the UNKNOWN fallback order (H2-3).
        foreach (var named in UnknownFallbackOrder)
        {
            if (_byTerritory.TryGetValue((named, id), out var row))
            {
                return row;
            }
        }

        return null;
    }

    /// <summary>
    /// The one duty a territory hosts, or null when it hosts several (or none). Where
    /// <see cref="FindByTerritory"/> breaks a tie to still produce a name, this refuses to:
    /// it is for callers that treat the answer as the duty's identity, such as the
    /// statistics grouping a territory-identified run together with the runs that observed
    /// the content id, and an identity must not be guessed.
    /// </summary>
    /// <param name="territoryId">Territory id to look up.</param>
    /// <param name="region">Region whose mapping must supply the answer.</param>
    public DutyInfo? FindUniqueByTerritory(int? territoryId, Region region)
    {
        if (territoryId is not { } id)
        {
            return null;
        }

        if (region != Region.Unknown)
        {
            return _sharedTerritories.Contains((region, id)) ? null : FindByTerritory(id, region);
        }

        // UNKNOWN is the absence of a region: every installed file may answer, and they must
        // all agree on a single duty for the answer to count as unique.
        var candidates = _byTerritory
            .Where(pair => pair.Key.TerritoryId == id && !_sharedTerritories.Contains(pair.Key))
            .Select(pair => pair.Value)
            .ToArray();
        return candidates.Length > 0 && candidates.All(row => row.ContentId == candidates[0].ContentId)
            && !_byTerritory.Keys.Any(key => key.TerritoryId == id && _sharedTerritories.Contains(key))
            ? candidates[0]
            : null;
    }

    /// <summary>
    /// Uses the observed id, including an unrecognised one, or a unique territory identity
    /// in the requested region. This comparison key never changes the recorded facts.
    /// </summary>
    internal int? ResolveContentId(int? contentId, int? territoryId, Region region) =>
        contentId ?? FindUniqueByTerritory(territoryId, region)?.ContentId;

    /// <summary>
    /// Territories that identify <paramref name="contentId"/> and nothing else, across every
    /// installed region file. A run that observed only such a territory is a run of this duty,
    /// which is what lets a content-id filter find it (docs/statistics-definitions.md
    /// section 10). A territory shared by several duties is never listed.
    /// </summary>
    /// <param name="contentId">Content id whose territories are wanted.</param>
    /// <param name="region">Restrict mappings to this region; null preserves the all-region lookup.</param>
    public IReadOnlyList<int> UniqueTerritoriesOf(int contentId, Region? region = null) => _byKey.Values
        .Where(row => (region is null || row.Region == region.Value) && row.ContentId == contentId && row.TerritoryId is { } territory
                      && !_sharedTerritories.Contains((row.Region, territory)))
        .Select(row => row.TerritoryId!.Value)
        .Distinct()
        .OrderBy(territory => territory)
        .ToArray();

    /// <summary>Returns the mapped name, or <see cref="UnknownDutyName"/>.</summary>
    /// <param name="contentId">Content id to look up.</param>
    /// <param name="region">Region whose mapping is preferred.</param>
    public string NameOf(int? contentId, Region region) =>
        Find(contentId, region)?.LocalizedName ?? UnknownDutyName;

    /// <summary>Parses one reference document.</summary>
    /// <param name="json">Document text.</param>
    /// <param name="dataVersion">Version label to use when the document does not declare one.</param>
    public static DutyDocument ParseDocument(string json, string? dataVersion = null)
    {
        ArgumentNullException.ThrowIfNull(json);
        var file = JsonSerializer.Deserialize<DutyFile>(json)
            ?? throw new InvalidDataException("duty catalog is empty");
        if (file.SchemaVersion != 1 || !EnumWire<Region>.TryParse(file.Region, out var region))
        {
            throw new InvalidDataException("duty catalog schema_version or region is unsupported");
        }

        var rows = new Dictionary<int, DutyInfo>();
        var everyRowIsSample = true;
        foreach (var row in file.Duties ?? Array.Empty<DutyRow>())
        {
            if (row.ContentId < 0 || string.IsNullOrWhiteSpace(row.LocalizedName))
            {
                throw new InvalidDataException("duty rows require a non-negative content_id and a name");
            }

            everyRowIsSample &= row.Sample;
            if (rows.ContainsKey(row.ContentId))
            {
                throw new InvalidDataException($"duplicate duty content_id {row.ContentId} for {file.Region}");
            }

            if (row.Enabled)
            {
                rows.Add(row.ContentId, new DutyInfo(
                    row.ContentId,
                    row.TerritoryId,
                    row.LocalizedName,
                    row.DutyCategory,
                    region,
                    row.Sample,
                    row.PartySize,
                    row.PreferredForNameMatching));
            }
        }

        return new DutyDocument(
            region,
            file.DataVersion ?? dataVersion ?? "unversioned",
            file.Sample ?? (everyRowIsSample && rows.Count > 0),
            rows);
    }

    /// <summary>Parses one reference document into a single-document catalogue.</summary>
    /// <param name="json">Document text.</param>
    public static DutyCatalog Parse(string json) => Compose(new[] { ParseDocument(json) });

    /// <summary>
    /// Merges documents in preference order: the first document that knows a content id wins,
    /// and every later one only fills gaps. That is what makes the fallback to an older
    /// version additive rather than destructive.
    /// </summary>
    /// <param name="documents">Documents, most preferred first.</param>
    public static DutyCatalog Compose(IReadOnlyList<DutyDocument> documents)
    {
        ArgumentNullException.ThrowIfNull(documents);
        var combined = new Dictionary<(Region, int), DutyInfo>();
        foreach (var document in documents)
        {
            foreach (var row in document.Rows)
            {
                combined.TryAdd((document.Region, row.Key), row.Value);
            }
        }

        BorrowPartySizes(combined);
        return new DutyCatalog(combined, documents);
    }

    /// <summary>
    /// A real row with no party size takes the one every other region's real row for the same content id
    /// gives, when they agree. The TC table is sourced without a size column, and a duty has the same party
    /// on every service; without this its alliance raids could never project as 团队任务 (audit 2026-11-03
    /// H2-2). Regions that disagree lend nothing, and synthetic samples neither lend nor borrow.
    /// </summary>
    /// <param name="rows">The composed rows, rewritten in place.</param>
    private static void BorrowPartySizes(Dictionary<(Region, int), DutyInfo> rows)
    {
        var sizes = rows.Values
            .Where(row => row.PartySize is not null && !row.IsSyntheticSample)
            .GroupBy(row => row.ContentId)
            .ToDictionary(group => group.Key, group => group.Select(row => row.PartySize!.Value).Distinct().ToArray());
        foreach (var (key, row) in rows.ToArray())
        {
            if (row.PartySize is null && !row.IsSyntheticSample
                && sizes.TryGetValue(row.ContentId, out var known) && known.Length == 1)
            {
                rows[key] = row with { PartySize = known[0] };
            }
        }
    }

    /// <summary>
    /// One duty per (region, territory), chosen by the lowest content id. Built once because
    /// the alternative -- scanning 857 rows on every duty entry -- runs on the capture thread.
    /// </summary>
    /// <param name="rows">Every enabled mapping in the catalogue.</param>
    // The index keeps one duty per territory (lowest content id, see FindByTerritory) and
    // remembers which territories had to choose, so identity lookups can refuse those.
    private static (IReadOnlyDictionary<(Region, int), DutyInfo> Index, IReadOnlySet<(Region, int)> Shared)
        IndexByTerritory(IEnumerable<DutyInfo> rows)
    {
        var index = new Dictionary<(Region, int), DutyInfo>();
        var shared = new HashSet<(Region, int)>();
        foreach (var row in rows)
        {
            if (row.TerritoryId is not { } territoryId)
            {
                continue;
            }

            var key = (row.Region, territoryId);
            if (!index.TryGetValue(key, out var existing))
            {
                index[key] = row;
                continue;
            }

            if (existing.ContentId != row.ContentId)
            {
                shared.Add(key);
            }

            if (row.ContentId < existing.ContentId)
            {
                index[key] = row;
            }
        }

        return (index, shared);
    }

    private static IEnumerable<DutyDocument> Rank(IEnumerable<DutyDocument> documents) => documents
        .OrderBy(document => document.IsSample ? 1 : 0)
        .ThenByDescending(document => document.DataVersion, StringComparer.OrdinalIgnoreCase);

    private static IReadOnlyList<DutyDocument> LoadEmbeddedDocuments()
    {
        var assembly = typeof(DutyCatalog).GetTypeInfo().Assembly;
        var documents = new List<DutyDocument>();
        foreach (var resource in assembly.GetManifestResourceNames()
                     .Where(name => name.StartsWith(ResourcePrefix, StringComparison.Ordinal) &&
                                    name.EndsWith(".json", StringComparison.Ordinal))
                     .OrderBy(name => name, StringComparer.Ordinal))
        {
            using var stream = assembly.GetManifestResourceStream(resource)
                ?? throw new InvalidDataException($"cannot open embedded duty catalog {resource}");
            using var reader = new StreamReader(stream, System.Text.Encoding.UTF8);
            documents.Add(ParseDocument(reader.ReadToEnd(), VersionFromResourceName(resource)));
        }

        return Rank(documents).ToArray();
    }

    /// <summary>
    /// Version label carried by a file name of the form <c>&lt;region&gt;.&lt;version&gt;.json</c>.
    /// </summary>
    /// <param name="resourceName">Embedded resource name or file name.</param>
    public static string VersionFromResourceName(string resourceName)
    {
        ArgumentException.ThrowIfNullOrEmpty(resourceName);
        var name = resourceName.EndsWith(".json", StringComparison.Ordinal)
            ? resourceName[..^5]
            : resourceName;
        var lastDot = name.LastIndexOf('.');
        return lastDot < 0 ? "unversioned" : name[(lastDot + 1)..];
    }

    private sealed record DutyFile
    {
        [JsonPropertyName("schema_version")]
        public int SchemaVersion { get; init; }

        [JsonPropertyName("region")]
        public string? Region { get; init; }

        [JsonPropertyName("data_version")]
        public string? DataVersion { get; init; }

        [JsonPropertyName("sample")]
        public bool? Sample { get; init; }

        [JsonPropertyName("duties")]
        public DutyRow[]? Duties { get; init; }
    }

    private sealed record DutyRow
    {
        [JsonPropertyName("content_id")]
        public int ContentId { get; init; }

        [JsonPropertyName("territory_id")]
        public int? TerritoryId { get; init; }

        [JsonPropertyName("localized_name")]
        public string? LocalizedName { get; init; }

        [JsonPropertyName("duty_category")]
        public string? DutyCategory { get; init; }

        [JsonPropertyName("party_size")]
        public int? PartySize { get; init; }

        [JsonPropertyName("preferred_for_name_matching")]
        public bool PreferredForNameMatching { get; init; }

        [JsonPropertyName("enabled")]
        public bool Enabled { get; init; } = true;

        [JsonPropertyName("sample")]
        public bool Sample { get; init; }
    }
}
