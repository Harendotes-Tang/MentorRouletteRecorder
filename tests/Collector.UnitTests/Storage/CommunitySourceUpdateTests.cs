using System.Text.Json.Nodes;
using MentorRecorder.Collector.Community;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Storage.Repositories;
using static MentorRecorder.Collector.UnitTests.CommunityTestData;

namespace MentorRecorder.Collector.UnitTests;

public sealed class CommunitySourceUpdateTests
{
    private const string Reminder = "00000000-0000-4000-8000-000000000001";
    private const string Macro = "00000000-0000-4000-8000-000000000002";
    private const string Other = "00000000-0000-4000-8000-000000000003";
    private const string Fork = "00000000-0000-4000-8000-000000000004";

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void SelectingBothAnEntryAndItsDependencyInstallsBothSetsOfDirectLinks(bool macroFirst)
    {
        using var fixture = new TestDatabase();
        var reminder = Draft(Reminder, "reminder", "See macro");
        reminder["links"] = new JsonArray(Macro);
        var macro = Draft(Macro, "macro", "/p First");
        macro["links"] = new JsonArray(Other);
        var other = Draft(Other, "reminder", "Another note");
        other["links"] = new JsonArray(Macro);
        Cache(new CommunityRepository(fixture.Database), 1,
            Published(reminder, 1), Published(macro, 1), Published(other, 1));
        var workspace = Open(fixture);
        string Install(string id) => Change(workspace, "install", new() { ["id"] = id });
        Assert.Equal("installed", Install(macroFirst ? Macro : Reminder));
        Assert.Equal(2, workspace.List(0)["items"]!.AsArray().Count);
        Assert.Equal("installed", Install(macroFirst ? Reminder : Macro));
        Assert.Equal(3, workspace.List(0)["items"]!.AsArray().Count);
        Assert.True(JsonNode.DeepEquals(macro["links"], Row(workspace, Macro)["content"]!["links"]));
        Assert.Equal("already_installed", Install(Macro));

        var row = Row(workspace, Macro);
        var edited = row["content"]!.DeepClone().AsObject();
        edited["links"] = new JsonArray();
        Assert.Equal("saved", Change(workspace, "save", Save(edited, row["revision"]!.GetValue<int>())));
        Assert.Equal("already_installed", Install(Macro));
        Assert.Empty(Row(workspace, Macro)["content"]!["links"]!.AsArray());
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void UntouchedProjectedLinksAdoptTheUpdateAfterReopening(bool fork)
    {
        using var fixture = new TestDatabase();
        var reminder = Draft(Reminder, "reminder", "See macro");
        reminder["links"] = new JsonArray(Macro);
        var macro = Draft(Macro, "macro", "/p First");
        macro["links"] = new JsonArray(Other);
        var other = Published(Draft(Other, "reminder", "Further note"), 1);
        var repository = new CommunityRepository(fixture.Database);
        Cache(repository, 1, Published(reminder, 1), Published(macro, 1), other);
        var workspace = Open(fixture);
        Assert.Equal("installed", Change(workspace, "install", new() { ["id"] = Reminder }));
        var localId = fork ? Fork : Macro;
        if (fork)
            Assert.Equal("saved", Change(workspace, "fork", new() { ["id"] = Macro, ["local_id"] = Fork, ["revision"] = 1 }));
        Assert.Empty(Row(workspace, localId)["content"]!["links"]!.AsArray());

        macro["links"] = new JsonArray(Other, Reminder);
        Cache(repository, 2, Published(reminder, 1), Published(macro, 2), other);
        fixture.Reopen();
        workspace = Open(fixture);
        Assert.Equal("updated", Apply(workspace, localId, 1, 2, "keep"));
        Assert.True(JsonNode.DeepEquals(macro["links"], Row(workspace, localId)["content"]!["links"]));
        Assert.False(Row(workspace, localId).ContainsKey("source_links"));

        // An explicit user removal survives multiple successive source revisions.
        var edited = Row(workspace, localId)["content"]!.DeepClone().AsObject();
        edited["links"] = new JsonArray(Reminder);
        Assert.Equal("saved", Change(workspace, "save", Save(edited, 2)));
        repository = new CommunityRepository(fixture.Database);
        for (var revision = 3; revision <= 4; revision++)
        {
            macro["title"] = "Revision " + revision;
            Cache(repository, revision, Published(reminder, 1), Published(macro, revision), other);
            workspace = Open(fixture);
            Assert.Equal("updated", Apply(workspace, localId, revision, revision, "keep"));
            Assert.True(JsonNode.DeepEquals(edited["links"], Row(workspace, localId)["content"]!["links"]));
        }
    }

    [Fact]
    public void KeepingTooManyMergedLinksLeavesTheDraftAndDependenciesUntouched()
    {
        using var fixture = new TestDatabase();
        var repository = new CommunityRepository(fixture.Database);
        var ids = Enumerable.Range(1, 11).Select(i => $"10000000-0000-4000-8000-{i:D12}").ToArray();
        var dependencies = ids.Select(id => Published(Draft(id, "reminder", "Note " + id), 1)).ToArray();
        var macro = Draft(Macro, "macro", "/p First");
        JsonArray Links(IEnumerable<string> keys) => new(keys.Select(key => (JsonNode?)JsonValue.Create(key)).ToArray());
        void Publish(int revision) => Cache(repository, revision, [Published(macro, revision), .. dependencies]);

        macro["links"] = Links(ids.Take(9));
        Publish(1);
        var workspace = Open(fixture);
        Assert.Equal("installed", Change(workspace, "install", new() { ["id"] = Macro }));
        Assert.Equal("installed", Change(workspace, "install", new() { ["id"] = ids[9] }));
        var local = Row(workspace, Macro)["content"]!.DeepClone().AsObject();
        local["links"] = Links(ids.Take(10));
        Assert.Equal("saved", Change(workspace, "save", Save(local, 1)));
        var before = Row(workspace, Macro);
        macro["links"] = Links(ids.Take(9).Append(ids[10]));
        Publish(2);
        workspace = Open(fixture);
        Assert.Equal("merge_link_limit", Apply(workspace, Macro, 2, 2, "keep"));
        Assert.True(JsonNode.DeepEquals(before, Row(workspace, Macro)));
        Assert.DoesNotContain(workspace.List(0)["items"]!.AsArray(), row => row!["content"]!["id"]!.GetValue<string>() == ids[10]);
        Assert.Equal("updated", Apply(workspace, Macro, 2, 2, "replace"));
    }

    [Theory]
    [InlineData("keep", false)]
    [InlineData("replace", false)]
    [InlineData("keep", true)]
    [InlineData("replace", true)]
    public void FileAndUpgradedRowsWithNoLinkBaselineRespectTheChosenMode(string mode, bool fromSchema19)
    {
        using var fixture = new TestDatabase();
        var workspace = Open(fixture);
        var before = Draft(Macro, "macro", "/p First");
        before["links"] = new JsonArray(Other);
        var local = before.DeepClone().AsObject();
        local["links"] = new JsonArray();
        var file = new JsonObject { ["schema_version"] = 1, ["items"] = new JsonArray(new JsonObject
        {
            ["content"] = local, ["upstream"] = Published(before, 1), ["position"] = 0, ["favorite"] = false,
        }) };
        Assert.Equal("installed", Change(workspace, "import_file", new() { ["file"] = file.ToJsonString() }));
        if (fromSchema19)
        {
            using (var downgrade = fixture.Database.CreateCommand())
            {
                downgrade.CommandText = """
                    ALTER TABLE community_local DROP COLUMN source_links_json;
                    DELETE FROM schema_migrations WHERE version = 20;
                    """;
                downgrade.ExecuteNonQuery();
            }
            fixture.Reopen();
            Assert.Equal(20, fixture.Database.SchemaVersion);
        }
        before["links"] = new JsonArray(Other, Reminder);
        Cache(new CommunityRepository(fixture.Database), 2, Published(before, 2),
            Published(Draft(Other, "reminder", "Other"), 1), Published(Draft(Reminder, "reminder", "Note"), 1));
        workspace = Open(fixture);
        Assert.Equal("updated", Apply(workspace, Macro, 1, 2, mode));
        // Keep: the link the user removed (Other) stays removed, the one new in the source (Reminder) is added
        // (audit 2026-12-02, R1-1). Other was not installed for it.
        Assert.True(JsonNode.DeepEquals(mode == "keep" ? new JsonArray(Reminder) : before["links"],
            Row(workspace, Macro)["content"]!["links"]));
        Assert.Equal(mode == "keep" ? 2 : 3, workspace.List(0)["items"]!.AsArray().Count);
    }

    /// <summary>
    /// Audit 2026-12-02, R1-1. Applying a source update in "keep" mode does not install again a linked entry the user
    /// deleted: the deletion unlinked it, so the kept draft does not reference it. "Replace" takes the source's links
    /// and installs what they need.
    /// </summary>
    [Theory]
    [InlineData("keep")]
    [InlineData("replace")]
    public void ALinkedEntryTheUserDeletedIsNotReinstalledByAKeepUpdate(string mode)
    {
        using var fixture = new TestDatabase();
        var reminder = Draft(Reminder, "reminder", "See macro");
        reminder["links"] = new JsonArray(Macro);
        var macro = Draft(Macro, "macro", "/p First");
        var repository = new CommunityRepository(fixture.Database);
        Cache(repository, 1, Published(reminder, 1), Published(macro, 1));
        var workspace = Open(fixture);
        Assert.Equal("installed", Change(workspace, "install", new() { ["id"] = Reminder }));
        Assert.Equal("deleted", Change(workspace, "delete", new() { ["id"] = Macro, ["revision"] = 1 }));
        Assert.Empty(Row(workspace, Reminder)["content"]!["links"]!.AsArray());

        reminder["body"] = "See macro, revised";
        Cache(repository, 2, Published(reminder, 2), Published(macro, 1));
        workspace = Open(fixture);
        Assert.Equal("updated", Change(workspace, "apply", new() { ["id"] = Reminder, ["local_id"] = Reminder,
            ["revision"] = 2, ["source_revision"] = 2, ["mode"] = mode }));

        var rows = workspace.List(0)["items"]!.AsArray();
        Assert.Equal(mode == "keep" ? 1 : 2, rows.Count);
        Assert.True(JsonNode.DeepEquals(mode == "keep" ? new JsonArray() : new JsonArray(Macro),
            Row(workspace, Reminder)["content"]!["links"]));
        Assert.Equal("See macro, revised", Row(workspace, Reminder)["content"]!["body"]!.GetValue<string>());
    }

    [Theory]
    [InlineData(false, "installed")]
    [InlineData(true, "local_conflict")]
    public void AuthoredDependencyIsReusedOnlyWhenAllDraftFieldsMatch(bool changed, string expected)
    {
        using var fixture = new TestDatabase();
        var repository = new CommunityRepository(fixture.Database);
        var note = Draft(Reminder, "reminder", "See macro");
        note["links"] = new JsonArray(Macro);
        var macro = Draft(Macro, "macro", "/p First");
        Cache(repository, 1, Published(note, 1), Published(macro, 1));
        var workspace = Open(fixture);
        if (changed) macro["title"] = "My title";
        Assert.Equal("saved", Change(workspace, "save", Save(macro, 0, favorite: true)));
        var original = Row(workspace, Macro);
        Assert.Equal(expected, Change(workspace, "install", new() { ["id"] = Reminder }));
        Assert.True(JsonNode.DeepEquals(original, Row(workspace, Macro)));
        Assert.Equal(changed ? 1 : 2, workspace.List(0)["items"]!.AsArray().Count);
    }

    /// <summary>
    /// Audit 2026-12-02, R2b-1/R2b-2. Before the Issue block is built, every entry the library would refuse is named
    /// with its reason instead of one refusal for the whole batch: a macro of more than 15 lines, a field with a
    /// character the library refuses, and an edited installed copy of an entry published by another account than the
    /// signed-in one (only that account may revise its ID). The publisher's own account may revise its entry; an entry
    /// with nothing wrong is not named. Re-review 2026-12-02, RV-C4: on the browser route no account is known and the
    /// player may be that entry's author on another PC, so the copy is not named there - the publisher, which knows
    /// who filed the Issue, refuses it on its own and publishes the rest.
    /// </summary>
    [Fact]
    public async Task ASubmissionNamesEachEntryTheLibraryWouldRefuse()
    {
        using var fixture = new TestDatabase();
        var repository = new CommunityRepository(fixture.Database);
        var reminder = Draft(Reminder, "reminder", "Someone else's note");
        Cache(repository, 1, Published(reminder, 1));
        var workspace = Open(fixture);
        Assert.Equal("installed", Change(workspace, "install", new() { ["id"] = Reminder }));
        var edited = reminder.DeepClone().AsObject();
        edited["body"] = "My own wording";
        Assert.Equal("saved", Change(workspace, "save", Save(edited, 1)));
        var tooLong = Draft(Macro, "macro", string.Join("\n", Enumerable.Repeat("/p x", 16)));
        var hidden = Draft(Other, "reminder", "A fine body");
        hidden["title"] = "Zero\u200Bwidth";
        var mine = Draft(Fork, "reminder", "Written here");
        JsonObject Submission(long? account, params JsonObject[] items)
        {
            var submission = new JsonObject
            {
                ["license"] = "CC-BY-4.0", ["consent"] = true,
                ["items"] = new JsonArray(items.Select(item => (JsonNode?)item.DeepClone()).ToArray()),
                ["base_revisions"] = new JsonObject { [Reminder] = 1 },
            };
            if (account is { } id) submission["author_id"] = id;
            return submission;
        }
        Dictionary<string, string> Problems(JsonObject? refused) => refused is null ? new()
            : refused["items"]!.AsArray().ToDictionary(item => item!["id"]!.GetValue<string>(),
                item => item!["problem"]!.GetValue<string>());

        var refused = workspace.SubmissionProblems(Submission(999, edited, tooLong, hidden, mine));
        Assert.Equal("items_refused", refused!["status"]!.GetValue<string>());
        Assert.Equal(new Dictionary<string, string>
        {
            [Reminder] = "not_original_author", [Macro] = "macro_lines", [Other] = "invalid_characters",
        }, Problems(refused));
        var named = refused["items"]!.AsArray().Single(item => item!["id"]!.GetValue<string>() == Reminder)!;
        Assert.Contains("@user-one", named["message"]!.GetValue<string>());
        Assert.Equal("community.submission.not_original_author", named["message_ref"]!["key"]!.GetValue<string>());

        Assert.Equal(new Dictionary<string, string> { [Macro] = "macro_lines", [Other] = "invalid_characters" },
            Problems(workspace.SubmissionProblems(Submission(null, edited, tooLong, hidden, mine))));
        Assert.Null(workspace.SubmissionProblems(Submission(null, edited)));
        Assert.Null(workspace.SubmissionProblems(Submission(321, edited)));
        Assert.Null(workspace.SubmissionProblems(Submission(null, mine)));

        // The handler answers with the list before it builds the block or contacts GitHub; on the browser route the
        // edited copy goes into the block for the publisher to judge.
        using var host = CollectorHost.Open(fixture.Path, fixture.Clock);
        async Task<string> Prepare(JsonObject request)
        {
            request["action"] = "prepare_issue";
            var reply = await new MessageDispatcher(host).DispatchAsync(
                new IpcRequest(Guid.NewGuid().ToString(), "DutyCommunity", request), CancellationToken.None);
            return reply["status"]!.GetValue<string>();
        }

        Assert.Equal("items_refused", await Prepare(Submission(null, tooLong, mine)));
        Assert.Equal("prepared", await Prepare(Submission(null, edited, mine)));
    }

    private static JsonObject Row(CommunityWorkspace workspace, string id) =>
        workspace.List(0)["items"]!.AsArray().Single(row => row!["content"]!["id"]!.GetValue<string>() == id)!.AsObject();

    private static string Apply(CommunityWorkspace workspace, string localId, int revision, int sourceRevision, string mode) =>
        Change(workspace, "apply", new() { ["id"] = Macro, ["local_id"] = localId,
            ["revision"] = revision, ["source_revision"] = sourceRevision, ["mode"] = mode });

    private static string Change(CommunityWorkspace workspace, string action, JsonObject payload) =>
        workspace.Change(action, Guid.NewGuid().ToString(), payload)["status"]!.GetValue<string>();
}
