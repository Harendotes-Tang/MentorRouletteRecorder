using Microsoft.Data.Sqlite;

namespace MentorRecorder.Collector.Storage;

/// <summary>
/// Manual creation, the recording state machine and import all write lowercase run UUIDs.
/// Only legacy rows need an alias. Purging moves the same key to a tombstone, so the set
/// of legacy spellings is stable for the lifetime of the open database and its snapshots.
/// </summary>
internal sealed class RunIdSpellings
{
    private Dictionary<string, string?>? _legacy;

    internal string? Resolve(SqliteDatabase database, string id)
    {
        // Build on the first targeted operation, not at startup or on every batch member.
        // Do not hold a cache lock across a database read: callers may already own the writer.
        var aliases = Volatile.Read(ref _legacy);
        if (aliases is null)
        {
            var loaded = database.ReadConsistent(Load);
            aliases = Interlocked.CompareExchange(ref _legacy, loaded, null) ?? loaded;
        }

        var canonical = id.ToLowerInvariant();
        // Missing aliases use the canonical key. A present null denotes multiple legacy keys.
        return aliases.TryGetValue(canonical, out var spelling) ? spelling : canonical;
    }

    private static Dictionary<string, string?> Load(SqliteDatabase database, SqliteTransaction transaction)
    {
        using var command = database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = """
            SELECT legacy.run_id,
                EXISTS(SELECT 1 FROM mentor_runs WHERE run_id = lower(legacy.run_id)) OR
                EXISTS(SELECT 1 FROM purged_run_tombstones WHERE run_id = lower(legacy.run_id))
            FROM (
                SELECT run_id FROM mentor_runs WHERE run_id GLOB '*[A-F]*'
                UNION SELECT run_id FROM purged_run_tombstones WHERE run_id GLOB '*[A-F]*'
            ) AS legacy;
            """;
        var aliases = new Dictionary<string, string?>(StringComparer.Ordinal);
        using var reader = command.ExecuteReader();
        while (reader.Read())
        {
            var spelling = reader.GetString(0);
            var canonical = spelling.ToLowerInvariant();
            if (reader.GetBoolean(1) || !aliases.TryAdd(canonical, spelling))
                aliases[canonical] = null;
        }
        return aliases;
    }
}
