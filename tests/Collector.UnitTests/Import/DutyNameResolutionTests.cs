using System.Text.Json.Nodes;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Import;
using MentorRecorder.Collector.Reference;
using MentorRecorder.Collector.Storage.Repositories;
using static MentorRecorder.Collector.UnitTests.ImportPreviews;

namespace MentorRecorder.Collector.UnitTests;

public sealed class DutyNameResolutionTests
{
    [Theory]
    [InlineData(null)]
    [InlineData("")]
    [InlineData(" \t ")]
    [InlineData("Missing")]
    [InlineData("unique")]
    [InlineData(" Unique ")]
    public void NamesAreExactAndBlankOrUnmatchedNamesStayUnknown(string? name)
    {
        var catalog = Parse("""
            {"content_id":1,"localized_name":"Unique"}
            """);
        Assert.Null(catalog.FindByName(name, Region.Cn));
        Assert.Null(catalog.FindByName(name, Region.Unknown));
        Assert.Equal(1, catalog.FindByName("Unique", Region.Cn)!.ContentId);
        Assert.False(catalog.Find(1, Region.Cn)!.PreferredForNameMatching);
    }

    [Fact]
    public void OnlyOneCandidateOrExactlyOneAuditedPreferenceCanResolveAName()
    {
        var unique = Parse("""
            {"content_id":1,"localized_name":"Name"}
            """);
        var ambiguous = Parse("""
            {"content_id":1,"localized_name":"Name"},
            {"content_id":2,"localized_name":"Name"}
            """);
        var preferred = Parse("""
            {"content_id":1,"localized_name":"Name"},
            {"content_id":2,"localized_name":"Name","preferred_for_name_matching":true}
            """);
        var competingPreferences = Parse("""
            {"content_id":1,"localized_name":"Name","preferred_for_name_matching":true},
            {"content_id":2,"localized_name":"Name","preferred_for_name_matching":true}
            """);
        Assert.Equal(1, unique.FindByName("Name", Region.Cn)!.ContentId);
        Assert.Null(ambiguous.FindByName("Name", Region.Cn));
        Assert.Equal(2, preferred.FindByName("Name", Region.Cn)!.ContentId);
        Assert.True(preferred.Find(2, Region.Cn)!.PreferredForNameMatching);
        Assert.Equal(1, preferred.Find(1, Region.Cn)!.ContentId);
        Assert.Equal("Name", preferred.Find(1, Region.Cn)!.LocalizedName);
        Assert.Equal(2, preferred.Count);
        Assert.Null(competingPreferences.FindByName("Name", Region.Cn));
        Assert.Null(competingPreferences.FindByName("Name", Region.Unknown));
    }

    [Fact]
    public void DisabledRowsCannotSupplyNamesOrPreferences()
    {
        var catalog = Parse("""
            {"content_id":1,"localized_name":"Name"},
            {"content_id":2,"localized_name":"Name","preferred_for_name_matching":true,"enabled":false},
            {"content_id":3,"localized_name":"Disabled","preferred_for_name_matching":true,"enabled":false}
            """);
        Assert.Equal(1, catalog.FindByName("Name", Region.Cn)!.ContentId);
        Assert.Null(catalog.FindByName("Disabled", Region.Cn));
    }

    [Fact]
    public void NameResolutionUsesComposedRowsWithoutLeakingOldNamesOrPreferences()
    {
        var newer = Document("CN", "newer", """
            {"content_id":1,"localized_name":"Name"},
            {"content_id":2,"localized_name":"Name"},
            {"content_id":4,"localized_name":"New name"}
            """);
        var older = Document("CN", "older", """
            {"content_id":1,"localized_name":"Name","preferred_for_name_matching":true},
            {"content_id":3,"localized_name":"Older fallback"},
            {"content_id":4,"localized_name":"Old name"}
            """);
        var catalog = DutyCatalog.Compose(new[] { newer, older });
        Assert.Null(catalog.FindByName("Name", Region.Cn));
        Assert.False(catalog.Find(1, Region.Cn)!.PreferredForNameMatching);
        Assert.Null(catalog.FindByName("Old name", Region.Cn));
        Assert.Equal(4, catalog.FindByName("New name", Region.Cn)!.ContentId);
        Assert.Equal(3, catalog.FindByName("Older fallback", Region.Cn)!.ContentId);
        var requested = DutyCatalog.LoadFor(new[] { newer, older }, Region.Cn, "older");
        Assert.Equal(1, requested.FindByName("Name", Region.Cn)!.ContentId);
        Assert.Null(requested.FindByName("New name", Region.Cn));
    }

    [Fact]
    public void ExplicitRegionsNeverBorrowMatchingNamesFromAnotherRegion()
    {
        var catalog = DutyCatalog.Compose(new[]
        {
            Document("CN", "v1", """
                {"content_id":1,"localized_name":"Chinese"}
                """),
            Document("GLOBAL", "v1", """
                {"content_id":2,"localized_name":"English"}
                """),
        });
        Assert.Null(catalog.FindByName("English", Region.Cn));
        Assert.Null(catalog.FindByName("Chinese", Region.Global));
        Assert.Equal(1, catalog.FindByName("Chinese", Region.Unknown)!.ContentId);
        Assert.Equal(2, catalog.FindByName("English", Region.Unknown)!.ContentId);
    }

    [Fact]
    public void UnknownRegionRequiresEachMatchingNamedRegionToResolveToTheSameIdentity()
    {
        var cn = Document("CN", "v1", """
            {"content_id":1,"localized_name":"Agree"},
            {"content_id":2,"localized_name":"Conflict"},
            {"content_id":3,"localized_name":"Unresolved elsewhere"},
            {"content_id":4,"localized_name":"Preferred elsewhere","preferred_for_name_matching":true},
            {"content_id":5,"localized_name":"Preferred elsewhere"}
            """);
        var global = Document("GLOBAL", "v1", """
            {"content_id":1,"localized_name":"Agree"},
            {"content_id":6,"localized_name":"Conflict"},
            {"content_id":3,"localized_name":"Unresolved elsewhere"},
            {"content_id":7,"localized_name":"Unresolved elsewhere"},
            {"content_id":4,"localized_name":"Preferred elsewhere"}
            """);
        var unnamed = Document("UNKNOWN", "v1", """
            {"content_id":8,"localized_name":"Agree","preferred_for_name_matching":true},
            {"content_id":9,"localized_name":"Unnamed only"}
            """);
        var catalog = DutyCatalog.Compose(new[] { cn, global, unnamed });
        Assert.Equal(1, catalog.FindByName("Agree", Region.Unknown)!.ContentId);
        Assert.Equal(4, catalog.FindByName("Preferred elsewhere", Region.Unknown)!.ContentId);
        Assert.Null(catalog.FindByName("Conflict", Region.Unknown));
        Assert.Null(catalog.FindByName("Unresolved elsewhere", Region.Unknown));
        Assert.Null(catalog.FindByName("Unnamed only", Region.Unknown));
        Assert.Equal(3, catalog.FindByName("Unresolved elsewhere", Region.Cn)!.ContentId);
    }

    [Fact]
    public void NormalizerKeepsExplicitIdentityAndSourceCandidateWhileReportingResolvedRun()
    {
        var input = new JsonObject { ["content_id"] = 69, ["duty_name"] = "阿修罗歼灭战", ["region"] = "CN" };
        var normalized = Normalize(input);
        Assert.Empty(normalized.Errors);
        Assert.Equal(69, normalized.Run!.ContentId);
        Assert.Equal(69, normalized.Input["content_id"]!.GetValue<int>());
        Assert.Equal("阿修罗歼灭战", normalized.Run.DutyName);
        Assert.Equal(69, input["content_id"]!.GetValue<int>());
    }

    [Theory]
    [InlineData("missing")]
    [InlineData("null")]
    [InlineData("\"\"")]
    public void InferredIdentityIsNotPromotedToAnExplicitSourceId(string sourceId)
    {
        var input = new JsonObject { ["duty_name"] = "水晶塔 古代人迷宫", ["region"] = "CN" };
        if (sourceId != "missing")
        {
            input["content_id"] = JsonNode.Parse(sourceId);
            input["territory_id"] = JsonNode.Parse(sourceId);
            input["duty_category"] = JsonNode.Parse(sourceId);
        }
        var normalized = Normalize(input);
        Assert.Empty(normalized.Errors);
        Assert.Equal(92, normalized.Run!.ContentId);
        Assert.Equal(sourceId != "missing", normalized.Input.ContainsKey("content_id"));
        Assert.Equal(input["content_id"]?.ToJsonString(), normalized.Input["content_id"]?.ToJsonString());
        Assert.Equal(input["territory_id"]?.ToJsonString(), normalized.Input["territory_id"]?.ToJsonString());
        Assert.Equal(input["duty_category"]?.ToJsonString(), normalized.Input["duty_category"]?.ToJsonString());
        var changed = normalized.Input.DeepClone().AsObject();
        changed["duty_name"] = "Not in the installed reference";
        var changedRun = Normalize(changed).Run!;
        Assert.Null(changedRun.ContentId);
        Assert.Null(changedRun.TerritoryId);
        Assert.Null(changedRun.DutyCategory);
    }

    [Fact]
    public void ExplicitTerritoryAndCategoryRemainSourceFactsWhenOnlyTheNameChanges()
    {
        var normalized = Normalize(new JsonObject
        {
            ["duty_name"] = "阿修罗歼灭战", ["region"] = "CN",
            ["content_id"] = null, ["territory_id"] = 123, ["duty_category"] = "人工分类",
        });
        Assert.Equal(944, normalized.Run!.ContentId);
        Assert.Equal(123, normalized.Run.TerritoryId);
        Assert.Equal("人工分类", normalized.Run.DutyCategory);
        var changed = normalized.Input.DeepClone().AsObject();
        changed["duty_name"] = "Not in the installed reference";
        var changedRun = Normalize(changed).Run!;
        Assert.Null(changedRun.ContentId);
        Assert.Equal(123, changedRun.TerritoryId);
        Assert.Equal("人工分类", changedRun.DutyCategory);
    }

    [Fact]
    public void InstalledAsuraPreferencePreservesBothCatalogIdentitiesAndRawNames()
    {
        var catalog = DutyCatalog.Default;
        Assert.Equal("阿修罗歼灭战", catalog.Find(69, Region.Cn)!.LocalizedName);
        Assert.Equal("阿修罗歼灭战", catalog.Find(944, Region.Cn)!.LocalizedName);
        Assert.False(catalog.Find(69, Region.Cn)!.PreferredForNameMatching);
        Assert.True(catalog.Find(944, Region.Cn)!.PreferredForNameMatching);
        Assert.Equal(944, catalog.FindByName("阿修罗歼灭战", Region.Cn)!.ContentId);
        Assert.Equal(944, catalog.FindByName("阿修罗歼灭战", Region.Unknown)!.ContentId);
        Assert.Null(catalog.FindByName("阿修罗歼灭战", Region.Global));
        var normalized = Normalize(new JsonObject { ["duty_name"] = "阿修罗歼灭战" });
        Assert.Equal(944, normalized.Run!.ContentId);
        Assert.Equal("阿修罗歼灭战", normalized.Run.DutyName);
        Assert.False(normalized.Input.ContainsKey("content_id"));
    }

    [Fact]
    public void OtherSixteenInstalledDuplicateGroupsRemainAmbiguousWithoutAnExplicitId()
    {
        var catalog = DutyCatalog.Default;
        var groups = catalog.Documents.SelectMany(document => document.Rows.Keys).Distinct()
            .Select(id => catalog.Find(id, Region.Cn)).OfType<DutyInfo>()
            .GroupBy(row => row.LocalizedName, StringComparer.Ordinal)
            .Where(group => group.Count() > 1 && group.Key != "阿修罗歼灭战").ToArray();
        Assert.Equal(16, groups.Length);
        foreach (var group in groups)
        {
            Assert.All(group, duty => Assert.False(duty.PreferredForNameMatching));
            Assert.Null(catalog.FindByName(group.Key, Region.Cn));
            Assert.Null(catalog.FindByName(group.Key, Region.Unknown));
            Assert.Null(Normalize(new JsonObject { ["duty_name"] = group.Key, ["region"] = "CN" }).Run!.ContentId);
        }
    }

    [Theory]
    [InlineData("TC", false, false)]
    [InlineData("TC", false, true)]
    [InlineData("TC", true, false)]
    [InlineData("TC", true, true)]
    [InlineData("UNKNOWN", false, false)]
    public void EarlierTraditionalImportsRetainTheirSourceIdentity(string region, bool explicitId, bool purged)
    {
        using var fixture = new TestDatabase();
        const string source = "tc-upgrade";
        var csv = explicitId ? "content_id,region\n1061,TC" : $"duty_name,region\n永恆黑暗殲滅戰,{region}";
        var row = RunImportSourceParser.Parse("CSV", text: csv)[0];
        var key = EarlierImports.RowKey(row);
        row.Values["source_key"] = key;
        var current = RunImportCandidateNormalizer.Normalize(row, "CSV", source, null, fixture.Clock.UtcNow).Run!;
        Assert.Equal(1061, current.ContentId);
        var old = current with
        {
            ContentId = explicitId ? 1061 : null, DutyName = explicitId ? null : current.DutyName,
            DutySource = explicitId ? current.DutySource : null, TerritoryId = null, DutyCategory = null,
        };
        var fingerprint = EarlierImports.Fingerprint("CSV", source, key, old);
        if (purged) EarlierImports.Tombstone(fixture, old.RunId, fingerprint);
        else fixture.InsertImported(old with { ImportMetadata = old.ImportMetadata! with { SourceFingerprint = fingerprint } });

        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("CSV", text: csv, sourceName: source);
        var expected = purged ? "conflict" : "duplicate";
        Assert.Equal(expected, Status(preview));
        var candidate = Row(preview)["candidate"]!.DeepClone().AsObject();
        var rechecked = service.PreviewSource("CSV", rows: new JsonArray(candidate), sourceName: source);
        Assert.Equal(expected, Status(rechecked));
        Assert.Equal(0, CommitAll(service, rechecked)["imported_count"]!.GetValue<int>());

        var supplied = candidate.DeepClone().AsObject();
        supplied["territory_id"] = 1295;
        Assert.Equal("new", Status(service.PreviewSource("CSV", rows: new JsonArray(supplied), sourceName: source)));

        // An explicit source fact must not acquire an inferred row's old fingerprint.
        var changed = candidate.DeepClone().AsObject();
        changed["content_id"] = 1061;
        changed["duty_name"] = "永恆黑暗殲滅戰";
        Assert.Equal("new", Status(service.PreviewSource("CSV", rows: new JsonArray(changed), sourceName: source)));
    }

    public static IEnumerable<object[]> EarlierAsuraImports() =>
        from legacyKey in new[] { false, true }
        from oldJobAlias in new[] { false, true }
        from purged in new[] { false, true }
        from explicitDisplayFacts in new[] { false, true }
        select new object[] { legacyKey, oldJobAlias, purged, explicitDisplayFacts };

    [Theory]
    [MemberData(nameof(EarlierAsuraImports))]
    public void EarlierUnknownAsuraImportsAndPurgeTombstonesStillMatchWithoutRewritingHistory(
        bool legacyKey, bool oldJobAlias, bool purged, bool explicitDisplayFacts)
    {
        using var fixture = new TestDatabase();
        var csv = "duty_name,job_name,source_recorded_at,region,territory_id,duty_category\n" + string.Join('\n', Enumerable.Range(1, 5)
            .Select(day => $"阿修罗歼灭战,{(oldJobAlias ? "白魔" : "骑士")},2026-10-{day:00},CN,"
                + (explicitDisplayFacts ? "123,人工分类" : ",")));
        var parsed = RunImportSourceParser.Parse("CSV", text: csv);
        var wholeFile = EarlierImports.WholeFileKey(parsed);
        var repository = new RunRepository(fixture.Database);
        var earlier = new List<MentorRun>();
        foreach (var row in parsed)
        {
            var sourceKey = EarlierImports.RowKey(row);
            row.Values["source_key"] = sourceKey;
            var current = RunImportCandidateNormalizer.Normalize(row, "CSV", "synthetic-upgrade", null, fixture.Clock.UtcNow).Run!;
            Assert.Equal(944, current.ContentId);
            // Before the audited preference neither id won; only source-supplied map/category
            // facts survived. The old alias may also name no job.
            var old = current with
            {
                ContentId = null, TerritoryId = explicitDisplayFacts ? 123 : null,
                DutyCategory = explicitDisplayFacts ? "人工分类" : null, DutySource = null,
                JobId = oldJobAlias ? null : current.JobId,
                Role = oldJobAlias ? Role.Unknown : current.Role,
            };
            var fingerprint = EarlierImports.Fingerprint("CSV", "synthetic-upgrade",
                legacyKey ? wholeFile + ":" + row.RowNumber : sourceKey, old);
            old = old with { ImportMetadata = old.ImportMetadata! with { SourceFingerprint = fingerprint } };
            earlier.Add(old);
            if (purged) EarlierImports.Tombstone(fixture, old.RunId, fingerprint);
            else fixture.InsertImported(old);
        }

        var service = new RunImportService(fixture.Database, fixture.Clock);
        var preview = service.PreviewSource("CSV", text: csv, sourceName: "synthetic-upgrade");
        Assert.All(preview["rows"]!.AsArray(), row =>
        {
            Assert.Equal(purged ? "conflict" : "duplicate", row!["status"]!.GetValue<string>());
            Assert.Equal(944, row["run"]!["content_id"]!.GetValue<int>());
        });
        // One legacy case also evicts the original file preview: each child must retain the
        // server-computed compatibility set rather than depending on that first cache entry.
        var rechecks = legacyKey && !oldJobAlias && !purged && !explicitDisplayFacts
            ? RunImportService.MaxPreviews + 1 : 2;
        for (var recheck = 0; recheck < rechecks; recheck++)
        {
            var candidates = new JsonArray(preview["rows"]!.AsArray()
                .Select(row => row!["candidate"]!.DeepClone()).ToArray());
            preview = service.PreviewSource("CSV", rows: candidates, sourceName: "synthetic-upgrade");
            Assert.All(preview["rows"]!.AsArray(), row =>
                Assert.Equal(purged ? "conflict" : "duplicate", row!["status"]!.GetValue<string>()));
        }
        var result = CommitAll(service, preview);
        Assert.Equal(0, result["imported_count"]!.GetValue<int>());
        Assert.Equal(5, result[purged ? "conflict_count" : "duplicate_count"]!.GetValue<int>());
        Assert.Equal(purged ? 0 : 5, repository.Query(null, null, 1, 20).Total);
        if (!purged)
            Assert.All(earlier, old => Assert.Equal(old, repository.Get(old.RunId)));

        // A newly explicit id is an additional source fact, not an older unknown row.
        var explicitRow = parsed[0].Values.DeepClone().AsObject();
        explicitRow["content_id"] = 69;
        var explicitPreview = service.PreviewSource("CSV", rows: new JsonArray(explicitRow), sourceName: "synthetic-upgrade");
        Assert.Equal(69, Row(explicitPreview)["run"]!["content_id"]!.GetValue<int>());
        Assert.Equal("new", Status(explicitPreview));
        // An explicit 944 has the same current facts hash as an inferred 944. It must not
        // inherit compatibility identities that erase this newly supplied source fact.
        explicitRow["content_id"] = 944;
        var explicit944 = service.PreviewSource("CSV", rows: new JsonArray(explicitRow.DeepClone()), sourceName: "synthetic-upgrade");
        Assert.Equal("new", Status(explicit944));
        var changedCandidate = Row(preview)["candidate"]!.DeepClone().AsObject();
        changedCandidate["note"] = "A newly supplied source fact";
        var changedFacts = service.PreviewSource("CSV", rows: new JsonArray(changedCandidate), sourceName: "synthetic-upgrade");
        Assert.Equal("new", Status(changedFacts));
        if (explicitDisplayFacts)
        {
            var changed = service.PreviewSource("CSV", text: csv.Replace("人工分类", "其他分类", StringComparison.Ordinal),
                sourceName: "synthetic-upgrade");
            Assert.All(changed["rows"]!.AsArray(), row => Assert.Equal("new", row!["status"]!.GetValue<string>()));
        }
        if (!purged)
        {
            // Simulate a permanent deletion after preview. Rechecking must read current DB
            // state and see the tombstone, not carry forward a cached duplicate/matching id.
            var deleted = earlier[0];
            fixture.Database.RunInTransaction(transaction =>
            {
                using var command = fixture.Database.CreateCommand();
                command.Transaction = transaction;
                command.CommandText = "DELETE FROM run_import_metadata WHERE run_id=$id; "
                    + "DELETE FROM mentor_runs WHERE run_id=$id;";
                command.Parameters.AddWithValue("$id", deleted.RunId);
                command.ExecuteNonQuery();
                EarlierImports.Tombstone(fixture, deleted.RunId, deleted.ImportMetadata!.SourceFingerprint, transaction);
            });
            var current = service.PreviewSource("CSV", rows: new JsonArray(preview["rows"]!.AsArray()
                .Select(row => row!["candidate"]!.DeepClone()).ToArray()), sourceName: "synthetic-upgrade");
            Assert.Equal("conflict", Status(current));
            Assert.Null(repository.Get(deleted.RunId));
            Assert.Equal(4, repository.Query(null, null, 1, 20).Total);
        }
    }

    /// <summary>
    /// Audit 2026-11-03 H2-3. A record that names no region is resolved as it was before the TC table was installed:
    /// a content id or territory looked up for UNKNOWN falls back through CN, GLOBAL and TC in that order (never the
    /// newest table first), and a row resolved by its name takes its duty facts from the row the name resolved to. So a
    /// regionless row keeps the territory, and therefore the fingerprint, 1.8.0 stored for it.
    /// </summary>
    [Theory]
    [InlineData(5)]
    [InlineData(13)]
    [InlineData(36)]
    [InlineData(235)]
    public void RegionlessLookupsPreferChinaOverTheNewerTcTable(int contentId)
    {
        var cn = DutyCatalog.Default.Find(contentId, Region.Cn)!;
        Assert.NotEqual(cn.TerritoryId, DutyCatalog.Default.Find(contentId, Region.Tc)!.TerritoryId);

        Assert.Equal(cn, DutyCatalog.Default.Find(contentId, Region.Unknown));
        Assert.Equal(Region.Cn, DutyCatalog.Default.FindByTerritory(cn.TerritoryId, Region.Unknown)!.Region);
        var named = Normalize(new JsonObject { ["duty_name"] = cn.LocalizedName, ["job_name"] = "骑士" }).Run!;
        Assert.Equal(Region.Unknown, named.Region);
        Assert.Equal(contentId, named.ContentId);
        Assert.Equal(cn.TerritoryId, named.TerritoryId);
        Assert.Equal(cn.DutyCategory, named.DutyCategory);
    }

    /// <summary>
    /// Audit 2026-11-03 H2-3: the compatibility identities made for the 阿修罗歼灭战 preference are computed for a
    /// regionless row too - real templates from 1.8.0 and earlier had no region column - so its earlier import still
    /// reads as a duplicate.
    /// </summary>
    [Fact]
    public void RegionlessAsuraRowsStillMatchTheirImportFromBeforeThePreference()
    {
        using var fixture = new TestDatabase();
        const string csv = "duty_name,job_name,source_recorded_at\n阿修罗歼灭战,骑士,2026-10-01\n";
        var row = RunImportSourceParser.Parse("CSV", text: csv)[0];
        var sourceKey = EarlierImports.RowKey(row);
        row.Values["source_key"] = sourceKey;
        var current = RunImportCandidateNormalizer.Normalize(row, "CSV", "synthetic-upgrade", null, fixture.Clock.UtcNow);
        Assert.Equal(944, current.Run!.ContentId);
        Assert.Equal(Region.Unknown, current.Run.Region);

        var old = current.Run with { ContentId = null, TerritoryId = null, DutyCategory = null, DutySource = null };
        var fingerprint = EarlierImports.Fingerprint("CSV", "synthetic-upgrade", sourceKey, old);
        Assert.Contains(fingerprint, current.PreviousDutyNameFingerprints!);
        old = old with { ImportMetadata = old.ImportMetadata! with { SourceFingerprint = fingerprint } };
        fixture.InsertImported(old);

        var preview = new RunImportService(fixture.Database, fixture.Clock)
            .PreviewSource("CSV", text: csv, sourceName: "synthetic-upgrade");
        Assert.Equal("duplicate", Status(preview));
        Assert.Equal(old.RunId, Row(preview)["matching_run_id"]!.GetValue<string>());
    }

    /// <summary>
    /// Audit 2026-12-06, H2-1. 1.7.x read a file without a 区服 column as UNKNOWN, let 阿修罗歼灭战 name no duty (the
    /// audited preference came later) and stored the row under the whole-file identity; a tester build before the
    /// preference stored it under the row's own key. The Desktop's second reading gives the row 国服. Under the whole-file
    /// identity it stays a duplicate, or a conflict once only its tombstone is left; under its own key it is offered as a
    /// possible duplicate. The same holds for a TC name absent from the earlier catalogue.
    /// </summary>
    [Theory]
    [InlineData(true, false, "阿修罗歼灭战", 944, "CN")]
    [InlineData(true, true, "阿修罗歼灭战", 944, "CN")]
    [InlineData(false, false, "阿修罗歼灭战", 944, "CN")]
    [InlineData(true, false, "永恆黑暗殲滅戰", 1061, "TC")]
    [InlineData(true, true, "永恆黑暗殲滅戰", 1061, "TC")]
    [InlineData(false, false, "永恆黑暗殲滅戰", 1061, "TC")]
    public void RegionlessRowsStayRecognisedWhenTheRecheckGivesThemARegion(
        bool wholeFile, bool purged, string name, int contentId, string region)
    {
        using var fixture = new TestDatabase();
        var csv = $"duty_name,job_name,source_recorded_at\n{name},骑士,2026-10-01\n{name},骑士,2026-10-02\n";
        var parsed = RunImportSourceParser.Parse("CSV", text: csv);
        var wholeFileKey = EarlierImports.WholeFileKey(parsed);
        var earlier = new List<string>();
        foreach (var row in parsed)
        {
            var current = RunImportCandidateNormalizer.Normalize(row, "CSV", "synthetic-upgrade", null, fixture.Clock.UtcNow).Run!;
            Assert.Equal(contentId, current.ContentId);
            Assert.Equal(Region.Unknown, current.Region);
            var old = current with { ContentId = null, TerritoryId = null, DutyCategory = null, DutySource = null };
            var fingerprint = EarlierImports.Fingerprint("CSV", "synthetic-upgrade",
                wholeFile ? wholeFileKey + ":" + row.RowNumber : EarlierImports.RowKey(row), old);
            old = old with { ImportMetadata = old.ImportMetadata! with { SourceFingerprint = fingerprint } };
            if (purged) EarlierImports.Tombstone(fixture, old.RunId, fingerprint);
            else fixture.InsertImported(old);
            earlier.Add(old.RunId);
        }

        var service = new RunImportService(fixture.Database, fixture.Clock);
        var first = service.PreviewSource("CSV", text: csv, sourceName: "synthetic-upgrade");
        var rechecked = service.PreviewSource("CSV", rows: new JsonArray(first["rows"]!.AsArray().Select(row =>
        {
            var candidate = row!["candidate"]!.DeepClone().AsObject();
            candidate["region"] = region;
            return (JsonNode)candidate;
        }).ToArray()), sourceName: "synthetic-upgrade");

        var blocked = purged ? "conflict" : "duplicate";
        for (var index = 0; index < 2; index++)
        {
            Assert.Equal(blocked, Status(first, index));
            Assert.Equal(region, Row(rechecked, index)["run"]!["region"]!.GetValue<string>());
            Assert.Equal(wholeFile ? blocked : "possible_duplicate", Status(rechecked, index));
            if (!purged)
                Assert.Equal(earlier[index], Row(rechecked, index)["matching_run_id"]!.GetValue<string>());
        }
    }

    /// <summary>
    /// Audit 2026-11-26 H2-2. The GLOBAL catalogue keeps XIVAPI's spelling ("the Tam–Tara Deepcroft", lowercase article,
    /// en dash); a table written the way the game and this software's English interface write it ("The Tam-Tara
    /// Deepcroft") still names that duty. Only GLOBAL rows are read loosely, an exact spelling wins over a loose one, and
    /// a loose name that fits two duties still resolves to nothing.
    /// </summary>
    [Fact]
    public void GlobalNamesMatchIgnoringCaseAndTheEnDash()
    {
        var installed = DutyCatalog.Default;
        Assert.Equal("the Tam–Tara Deepcroft", installed.Find(2, Region.Global)!.LocalizedName);
        foreach (var typed in new[] { "The Tam-Tara Deepcroft", "the tam–tara deepcroft", " THE TAM-TARA DEEPCROFT " })
        {
            Assert.Equal(2, installed.FindByName(typed, Region.Global)!.ContentId);
            Assert.Equal(2, installed.FindByName(typed, Region.Unknown)!.ContentId);
        }
        Assert.Equal(1, installed.FindByName("The Thousand Maws of Toto-Rak", Region.Global)!.ContentId);
        Assert.Null(installed.FindByName("The Tam-Tara Deepcroft", Region.Cn));

        var catalog = DutyCatalog.Compose(new[]
        {
            Document("CN", "v1", """
                {"content_id":1,"localized_name":"Chinese"}
                """),
            Document("GLOBAL", "v1", """
                {"content_id":2,"localized_name":"the Two–Faced"},
                {"content_id":3,"localized_name":"The Two-Faced"},
                {"content_id":4,"localized_name":"the Exact"},
                {"content_id":5,"localized_name":"The Exact"}
                """),
        });
        Assert.Null(catalog.FindByName("THE TWO-FACED", Region.Global));
        Assert.Equal(3, catalog.FindByName("The Two-Faced", Region.Global)!.ContentId);
        Assert.Equal(4, catalog.FindByName("the Exact", Region.Global)!.ContentId);
        Assert.Equal(5, catalog.FindByName("The Exact", Region.Global)!.ContentId);
        Assert.Null(catalog.FindByName("chinese", Region.Cn));
    }

    /// <summary>
    /// Audit 2026-11-26 H2-2. A GLOBAL row spelled "The …" takes the duty's identity, map and category, and a duty name
    /// that names no single duty is reported like an unmatched job instead of being dropped silently.
    /// </summary>
    [Fact]
    public void NormalizerResolvesAGlobalNameWrittenTheGamesWayAndWarnsAboutAnUnmatchedDuty()
    {
        var resolved = Normalize(new JsonObject { ["duty_name"] = "The Tam-Tara Deepcroft", ["region"] = "国际服" });
        Assert.Empty(resolved.Errors);
        Assert.Equal(Region.Global, resolved.Run!.Region);
        Assert.Equal(2, resolved.Run.ContentId);
        Assert.Equal(1037, resolved.Run.TerritoryId);
        Assert.Equal("四人迷宫", resolved.Run.DutyCategory);
        Assert.Equal("The Tam-Tara Deepcroft", resolved.Run.DutyName);
        Assert.DoesNotContain(resolved.Warnings, warning => warning.Text?.Key == "import.warning.duty_unmatched");

        var unmatched = Normalize(new JsonObject { ["duty_name"] = "The Nowhere Deepcroft", ["region"] = "国际服" });
        Assert.Null(unmatched.Run!.ContentId);
        Assert.Equal("The Nowhere Deepcroft", unmatched.Run.DutyName);
        Assert.Contains(unmatched.Warnings, warning => warning.Text?.Key == "import.warning.duty_unmatched");

        // A name several duties share names none of them either.
        var shared = DutyCatalog.Default.Documents.Where(document => document.Region == Region.Cn)
            .SelectMany(document => document.Rows.Values)
            .GroupBy(row => row.LocalizedName, StringComparer.Ordinal)
            .First(group => group.Select(row => row.ContentId).Distinct().Count() > 1 && group.Key != "阿修罗歼灭战").Key;
        var ambiguous = Normalize(new JsonObject { ["duty_name"] = shared, ["region"] = "CN" });
        Assert.Null(ambiguous.Run!.ContentId);
        Assert.Contains(ambiguous.Warnings, warning => warning.Text?.Key == "import.warning.duty_unmatched");

        var explicitId = Normalize(new JsonObject { ["content_id"] = 69, ["duty_name"] = "Not in the installed reference", ["region"] = "CN" });
        Assert.Empty(explicitId.Errors);
        Assert.DoesNotContain(explicitId.Warnings, warning => warning.Text?.Key == "import.warning.duty_unmatched");
    }

    /// <summary>
    /// Audit 2026-11-26 H2-2: a GLOBAL row imported while its "The …" name still named no duty reads as a duplicate of
    /// that import now that the name resolves, rather than as a new record.
    /// </summary>
    [Fact]
    public void GlobalRowsImportedBeforeTheLooseMatchStillMatchTheirImport()
    {
        using var fixture = new TestDatabase();
        const string csv = "duty_name,job_name,source_recorded_at,region\nThe Tam-Tara Deepcroft,骑士,2026-10-01,国际服\n";
        var row = RunImportSourceParser.Parse("CSV", text: csv)[0];
        var sourceKey = EarlierImports.RowKey(row);
        row.Values["source_key"] = sourceKey;
        var current = RunImportCandidateNormalizer.Normalize(row, "CSV", "synthetic-upgrade", null, fixture.Clock.UtcNow);
        Assert.Equal(2, current.Run!.ContentId);
        Assert.Equal(Region.Global, current.Run.Region);

        var old = current.Run with { ContentId = null, TerritoryId = null, DutyCategory = null, DutySource = null };
        var fingerprint = EarlierImports.Fingerprint("CSV", "synthetic-upgrade", sourceKey, old);
        Assert.Contains(fingerprint, current.PreviousDutyNameFingerprints!);
        old = old with { ImportMetadata = old.ImportMetadata! with { SourceFingerprint = fingerprint } };
        fixture.InsertImported(old);

        var preview = new RunImportService(fixture.Database, fixture.Clock)
            .PreviewSource("CSV", text: csv, sourceName: "synthetic-upgrade");
        Assert.Equal("duplicate", Status(preview));
        Assert.Equal(old.RunId, Row(preview)["matching_run_id"]!.GetValue<string>());
    }

    /// <summary>
    /// Audit 2026-12-06, H2-3. The GLOBAL catalogue names two duties alike but for the case of the article: "The Gilded
    /// Araya" (69) and "the Gilded Araya" (944, the audited preference, as 阿修罗歼灭战 is on CN). The game's spelling
    /// resolves to 944 like any other, so imported runs group with captured ones; a row an earlier version imported
    /// as 69 still reads as a duplicate of that import.
    /// </summary>
    [Fact]
    public void TheGildedArayaResolvesToThePreferredDutyWhateverItsCase()
    {
        var installed = DutyCatalog.Default;
        var older = installed.Find(69, Region.Global)!;
        Assert.Equal("The Gilded Araya", older.LocalizedName);
        Assert.True(installed.Find(944, Region.Global)!.PreferredForNameMatching);
        foreach (var typed in new[] { "The Gilded Araya", "the Gilded Araya", "THE GILDED ARAYA" })
        {
            Assert.Equal(944, installed.FindByName(typed, Region.Global)!.ContentId);
            Assert.Equal(944, installed.FindByName(typed, Region.Unknown)!.ContentId);
        }

        using var fixture = new TestDatabase();
        const string csv = "duty_name,job_name,source_recorded_at,region\nThe Gilded Araya,骑士,2026-10-01,国际服\n";
        var row = RunImportSourceParser.Parse("CSV", text: csv)[0];
        var sourceKey = EarlierImports.RowKey(row);
        row.Values["source_key"] = sourceKey;
        var current = RunImportCandidateNormalizer.Normalize(row, "CSV", "synthetic-upgrade", null, fixture.Clock.UtcNow).Run!;
        Assert.Equal(944, current.ContentId);
        Assert.Equal(Region.Global, current.Region);

        var old = current with { ContentId = 69, TerritoryId = older.TerritoryId, DutyCategory = older.DutyCategory };
        var fingerprint = EarlierImports.Fingerprint("CSV", "synthetic-upgrade", sourceKey, old);
        old = old with { ImportMetadata = old.ImportMetadata! with { SourceFingerprint = fingerprint } };
        fixture.InsertImported(old);

        var preview = new RunImportService(fixture.Database, fixture.Clock)
            .PreviewSource("CSV", text: csv, sourceName: "synthetic-upgrade");
        Assert.Equal("duplicate", Status(preview));
        Assert.Equal(old.RunId, Row(preview)["matching_run_id"]!.GetValue<string>());
    }

    private static DutyCatalog Parse(string rows) => DutyCatalog.Compose(new[] { Document("CN", "v1", rows) });

    private static DutyDocument Document(string region, string version, string rows) => DutyCatalog.ParseDocument(
        $$"""
          {"schema_version":1,"region":"{{region}}","data_version":"{{version}}","duties":[{{rows}}]}
          """);

    private static ImportCandidate Normalize(JsonObject input) => RunImportCandidateNormalizer.Normalize(
        new ImportSourceRow(1, input, Array.Empty<MentorRecorder.Collector.Contracts.Texts.UserText>()),
        "ROWS", "synthetic-name-test", null, DateTimeOffset.Parse("2026-10-22T00:00:00Z"));
}
