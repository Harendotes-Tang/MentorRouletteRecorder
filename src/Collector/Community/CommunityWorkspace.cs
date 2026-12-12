using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.Community;

internal sealed class CommunityWorkspace(CommunityRepository repository, CommunityLibrary library)
{
    internal JsonObject List(int offset)
    {
        var (items, generation) = repository.ListPage(offset);
        return new JsonObject
        {
            ["status"] = "ready",
            ["items"] = items,
            ["generation"] = generation,
            ["next"] = items.Count == CommunityContent.PageSize ? offset + items.Count : null,
        };
    }

    internal JsonObject Change(string action, string requestId, JsonObject payload)
    {
        var fingerprint = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(payload.ToJsonString())));
        var remote = action is "install" or "apply" ? GetRemoteSet(Id(payload)) : [];
        return repository.Change(requestId, fingerprint, tx => action switch
        {
            "save" => Save(payload, tx),
            "delete" => Delete(payload, tx),
            "fork" => Fork(payload, tx),
            "install" => Install(remote, tx),
            "apply" => Apply(payload, remote, tx),
            "import_file" => ImportFile(payload, tx),
            _ => throw new FormatException("invalid_action"),
        });
    }

    private JsonObject Save(JsonObject payload, SqliteTransaction tx)
    {
        var draft = Object(payload, "content");
        // The stored row is read first: a field the edit leaves as it was is not judged by a
        // character rule newer than the entry (CommunityContent.ValidateLocalDraft).
        var old = draft["id"] is JsonValue key && key.TryGetValue<string>(out var storedId) &&
            CommunityContent.IsId(storedId) ? repository.Get(storedId, tx) : null;
        CommunityContent.ValidateLocalDraft(draft, old?["content"] as JsonObject);
        var id = Id(draft);
        var revision = CommunityContent.Integer(payload, "revision");
        if (Revision(old) != revision)
            return Result("local_conflict");
        if (old is null && !repository.HasRoom(1, tx))
            return Result("local_limit");
        if (old is not null && !JsonNode.DeepEquals(old["content"]!["type"], draft["type"]))
            return Result("invalid_type");
        foreach (var link in draft["links"]!.AsArray())
        {
            var target = repository.Get(link!.GetValue<string>(), tx);
            if (target is null || JsonNode.DeepEquals(target["content"]!["type"], draft["type"]))
                return Result("invalid_links");
        }
        var position = CommunityContent.Integer(payload, "position");
        if (position is < -9999 or > 9999)
            return Result("invalid_position");
        repository.Save(Row(draft, revision + 1, position,
            CommunityContent.Boolean(payload, "favorite"), old?["upstream"]), tx,
            updateOrder: !JsonNode.DeepEquals(old?["content"], draft));
        return Result("saved");
    }

    private JsonObject Fork(JsonObject payload, SqliteTransaction tx)
    {
        var old = repository.Get(Id(payload), tx);
        var newId = Id(payload, "local_id");
        if (old is null || old["upstream"] is null || Revision(old) != CommunityContent.Integer(payload, "revision") ||
            repository.Get(newId, tx) is not null)
            return Result("local_conflict");
        if (!repository.HasRoom(1, tx))
            return Result("local_limit");
        var draft = old["content"]!.DeepClone().AsObject();
        draft["id"] = newId;
        repository.Save(Row(draft, 1, CommunityContent.Integer(old, "position"),
            CommunityContent.Boolean(old, "favorite"), old["upstream"]), tx,
            sourceLinks: repository.SourceLinks(Id(payload), tx));
        return Result("saved");
    }

    private JsonObject Delete(JsonObject payload, SqliteTransaction tx)
    {
        var id = Id(payload);
        var row = repository.Get(id, tx);
        if (row is null || Revision(row) != CommunityContent.Integer(payload, "revision"))
            return Result("local_conflict");
        foreach (var node in repository.ListAll(tx))
        {
            var linked = node!["content"]!.AsObject();
            var links = linked["links"]!.AsArray();
            var index = links.ToList().FindIndex(link => link!.GetValue<string>() == id);
            if (index < 0)
                continue;
            links.RemoveAt(index);
            node.AsObject()["revision"] = Revision(node.AsObject()) + 1;
            repository.Save(node.AsObject(), tx, updateOrder: false);
        }
        repository.Delete(id, tx);
        return Result("deleted");
    }

    private JsonObject Install(IReadOnlyList<RemoteEntry> items, SqliteTransaction tx)
    {
        if (items.Count == 0)
            return Result("source_unavailable");
        var root = items[0];
        var id = Id(root.Source);
        var existing = repository.Get(id, tx);
        if (existing is null)
            return AddMissing(items, tx);

        // A previous selection in the same basket may have installed this entry as
        // a dependency, without following its own links. Only complete a pristine
        // projection of this exact publication. Never restore a user's removed links.
        if (Revision(existing) != 1 || !JsonNode.DeepEquals(existing["upstream"], root.Source) ||
            repository.SourceLinks(id, tx) is not { } adopted ||
            !JsonNode.DeepEquals(existing["content"]!["links"], adopted) ||
            adopted.Count >= root.AvailableLinks.Length ||
            !Strings(adopted).All(link => root.AvailableLinks.Contains(link)))
            return Result("already_installed");

        var result = AddMissing(items, tx);
        if (result["status"]!.GetValue<string>() != "installed")
            return result;

        var links = InstalledLinks(root, null, tx);
        existing["content"]!["links"] = links;
        existing["revision"] = Revision(existing) + 1;
        repository.Save(existing, tx, updateOrder: false, sourceLinks: links);
        return result;
    }

    private JsonObject AddMissing(IReadOnlyList<RemoteEntry> items, SqliteTransaction tx)
    {
        var missing = items.Where(item => repository.Get(Id(item.Source), tx) is null).ToArray();
        if (!repository.HasRoom(missing.Length, tx))
            return Result("local_limit");
        foreach (var item in items)
        {
            var existing = repository.Get(Id(item.Source), tx);
            if (existing is null)
                continue;
            // A personal draft published from here has no upstream. Reuse it as a dependency
            // only when the published draft matches exactly; its local row stays untouched.
            var compatible = existing["upstream"] is JsonObject upstream
                ? JsonNode.DeepEquals(upstream["author"]!["id"], item.Source["author"]!["id"])
                : JsonNode.DeepEquals(existing["content"], CommunityContent.Draft(item.Source));
            if (!compatible)
                return Result("local_conflict");
        }
        var installing = items.Select(item => Id(item.Source)).ToHashSet(StringComparer.Ordinal);
        // Save in reverse so the selected entry appears above its newly installed links.
        // Enumerable.Reverse, not missing.Reverse(): from C# 14 an array binds to the in-place
        // MemoryExtensions.Reverse(Span<T>), which returns nothing.
        foreach (var item in Enumerable.Reverse(missing))
        {
            var draft = CommunityContent.Draft(item.Source);
            var links = InstalledLinks(item, installing, tx);
            draft["links"] = links;
            repository.Save(Row(draft, 1, 0, false, item.Source), tx, sourceLinks: links);
        }
        return Result("installed");
    }

    private JsonObject Apply(JsonObject payload, IReadOnlyList<RemoteEntry> items, SqliteTransaction tx)
    {
        if (items.Count == 0)
            return Result("source_unavailable");
        var remote = items[0].Source;
        var sourceId = Id(remote);
        var localId = payload["local_id"] is null ? sourceId : Id(payload, "local_id");
        var old = repository.Get(localId, tx);
        if (old?["upstream"] is not JsonObject basis || Id(basis) != sourceId ||
            Revision(old) != CommunityContent.Integer(payload, "revision") ||
            !JsonNode.DeepEquals(basis["author"]!["id"], remote["author"]!["id"]))
            return Result("local_conflict");
        var remoteRevision = CommunityContent.Integer(remote, "revision");
        if (remoteRevision != CommunityContent.Integer(payload, "source_revision") ||
            remoteRevision <= CommunityContent.Integer(basis, "revision"))
            return Result("source_changed");
        var draft = CommunityContent.Draft(remote);
        draft["id"] = localId;
        var local = old["content"]!.AsObject();
        var mode = CommunityContent.String(payload, "mode", 8);
        if (mode is not ("keep" or "replace"))
            throw new FormatException("invalid_mode");
        // The links the source now offers (withdrawn targets left out), in its order. They are
        // remembered as adopted even when the user's own links leave some out, so the next update
        // still sees that removal as the user's.
        var offered = items[0].AvailableLinks;
        var links = offered;
        if (mode == "keep")
        {
            foreach (var key in CommunityContent.Fields.Where(key => key != "links"))
            {
                if (!JsonNode.DeepEquals(basis[key], local[key]))
                    draft[key] = local[key]?.DeepClone();
            }
            // A reminder's title is its body's first sentence. Merged on its own it could put the player's body under
            // the author's new title, so once the player changed either, the title follows the merged body; a copy
            // the player left alone keeps the source's (audit 2026-12-06, R1-1). A macro keeps its typed title.
            var untouched = JsonNode.DeepEquals(basis["body"], local["body"]) && JsonNode.DeepEquals(basis["title"], local["title"]);
            if (!untouched && CommunityContent.String(draft, "type", 8) == "reminder" &&
                draft["body"] is JsonValue merged && merged.TryGetValue<string>(out var body) &&
                CommunityContent.ReminderTitle(body) is { Length: > 0 } title)
                draft["title"] = title;
            var adoptedLinks = repository.SourceLinks(localId, tx) ?? basis["links"];
            links = MergeLinks(Strings(adoptedLinks), Strings(local["links"]), offered);
        }
        // Only the entries the updated draft links to are installed: a linked entry the user
        // deleted or unlinked is not brought back (audit 2026-12-02, R1-1).
        if (links.Length > CommunityContent.MaxLinks)
            return Result("merge_link_limit");
        var wanted = links.ToHashSet(StringComparer.Ordinal);
        var installed = AddMissing(items.Skip(1).Where(item => wanted.Contains(Id(item.Source))).ToArray(), tx);
        if (installed["status"]!.GetValue<string>() != "installed")
            return installed;
        draft["links"] = new JsonArray(links.Select(link => (JsonNode?)JsonValue.Create(link)).ToArray());
        repository.Save(Row(draft, Revision(old) + 1, CommunityContent.Integer(old, "position"),
            CommunityContent.Boolean(old, "favorite"), remote), tx,
            sourceLinks: new JsonArray(offered.Select(link => (JsonNode?)JsonValue.Create(link)).ToArray()));
        return Result("updated");
    }

    // Three-way merge of the links in "keep" mode: a link the user added or kept stays unless the source
    // dropped one the user had not touched; a link the user removed stays removed; a link new in the
    // source is added. Without a personal edit (local equals adopted) this is the source's list.
    private static string[] MergeLinks(IReadOnlyList<string> adopted, IReadOnlyList<string> local, IReadOnlyList<string> offered)
    {
        var merged = local.Where(link => offered.Contains(link) || !adopted.Contains(link)).ToList();
        merged.AddRange(offered.Where(link => !adopted.Contains(link) && !merged.Contains(link)));
        return local.SequenceEqual(adopted) ? offered.ToArray() : merged.ToArray();
    }

    private static string[] Strings(JsonNode? array) =>
        array is JsonArray items ? items.Select(item => item!.GetValue<string>()).ToArray() : [];

    private JsonObject ImportFile(JsonObject payload, SqliteTransaction tx)
    {
        // Each row is checked below; a published copy inside it keeps the rule it was published under.
        var text = CommunityContent.String(payload, "file", 700_000, multiline: true, legacy: true);
        var bytes = Encoding.UTF8.GetBytes(text);
        if (bytes.Length > 700_000)
            throw new FormatException("invalid_file");
        var document = CommunityContent.ParseObject(bytes);
        if (document.Count != 2 || CommunityContent.Integer(document, "schema_version") != 1 ||
            document["items"] is not JsonArray rows || rows.Count is < 1 or > CommunityContent.MaxBatch)
            throw new FormatException("invalid_file");
        var imported = new Dictionary<string, JsonObject>(StringComparer.Ordinal);
        foreach (var node in rows)
        {
            if (node is not JsonObject row || row.Count != 4)
                throw new FormatException("invalid_file");
            var draft = Object(row, "content");
            CommunityContent.ValidateLocalDraft(draft);
            if (row["upstream"] is JsonObject upstream)
            {
                CommunityContent.ValidateAsPublished(upstream);
                if (!JsonNode.DeepEquals(upstream["type"], draft["type"]))
                    throw new FormatException("invalid_type");
            }
            else if (!row.ContainsKey("upstream") || row["upstream"] is not null)
                throw new FormatException("invalid_file");
            var position = CommunityContent.Integer(row, "position");
            if (position is < -9999 or > 9999)
                throw new FormatException("invalid_position");
            if (!imported.TryAdd(Id(draft), Row(draft, 1, position,
                CommunityContent.Boolean(row, "favorite"), row["upstream"])))
                throw new FormatException("duplicate_id");
        }
        foreach (var row in imported.Values)
        {
            foreach (var link in row["content"]!["links"]!.AsArray())
            {
                var targetId = link!.GetValue<string>();
                var target = imported.GetValueOrDefault(targetId) ?? repository.Get(targetId, tx);
                if (target is null || JsonNode.DeepEquals(target["content"]!["type"], row["content"]!["type"]))
                    return Result("invalid_links");
            }
        }
        if (imported.Keys.Any(id => repository.Get(id, tx) is not null))
            return Result("local_conflict");
        if (!repository.HasRoom(imported.Count, tx))
            return Result("local_limit");
        foreach (var row in imported.Values.Reverse())
            repository.Save(row, tx);
        return Result("installed");
    }

    /// <summary>
    /// The entries of a submission that cannot be published, each with its reason, before the Issue block is
    /// built (audit 2026-12-02, R2b-1/R2b-2); null when there are none. Only entries whose own content the
    /// Issue block would refuse are named here - a macro of more than 15 lines, a character the library
    /// refuses, any other invalid field - plus an edited copy of an entry another account published: it keeps
    /// that entry's public ID, and the publisher lets only that account revise it (docs/duty-community.md,
    /// 投稿 3: 改编者使用另存后的 ID). Only when the signed-in account is known and is another one: on the
    /// browser route no account is known, the player may be that entry's author on another PC, and the
    /// publisher, which knows who filed the Issue, refuses such an entry itself and publishes the rest
    /// (re-review 2026-12-02, RV-C4). The shape of the request itself (licence, consent, count, base
    /// revisions) is still checked by BuildIssueBody.
    /// </summary>
    internal JsonObject? SubmissionProblems(JsonObject payload)
    {
        if (payload["items"] is not JsonArray items || items.Count is < 1 or > CommunityContent.MaxBatch)
            return null;
        long? account = payload["author_id"] is null ? null : CommunityContent.Integer64(payload, "author_id");
        var local = LocalRowsById();
        var refused = new JsonArray();
        foreach (var node in items)
        {
            if (node is not JsonObject draft || draft["id"] is not JsonValue key || !key.TryGetValue<string>(out var id))
                continue;
            var title = draft["title"] is JsonValue named && named.TryGetValue<string>(out var text) ? text : string.Empty;
            if (title.Length > 120)
                title = title[..120];
            UserText? reason = null;
            string? problem = null;
            try
            {
                CommunityContent.Validate(draft);
            }
            catch (FormatException error)
            {
                (problem, reason) = error.Message switch
                {
                    "macro_lines" => (error.Message, CollectorTexts.CommunitySubmissionMacroTooLong(title)),
                    _ when CommunityContent.NewlyRefused(draft) is not null =>
                        ("invalid_characters", CollectorTexts.CommunitySubmissionInvalidCharacters(title)),
                    _ => (error.Message, CollectorTexts.CommunitySubmissionEntryInvalid(title)),
                };
            }
            if (problem is null && local.GetValueOrDefault(id)?["upstream"] is JsonObject upstream
                && upstream["id"] is JsonValue upstreamId && upstreamId.TryGetValue<string>(out var sourceId) && sourceId == id
                && !JsonNode.DeepEquals(CommunityContent.Draft(upstream), draft)
                && upstream["author"] is JsonObject owner && account is { } signedIn
                && CommunityContent.Integer64(owner, "id") != signedIn)
            {
                problem = "not_original_author";
                reason = CollectorTexts.CommunitySubmissionNotOriginalAuthor(title, CommunityContent.String(owner, "login", 39));
            }
            if (problem is null)
                continue;
            refused.Add(new JsonObject
            {
                ["id"] = id, ["title"] = title, ["problem"] = problem,
                ["message"] = reason!.Chinese, ["message_ref"] = reason.ToJson(),
            });
        }
        return refused.Count == 0 ? null : new JsonObject { ["status"] = "items_refused", ["items"] = refused };
    }

    // The whole local library (at most 400 rows), page by page.
    private Dictionary<string, JsonObject> LocalRowsById()
    {
        var rows = new Dictionary<string, JsonObject>(StringComparer.Ordinal);
        for (var offset = 0; offset < CommunityContent.MaxEntries; offset += CommunityContent.PageSize)
        {
            var (page, _) = repository.ListPage(offset);
            foreach (var row in page.OfType<JsonObject>())
            {
                if (row["content"]?["id"] is JsonValue value && value.TryGetValue<string>(out var id))
                    rows.TryAdd(id, row);
            }
            if (page.Count < CommunityContent.PageSize)
                break;
        }
        return rows;
    }

    private sealed record RemoteEntry(JsonObject Source, string[] AvailableLinks);

    // The selected entry first, then the entries it links to directly that are still available.
    // A withdrawn link target is left out instead of blocking the install or the update, and the
    // links of a linked entry are not followed further: only what the user chose comes along.
    private IReadOnlyList<RemoteEntry> GetRemoteSet(string id)
    {
        var publication = library.Current();
        if (publication is null || !publication.Entries.TryGetValue(id, out var entry) || Inactive(entry))
            return [];
        RemoteEntry Project(JsonObject source) => new(source, source["links"]!.AsArray()
            .Select(link => link!.GetValue<string>())
            .Where(link => publication.Entries.TryGetValue(link, out var target) && !Inactive(target)).ToArray());

        var root = Project(entry);
        var items = new List<RemoteEntry> { root };
        foreach (var link in root.AvailableLinks)
            items.Add(Project(publication.Entries[link]));
        return items;
    }

    // An installed draft links only to entries this machine has (or is installing in the same
    // change), so that saving it later never fails on a link that was left out.
    private JsonArray InstalledLinks(RemoteEntry entry, IReadOnlySet<string>? installing, SqliteTransaction tx)
    {
        var links = entry.AvailableLinks.Where(link => installing?.Contains(link) == true || repository.Get(link, tx) is not null)
            .Select(link => (JsonNode?)JsonValue.Create(link)).ToArray();
        return new JsonArray(links);
    }

    private static bool Inactive(JsonObject item) => item["status"]!.GetValue<string>() == "withdrawn";

    private static int Revision(JsonObject? row) => row is null ? 0 : CommunityContent.Integer(row, "revision");

    internal static string Id(JsonObject data, string key = "id")
    {
        var id = CommunityContent.String(data, key, 36);
        return CommunityContent.IsId(id) ? id : throw new FormatException("invalid_id");
    }

    internal static JsonObject Object(JsonObject data, string key) =>
        data[key] as JsonObject ?? throw new FormatException("invalid_" + key);

    private static JsonObject Row(JsonObject draft, int revision, int position, bool favorite, JsonNode? upstream) => new()
    {
        ["revision"] = revision,
        ["position"] = position,
        ["favorite"] = favorite,
        ["content"] = draft.DeepClone(),
        ["upstream"] = upstream?.DeepClone(),
    };

    internal static JsonObject Result(string status) => new() { ["status"] = status };
}
