using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Reference;

namespace MentorRecorder.Collector.UnitTests;

public sealed class ReferenceCatalogTests
{
    [Fact]
    public void BundledTraditionalDutiesIncludeCurrentAndRetiredTrials()
    {
        var duties = DutyCatalog.Default;
        Assert.Equal(1061, duties.FindByName("永恆黑暗殲滅戰", Region.Tc)?.ContentId);
        Assert.Equal(1296, duties.Find(1062, Region.Tc)?.TerritoryId);
        Assert.Equal(24, duties.Find(1058, Region.Tc)?.PartySize);
        Assert.Equal("幻 青龍征魂戰", duties.NameOf(1042, Region.Tc));
        Assert.Equal("幻 朱雀征魂戰", duties.NameOf(1029, Region.Tc));
        Assert.Null(duties.FindByName("濱海戰場", Region.Tc));
    }

    [Fact]
    public void TraditionalCataloguesKeepNativeTerritoriesAndNeverBorrowKnownRegionRows()
    {
        var duties = DutyCatalog.Compose(new[]
        {
            DutyCatalog.ParseDocument("""
                {"schema_version":1,"region":"CN","duties":[
                 {"content_id":1,"territory_id":11,"localized_name":"CN duty"},
                 {"content_id":2,"territory_id":12,"localized_name":"Only CN"}]}
                """),
            DutyCatalog.ParseDocument("""
                {"schema_version":1,"region":"TC","duties":[
                 {"content_id":1,"territory_id":111,"localized_name":"TC duty"}]}
                """),
        });
        Assert.Equal(111, duties.Find(1, Region.Tc)!.TerritoryId);
        Assert.Equal("TC duty", duties.FindByTerritory(111, Region.Tc)!.LocalizedName);
        Assert.Null(duties.FindByTerritory(11, Region.Tc));
        Assert.Null(duties.Find(2, Region.Tc));
        Assert.Null(duties.FindByName("Only CN", Region.Tc));
        Assert.Equal(new[] { 11, 111 }, duties.UniqueTerritoriesOf(1));
        Assert.Equal(new[] { 111 }, duties.UniqueTerritoriesOf(1, Region.Tc));
        Assert.Equal(new[] { 11 }, duties.UniqueTerritoriesOf(1, Region.Cn));

        var roulettes = RouletteCatalog.Compose(new[]
        {
            RouletteCatalog.ParseDocument("""
                {"schema_version":1,"region":"CN","roulettes":[
                 {"roulette_id":1,"localized_name":"Only CN"}]}
                """),
            RouletteCatalog.ParseDocument("""
                {"schema_version":1,"region":"TC","roulettes":[
                 {"roulette_id":2,"localized_name":"TC roulette"}]}
                """),
        });
        Assert.Equal("TC roulette", roulettes.NameOf(2, Region.Tc));
        Assert.Null(roulettes.NameOf(1, Region.Tc));
        Assert.Null(roulettes.NameOf(2, Region.Cn));
    }

    [Fact]
    public void DefaultJobCatalog_MapsKnownAndUnknownJobs()
    {
        var catalog = JobCatalog.Default;

        Assert.True(catalog.Count >= 40);
        Assert.Equal("骑士", catalog.NameOf(19));
        Assert.Equal(Role.Tank, catalog.RoleOf(19));
        Assert.Equal("未知", catalog.NameOf(999999));
        Assert.Equal(Role.Unknown, catalog.RoleOf(null));
    }

    [Fact]
    public void ParseJobCatalog_RejectsDuplicateIds()
    {
        const string json = """
            {"version":1,"jobs":[
              {"job_id":19,"abbreviation":"PLD","name_en":"paladin","name_zh":"骑士","role":"坦克"},
              {"job_id":19,"abbreviation":"XXX","name_en":"duplicate","name_zh":"重复","role":"其他"}
            ]}
            """;

        Assert.Throws<InvalidDataException>(() => JobCatalog.Parse(json));
    }

    [Fact]
    public void DefaultDutyCatalog_LoadsSyntheticSampleAndFallsBackToUnknown()
    {
        var catalog = DutyCatalog.Default;

        var known = catalog.Find(900001, Region.Cn);
        Assert.NotNull(known);
        Assert.Equal("样例迷宫挑战 A", known.LocalizedName);
        Assert.True(known.IsSyntheticSample);
        Assert.Equal(DutyCatalog.UnknownDutyName, catalog.NameOf(null, Region.Cn));
        Assert.Null(catalog.Find(900005, Region.Cn));
    }

    /// <summary>
    /// Territory lookup turns the CN territory announcement into a duty name. Both of its
    /// cases are pinned: a territory that hosts one duty, and one of the 21 CN territories
    /// that host several (docs/state-machine.md section 3.11).
    /// </summary>
    [Fact]
    public void DefaultDutyCatalog_ResolvesATerritoryToADuty()
    {
        var catalog = DutyCatalog.Default;

        var unique = catalog.FindByTerritory(1036, Region.Cn);
        Assert.NotNull(unique);
        Assert.Equal(4, unique.ContentId);
        Assert.Equal("天然要害沙斯塔夏溶洞", unique.LocalizedName);

        // Territory 792 carries nine numbered stages that all share one name, so the lowest
        // content id is both the stable choice and the right name.
        var shared = catalog.FindByTerritory(792, Region.Cn);
        Assert.NotNull(shared);
        Assert.Equal(600, shared.ContentId);
        Assert.Equal("虚景跳跳乐大挑战", shared.LocalizedName);

        Assert.Null(catalog.FindByTerritory(null, Region.Cn));
        Assert.Null(catalog.FindByTerritory(7_000_001, Region.Cn));
    }

    /// <summary>
    /// The identity lookup answers only where the territory answers alone. Territory 1036 is
    /// 天然要害沙斯塔夏溶洞 and nothing else; 792 hosts nine stages, so as an identity it is
    /// no answer at all, whatever name the display lookup settles on.
    /// </summary>
    [Fact]
    public void DefaultDutyCatalog_TreatsOnlyAnUnsharedTerritoryAsAnIdentity()
    {
        var catalog = DutyCatalog.Default;

        Assert.Equal(4, catalog.FindUniqueByTerritory(1036, Region.Cn)!.ContentId);
        Assert.Null(catalog.FindUniqueByTerritory(792, Region.Cn));
        Assert.Null(catalog.FindUniqueByTerritory(null, Region.Cn));
        Assert.Null(catalog.FindUniqueByTerritory(7_000_001, Region.Cn));
        Assert.Equal(4, catalog.FindUniqueByTerritory(1036, Region.Unknown)!.ContentId);
        Assert.Null(catalog.FindUniqueByTerritory(792, Region.Unknown));

        // The reverse direction feeds the content-id filter: the duty's own territory when it
        // is unshared, nothing for a stage on a shared map.
        Assert.Equal(new[] { 1036 }, catalog.UniqueTerritoriesOf(4));
        Assert.Empty(catalog.UniqueTerritoriesOf(600));
        Assert.Empty(catalog.UniqueTerritoriesOf(7_000_001));
    }

    /// <summary>
    /// Review finding L-10. A mapping from another service that happens to share a content id
    /// is not evidence about this one, so a CN record must not pick up an international name
    /// just because the CN reference file lags behind.
    /// </summary>
    [Fact]
    public void DutyCatalog_DoesNotFallBackToAnotherRegion()
    {
        var catalog = DutyCatalog.Compose(new[]
        {
            DutyCatalog.ParseDocument("""
                {"schema_version":1,"region":"GLOBAL","data_version":"2026-09-04","duties":[
                  {"content_id":4242,"territory_id":9042,"localized_name":"Global Only","enabled":true}
                ]}
                """),
            DutyCatalog.ParseDocument("""
                {"schema_version":1,"region":"CN","data_version":"2026-09-04","duties":[
                  {"content_id":11,"territory_id":9011,"localized_name":"国服副本","enabled":true}
                ]}
                """),
        });

        Assert.Null(catalog.Find(4242, Region.Cn));
        Assert.Null(catalog.FindByTerritory(9042, Region.Cn));
        Assert.Equal(DutyCatalog.UnknownDutyName, catalog.NameOf(4242, Region.Cn));

        Assert.Equal("Global Only", catalog.Find(4242, Region.Global)!.LocalizedName);
        Assert.Equal("国服副本", catalog.Find(11, Region.Cn)!.LocalizedName);
        Assert.Null(catalog.Find(11, Region.Global));
    }

    /// <summary>
    /// UNKNOWN is the absence of a region -- what a hand-entered run carries when the user
    /// never said which client they play -- so any installed mapping is still the best answer.
    /// </summary>
    [Fact]
    public void DutyCatalog_StillAnswersForTheUnknownRegion()
    {
        var catalog = DutyCatalog.Compose(new[]
        {
            DutyCatalog.ParseDocument("""
                {"schema_version":1,"region":"CN","data_version":"2026-09-04","duties":[
                  {"content_id":11,"territory_id":9011,"localized_name":"国服副本","enabled":true}
                ]}
                """),
        });

        Assert.Equal("国服副本", catalog.Find(11, Region.Unknown)!.LocalizedName);
        Assert.Equal("国服副本", catalog.FindByTerritory(9011, Region.Unknown)!.LocalizedName);
    }

    [Fact]
    public void ParseDutyCatalog_RejectsDuplicateContentIds()
    {
        const string json = """
            {"schema_version":1,"region":"CN","language":"zh-Hans","duties":[
              {"content_id":1,"localized_name":"A","duty_category":"迷宫挑战","enabled":true},
              {"content_id":1,"localized_name":"B","duty_category":"讨伐战","enabled":true}
            ]}
            """;

        Assert.Throws<InvalidDataException>(() => DutyCatalog.Parse(json));
    }

    [Fact]
    public void DefaultRouletteCatalog_MapsKnownAndUnknownRoulettesPerRegion()
    {
        var catalog = RouletteCatalog.Default;

        Assert.True(catalog.IsKnown(1, Region.Cn));
        Assert.Equal("练级迷宫", catalog.NameOf(1, Region.Cn));
        Assert.Equal("Leveling", catalog.NameOf(1, Region.Global));

        Assert.False(catalog.IsKnown(999, Region.Cn));
        Assert.Null(catalog.NameOf(999, Region.Cn));
        Assert.Equal(RouletteCatalog.UnknownRouletteName, catalog.DisplayName(999, Region.Cn));
        Assert.Equal(RouletteCatalog.UnknownRouletteName, catalog.DisplayName(null, Region.Cn));
    }

    /// <summary>
    /// Pins every CN roulette id from the CSV cited in
    /// protocol-profiles/cn/cn.2026.08.05.json's provenance, including the two that are easy
    /// to get wrong: 9 (mentor, never observed as a popup) and 17 (the second main-scenario
    /// roulette, easily confused with 3).
    /// </summary>
    [Fact]
    public void DefaultRouletteCatalog_KnownIdsCoverAllTenCnRoulettes()
    {
        var catalog = RouletteCatalog.Default;

        Assert.Equal(new[] { 1, 2, 3, 4, 5, 6, 8, 9, 15, 17 }, catalog.KnownIds(Region.Cn));
        Assert.Equal("指导者任务", catalog.NameOf(9, Region.Cn));
        // The names must be the ones the client sends, not the CSV's row order. Ids 5, 6, 8
        // and 17 are easy to transpose, and a transposition mislabels a player's own runs.
        Assert.Equal("大型任务", catalog.NameOf(17, Region.Cn));
        Assert.Equal("顶级迷宫", catalog.NameOf(5, Region.Cn));
        Assert.Equal("满级迷宫", catalog.NameOf(8, Region.Cn));
        Assert.Equal("讨伐歼灭战", catalog.NameOf(6, Region.Cn));
        Assert.Equal("团队任务", catalog.NameOf(15, Region.Cn));
    }

    /// <summary>
    /// A roulette id means the same roulette in every shipped table. The English and Traditional
    /// Chinese names of each id in data/i18n/game-names.*.json come from the clients' own
    /// ContentRoulette text, so the GLOBAL table must carry exactly the <c>en</c> name of each id
    /// and the TC table must name the same roulette as the <c>zh-TW</c> entry. The GLOBAL table
    /// once had 15 (Alliance Raids) and 17 (Normal Raids) the other way round, which labelled a
    /// Global tester's calibration queue line with the roulette they had not queued.
    /// </summary>
    [Fact]
    public void ShippedRouletteTablesAgreeWithTheClientNamesOfEachId()
    {
        var names = GameNameRoulettes();
        var catalog = RouletteCatalog.Default;

        Assert.Equal(
            names.Keys.Order().ToArray(),
            catalog.KnownIds(Region.Cn));
        Assert.Equal(catalog.KnownIds(Region.Cn), catalog.KnownIds(Region.Global));
        foreach (var id in catalog.KnownIds(Region.Global))
        {
            Assert.True(
                names[id]["en"] == catalog.NameOf(id, Region.Global),
                $"GLOBAL roulette {id}: table says {catalog.NameOf(id, Region.Global)}, client text is {names[id]["en"]}");
        }

        foreach (var (id, translations) in names)
        {
            var tc = catalog.NameOf(id, Region.Tc);
            Assert.True(
                tc is not null && (tc == translations["zh-TW"] || tc.EndsWith("：" + translations["zh-TW"], StringComparison.Ordinal)),
                $"TC roulette {id}: table says {tc ?? "nothing"}, client text is {translations["zh-TW"]}");
        }

        Assert.Equal("Alliance Raids", catalog.NameOf(15, Region.Global));
        Assert.Equal("Normal Raids", catalog.NameOf(17, Region.Global));
    }

    private static Dictionary<int, Dictionary<string, string>> GameNameRoulettes()
    {
        var data = Path.GetDirectoryName(Path.GetDirectoryName(RepositoryFiles.Find("data", "roulettes", "cn.json")))!;
        var path = Directory
            .GetFiles(Path.Combine(data, "i18n"), "game-names.*.json")
            .Order(StringComparer.Ordinal)
            .Last();
        var roulettes = System.Text.Json.Nodes.JsonNode.Parse(File.ReadAllText(path))!["roulettes"]!.AsObject();
        return roulettes.ToDictionary(
            entry => int.Parse(entry.Key, System.Globalization.CultureInfo.InvariantCulture),
            entry => entry.Value!.AsObject().ToDictionary(
                name => name.Key,
                name => name.Value!.GetValue<string>(),
                StringComparer.Ordinal));
    }

    /// <summary>
    /// Mirrors <see cref="DutyCatalog_DoesNotFallBackToAnotherRegion"/> (review finding L-10):
    /// a roulette id that only the other region's table happens to know is not evidence about
    /// this region, so the lookup must stay inside the requested region.
    /// </summary>
    [Fact]
    public void RouletteCatalog_DoesNotFallBackToAnotherRegion()
    {
        var catalog = RouletteCatalog.Compose(new[]
        {
            RouletteCatalog.ParseDocument("""
                {"schema_version":1,"region":"GLOBAL","roulettes":[
                  {"roulette_id":42,"localized_name":"Global Only","enabled":true}
                ]}
                """),
            RouletteCatalog.ParseDocument("""
                {"schema_version":1,"region":"CN","roulettes":[
                  {"roulette_id":1,"localized_name":"练级迷宫","enabled":true}
                ]}
                """),
        });

        Assert.Null(catalog.NameOf(42, Region.Cn));
        Assert.Equal("Global Only", catalog.NameOf(42, Region.Global));
        Assert.Null(catalog.NameOf(1, Region.Global));
    }

    /// <summary>
    /// UNKNOWN is the absence of a region, not one of them, so any installed mapping is still
    /// the best available answer -- same rule as <see cref="DutyCatalog_StillAnswersForTheUnknownRegion"/>.
    /// </summary>
    [Fact]
    public void RouletteCatalog_StillAnswersForTheUnknownRegion()
    {
        var catalog = RouletteCatalog.Compose(new[]
        {
            RouletteCatalog.ParseDocument("""
                {"schema_version":1,"region":"CN","roulettes":[
                  {"roulette_id":1,"localized_name":"练级迷宫","enabled":true}
                ]}
                """),
        });

        Assert.Equal("练级迷宫", catalog.NameOf(1, Region.Unknown));
    }

    /// <summary>A duplicate id, an empty name, an unsupported schema and an unknown region are each refused.</summary>
    [Theory]
    [InlineData("duplicate id", """
        {"schema_version":1,"region":"CN","roulettes":[
          {"roulette_id":1,"localized_name":"A","enabled":true},
          {"roulette_id":1,"localized_name":"B","enabled":true}
        ]}
        """)]
    [InlineData("empty name", """
        {"schema_version":1,"region":"CN","roulettes":[
          {"roulette_id":1,"localized_name":"","enabled":true}
        ]}
        """)]
    [InlineData("schema 2", """{"schema_version":2,"region":"CN","roulettes":[]}""")]
    [InlineData("unknown region", """{"schema_version":1,"region":"NOWHERE","roulettes":[]}""")]
    public void ParseRouletteCatalog_RefusesAnUnusableDocument(string refusal, string json)
    {
        var error = Record.Exception(() => RouletteCatalog.Parse(json));

        Assert.True(error?.GetType() == typeof(InvalidDataException), refusal + ": " + (error?.GetType().Name ?? "accepted"));
    }

    [Fact]
    public void ParseRouletteCatalog_SkipsDisabledRows()
    {
        const string json = """
            {"schema_version":1,"region":"CN","roulettes":[
              {"roulette_id":1,"localized_name":"停用项","enabled":false}
            ]}
            """;

        var catalog = RouletteCatalog.Parse(json);

        Assert.False(catalog.IsKnown(1, Region.Cn));
        Assert.Empty(catalog.KnownIds(Region.Cn));
    }
}
