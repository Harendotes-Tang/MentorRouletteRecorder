using System.Collections.Concurrent;
using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Contracts.Errors;

namespace MentorRecorder.Collector.Storage;

/// <summary>
/// Old writers stored UUIDs exactly as received. Remember only non-lowercase spellings so
/// ordinary requests still use the binary indexes instead of scanning all revision history.
/// A rollback can leave a hint, never a receipt: candidates are checked in the caller's transaction.
/// </summary>
internal sealed class RequestIdSpellings
{
    private readonly ConcurrentDictionary<string, string[]> _aliases = new(StringComparer.OrdinalIgnoreCase);

    private const string RecordedIds = """
        SELECT request_id FROM run_revisions
        UNION ALL SELECT request_id FROM candidate_reviews
        UNION ALL SELECT request_id FROM run_import_batches
        UNION ALL SELECT request_id FROM ipc_idempotency
        UNION ALL SELECT request_id FROM ipc_request_tombstones
        """;

    private SqliteConnection? _writer;
    private long _dataVersion;

    internal void Load(SqliteConnection connection)
    {
        _writer = connection;
        using var command = connection.CreateCommand();
        RefreshIfChanged(command);
    }

    // PRAGMA data_version changes only for commits made by a different connection.
    // Compare on the writer itself, never against another snapshot connection's value.
    private void RefreshIfChanged(SqliteCommand command)
    {
        command.CommandText = "PRAGMA data_version;";
        var version = (long)command.ExecuteScalar()!;
        if (version == _dataVersion)
            return;
        command.CommandText = $"SELECT request_id FROM ({RecordedIds}) WHERE request_id GLOB '*[A-F]*';";
        using var reader = command.ExecuteReader();
        while (reader.Read())
            Note(reader.GetString(0));
        _dataVersion = version;
    }

    internal void Note(string id)
    {
        if (id.AsSpan().IndexOfAnyInRange('A', 'F') < 0)
            return;
        _aliases.AddOrUpdate(id, [id], (_, known) => known.Contains(id) ? known : [.. known, id]);
    }

    internal string Resolve(string id, SqliteDatabase database, SqliteTransaction? transaction)
    {
        using var command = database.CreateCommand();
        command.Transaction = transaction;
        var lower = id.ToLowerInvariant();
        var spellings = ReferenceEquals(command.Connection, _writer)
            ? WriterMatches(command, lower)
            : SnapshotMatches(command, id);
        string? match = null;
        var ambiguous = false;
        foreach (var candidate in spellings)
        {
            // Two spellings could already refer to two different runs. A pruned exact
            // receipt must still have its own expiry semantics, not replay the other run.
            if (candidate == id)
                return id;
            ambiguous |= match is not null;
            match = candidate;
        }
        if (ambiguous)
            throw CollectorException.ReusedRequestId();
        return match ?? lower;
    }

    private IEnumerable<string> WriterMatches(SqliteCommand command, string lower)
    {
        RefreshIfChanged(command);
        if (!_aliases.TryGetValue(lower, out var aliases))
            yield break;

        command.CommandText = $"SELECT EXISTS(SELECT 1 FROM ({RecordedIds}) WHERE request_id = $id);";
        var key = command.Parameters.Add("$id", SqliteType.Text);
        foreach (var candidate in aliases.Append(lower))
        {
            key.Value = candidate;
            if (command.ExecuteScalar() is 1L)
                yield return candidate;
        }
    }

    // The busy-import path can see another process's commit before our writer gets a turn.
    // Resolve against this snapshot alone. A key may occur in both the batch and the receipt.
    private static IEnumerable<string> SnapshotMatches(SqliteCommand command, string id)
    {
        command.CommandText = $"SELECT DISTINCT request_id FROM ({RecordedIds}) WHERE request_id = $id COLLATE NOCASE;";
        command.Parameters.AddWithValue("$id", id);
        using var reader = command.ExecuteReader();
        while (reader.Read())
            yield return reader.GetString(0);
    }
}
