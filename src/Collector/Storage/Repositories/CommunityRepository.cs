using System.Text.Json.Nodes;
using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Community;

namespace MentorRecorder.Collector.Storage.Repositories;

internal sealed class CommunityRepository(SqliteDatabase database)
{
    private const int MaxItems = 400;
    internal const int KeptReceipts = 500;

    internal (JsonArray Items, long Generation) ListPage(int offset) =>
        database.ReadSnapshot((snapshot, transaction) =>
        {
            // Each accepted change and its receipt commit together. Pruning keeps the newest receipt.
            using var version = snapshot.CreateCommand();
            version.Transaction = transaction;
            version.CommandText = "SELECT COALESCE(MAX(rowid), 0) FROM community_receipts";
            var generation = (long)version.ExecuteScalar()!;
            return (ReadItems(transaction, offset, CommunityContent.PageSize), generation);
        });

    internal JsonArray ListAll(SqliteTransaction transaction) => ReadItems(transaction, 0, MaxItems);

    private static JsonArray ReadItems(SqliteTransaction transaction, int offset, int limit)
    {
        using var command = transaction.Connection!.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = """
            SELECT revision, position, favorite, content_json, upstream_json
            FROM community_local ORDER BY edit_sequence DESC, position, id LIMIT $limit OFFSET $offset
            """;
        command.Parameters.AddWithValue("$limit", limit);
        command.Parameters.AddWithValue("$offset", offset);
        using var reader = command.ExecuteReader();
        var items = new JsonArray();
        while (reader.Read())
            items.Add(ReadItem(reader));
        return items;
    }

    internal JsonObject Change(string requestId, string fingerprint, Func<SqliteTransaction, JsonObject> change)
    {
        return database.RunInTransaction(transaction =>
        {
            using var command = database.CreateCommand();
            command.Transaction = transaction;
            command.CommandText = "SELECT fingerprint, response_json, request_id FROM community_receipts " +
                "WHERE request_id = $id COLLATE NOCASE ORDER BY (request_id = $id) DESC LIMIT 2";
            command.Parameters.AddWithValue("$id", requestId);
            using (var reader = command.ExecuteReader())
            {
                if (reader.Read())
                {
                    var responseJson = reader.GetString(1);
                    if (reader.GetString(0) != fingerprint || (reader.GetString(2) != requestId && reader.Read()))
                        return new JsonObject { ["status"] = "request_conflict" };
                    return JsonNode.Parse(responseJson)!.AsObject();
                }
            }

            var response = change(transaction);
            // A receipt only answers the Desktop's retry of the same request, which comes within
            // seconds, so only the newest receipts are kept. The table has no time column, so age is
            // the insertion order (rowid only grows: the oldest rows are the ones deleted).
            command.CommandText = """
                INSERT INTO community_receipts(request_id, fingerprint, response_json)
                VALUES ($id, $fingerprint, $response);
                DELETE FROM community_receipts
                WHERE rowid <= (SELECT MAX(rowid) FROM community_receipts) - $keep;
                """;
            command.Parameters.AddWithValue("$fingerprint", fingerprint);
            command.Parameters.AddWithValue("$response", response.ToJsonString());
            command.Parameters.AddWithValue("$keep", KeptReceipts);
            command.ExecuteNonQuery();
            return response;
        });
    }

    internal JsonObject? Get(string id, SqliteTransaction transaction)
    {
        using var command = database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = """
            SELECT revision, position, favorite, content_json, upstream_json
            FROM community_local WHERE id = $id
            """;
        command.Parameters.AddWithValue("$id", id);
        using var reader = command.ExecuteReader();
        return reader.Read() ? ReadItem(reader) : null;
    }

    internal bool HasRoom(int additional, SqliteTransaction transaction)
    {
        using var command = database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = "SELECT count(*) FROM community_local";
        return (long)command.ExecuteScalar()! + additional <= MaxItems;
    }

    // The source's direct links actually adopted on this machine. NULL identifies a legacy
    // row or an imported file whose original installation projection is unknown.
    internal JsonArray? SourceLinks(string id, SqliteTransaction transaction)
    {
        using var command = database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = "SELECT source_links_json FROM community_local WHERE id = $id";
        command.Parameters.AddWithValue("$id", id);
        return command.ExecuteScalar() is string json ? JsonNode.Parse(json)!.AsArray() : null;
    }

    internal void Save(JsonObject item, SqliteTransaction transaction, bool updateOrder = true, JsonArray? sourceLinks = null)
    {
        using var command = database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = """
            INSERT INTO community_local(id, revision, position, favorite, content_json, upstream_json, source_links_json, edit_sequence)
            VALUES ($id, $revision, $position, $favorite, $content, $upstream, $source_links,
                CASE WHEN $updateOrder THEN (SELECT COALESCE(MAX(edit_sequence), 0) + 1 FROM community_local) END)
            ON CONFLICT(id) DO UPDATE SET revision=excluded.revision, position=excluded.position,
                favorite=excluded.favorite, content_json=excluded.content_json, upstream_json=excluded.upstream_json,
                edit_sequence=COALESCE(excluded.edit_sequence, community_local.edit_sequence),
                source_links_json=COALESCE(excluded.source_links_json, community_local.source_links_json)
            """;
        command.Parameters.AddWithValue("$id", item["content"]!["id"]!.GetValue<string>());
        command.Parameters.AddWithValue("$revision", item["revision"]!.GetValue<int>());
        command.Parameters.AddWithValue("$position", item["position"]!.GetValue<int>());
        command.Parameters.AddWithValue("$favorite", item["favorite"]!.GetValue<bool>());
        command.Parameters.AddWithValue("$content", item["content"]!.ToJsonString());
        command.Parameters.AddWithValue("$upstream", (object?)item["upstream"]?.ToJsonString() ?? DBNull.Value);
        command.Parameters.AddWithValue("$source_links", (object?)sourceLinks?.ToJsonString() ?? DBNull.Value);
        command.Parameters.AddWithValue("$updateOrder", updateOrder);
        command.ExecuteNonQuery();
    }

    internal void Delete(string id, SqliteTransaction transaction)
    {
        using var command = database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = "DELETE FROM community_local WHERE id = $id";
        command.Parameters.AddWithValue("$id", id);
        command.ExecuteNonQuery();
    }

    internal (byte[] Index, byte[] Snapshot)? ReadCache() => database.Read<(byte[], byte[])?>(_ =>
    {
        using var command = database.CreateCommand();
        command.CommandText = "SELECT index_json, snapshot_json FROM community_cache WHERE singleton = 1";
        using var reader = command.ExecuteReader();
        return reader.Read() ? ((byte[])reader[0], (byte[])reader[1]) : null;
    });

    internal void SaveCache(byte[] index, byte[] snapshot) => database.RunInTransaction(transaction =>
    {
        using var command = database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = """
            INSERT INTO community_cache(singleton, index_json, snapshot_json) VALUES (1, $index, $snapshot)
            ON CONFLICT(singleton) DO UPDATE SET index_json=excluded.index_json, snapshot_json=excluded.snapshot_json
            """;
        command.Parameters.AddWithValue("$index", index);
        command.Parameters.AddWithValue("$snapshot", snapshot);
        command.ExecuteNonQuery();
    });

    private static JsonObject ReadItem(SqliteDataReader reader) => new()
    {
        ["revision"] = reader.GetInt32(0),
        ["position"] = reader.GetInt32(1),
        ["favorite"] = reader.GetBoolean(2),
        ["content"] = JsonNode.Parse(reader.GetString(3)),
        ["upstream"] = reader.IsDBNull(4) ? null : JsonNode.Parse(reader.GetString(4)),
    };
}
