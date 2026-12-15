using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Time;

namespace MentorRecorder.Collector.Storage.Mutations;

/// <summary>Recycle-bin retention, controlled data purge and durable Desktop attachment cleanup.</summary>
public sealed class HistoryRetentionService : IDisposable
{
    public const int MaxBatchSize = 2000;
    public const int MaxRetentionDays = 36500;

    /// <summary>Most expired rows one purge transaction removes; a check purges the rest in further transactions.</summary>
    public const int ExpiryBatchSize = 500;

    /// <summary>How far the wall clock may run ahead of the monotonic clock between two checks of one process.</summary>
    public static readonly TimeSpan ClockJumpTolerance = TimeSpan.FromHours(1);
    private readonly SqliteDatabase _database;
    private readonly IClock _clock;
    private readonly Action<IReadOnlyList<string>>? _onPurged;
    private readonly Func<RotatingFileLogger?>? _logger;
    private readonly object _maintenanceGate = new();
    private DateTimeOffset? _lastCheck;
    private (DateTimeOffset Wall, TimeSpan Elapsed)? _anchor;
    private bool _behindLogged;
    private Timer? _timer;
    private bool _disposed;

    /// <summary>Creates retention maintenance; onPurged cleans caches after each committed purge and must not throw.</summary>
    /// <param name="logger">Where a check skipped for an implausible clock is reported; nothing is logged when null.</param>
    public HistoryRetentionService(SqliteDatabase database, IClock clock, Action<IReadOnlyList<string>>? onPurged = null,
        Func<RotatingFileLogger?>? logger = null)
    { _database = database; _clock = clock; _onPurged = onPurged; _logger = logger; }

    public int GetRetentionDays() => _database.Read(_ =>
    {
        using var command = _database.CreateCommand();
        command.CommandText = "SELECT retention_days FROM history_retention_settings WHERE id = 1;";
        return Convert.ToInt32(command.ExecuteScalar(), System.Globalization.CultureInfo.InvariantCulture);
    });

    /// <summary>Changing the interval preserves deletion dates; the next daily/startup sweep uses it.</summary>
    public int UpdateRetentionDays(int days)
    {
        if (days is < 0 or > MaxRetentionDays)
            throw CollectorException.BadRequest(CollectorTexts.HistoryRetentionDaysRange(MaxRetentionDays), "retention_days");
        _database.RunInTransaction(tx =>
        {
            using var command = _database.CreateCommand(); command.Transaction = tx;
            command.CommandText = "UPDATE history_retention_settings SET retention_days = $days WHERE id = 1;";
            command.Parameters.AddWithValue("$days", days); command.ExecuteNonQuery();
        });
        return days;
    }

    public IReadOnlyList<string> PendingImageCleanup() => _database.RunInTransaction(tx =>
    {
        using var command = _database.CreateCommand(); command.Transaction = tx;
        // The Desktop lowercases attachment directory names. Expiry purges by exact database
        // key, so even an old queue entry may point at a different, still-live record's files.
        command.CommandText = """
            SELECT p.run_id FROM pending_image_cleanup p
            WHERE NOT EXISTS (SELECT 1 FROM mentor_runs r WHERE r.run_id = p.run_id)
            ORDER BY p.last_attempt_order, p.queued_at_utc, p.run_id LIMIT $limit OFFSET $offset;
            """;
        command.Parameters.AddWithValue("$limit", MaxBatchSize);
        var offset = command.Parameters.Add("$offset", SqliteType.Integer);
        var ids = new List<string>();
        var page = new List<string>();
        for (long start = 0; ids.Count < MaxBatchSize; start += MaxBatchSize)
        {
            // Do not let a full page of ambiguous keys starve later, safe cleanup work.
            offset.Value = start;
            page.Clear();
            using (var reader = command.ExecuteReader())
                while (reader.Read()) page.Add(reader.GetString(0));
            foreach (var id in page)
            {
                if (_database.StoredRunIdOrNull(id) == id) ids.Add(id);
                if (ids.Count == MaxBatchSize) break;
            }
            if (page.Count < MaxBatchSize) break;
        }
        if (ids.Count == 0) return ids;
        command.Parameters.Clear();
        command.CommandText = "SELECT COALESCE(MAX(last_attempt_order),0)+1 FROM pending_image_cleanup;";
        var ordinal = (long)command.ExecuteScalar()!;
        foreach (var id in ids)
        {
            using var attempt = _database.CreateCommand(); attempt.Transaction = tx;
            attempt.CommandText = "UPDATE pending_image_cleanup SET last_attempt_order=$ordinal WHERE run_id=$id;";
            attempt.Parameters.AddWithValue("$ordinal", ordinal); attempt.Parameters.AddWithValue("$id", id); attempt.ExecuteNonQuery();
        }
        return ids;
    });

    /// <summary>Only the Desktop that successfully removed attachments acknowledges their stable IDs.</summary>
    public int AcknowledgeImageCleanup(IReadOnlyList<string> ids)
    {
        ValidateIds(ids, allowEmpty: true);
        return _database.RunInTransaction(tx =>
        {
            var count = 0;
            foreach (var id in ids)
            {
                using var command = _database.CreateCommand(); command.Transaction = tx;
                command.CommandText = "DELETE FROM pending_image_cleanup WHERE run_id = $id;";
                command.Parameters.AddWithValue("$id", _database.StoredRunId(id));
                count += command.ExecuteNonQuery();
            }
            return count;
        });
    }

    internal static void ValidateIds(IReadOnlyList<string> ids, bool allowEmpty = false)
    {
        if ((!allowEmpty && ids.Count == 0) || ids.Count > MaxBatchSize ||
            ids.Any(id => !WireUuid.IsValid(id)) || ids.Distinct(StringComparer.OrdinalIgnoreCase).Count() != ids.Count)
            throw CollectorException.BadRequest(CollectorTexts.HistoryBatchIdsInvalid(MaxBatchSize), "run_ids");
    }

    /// <summary>All callers validate soft-delete/revision prerequisites before entering this routine.</summary>
    internal void Purge(IReadOnlyList<MentorRun> runs, SqliteTransaction tx)
    {
        if (runs.Count == 0) return;
        var now = UtcTimestamp.ToText(UtcTimestamp.Truncate(_clock.UtcNow));
        TombstoneReceipts(runs, now, tx);

        using var purge = _database.CreateCommand();
        purge.Transaction = tx;
        purge.CommandText =
            "INSERT OR IGNORE INTO ipc_request_tombstones(request_id,message_type,fingerprint,purged_at_utc) " +
            "SELECT request_id, change_kind, $fingerprint, $now FROM run_revisions WHERE run_id = $id AND request_id IS NOT NULL; " +
            "INSERT INTO purged_run_tombstones(run_id,source_fingerprint,purged_at_utc) " +
            "VALUES($id,(SELECT source_fingerprint FROM run_import_metadata WHERE run_id=$id),$now); " +
            "INSERT OR IGNORE INTO pending_image_cleanup(run_id,queued_at_utc) VALUES($id,$now); " +
            "INSERT INTO run_purge_authorizations(run_id) VALUES($id); " +
            "DELETE FROM run_events WHERE run_id=$id; DELETE FROM run_revisions WHERE run_id=$id; " +
            "DELETE FROM run_reflections WHERE run_id=$id; DELETE FROM run_import_metadata WHERE run_id=$id; " +
            "DELETE FROM mentor_runs WHERE run_id=$id AND soft_deleted=1; " +
            "DELETE FROM run_purge_authorizations WHERE run_id=$id;";
        purge.Parameters.AddWithValue("$now", now);
        var id = purge.Parameters.Add("$id", SqliteType.Text);
        var fingerprint = purge.Parameters.Add("$fingerprint", SqliteType.Text);
        foreach (var run in runs)
        {
            // Every caller rolls the whole purge back on this: a batch answers ERR_DB_BUSY, the
            // retention check logs it and tries again within the hour.
            _database.YieldToLiveCapture();
            id.Value = run.RunId;
            fingerprint.Value = Hash(run.RunId);
            purge.ExecuteNonQuery();
        }
    }

    // A receipt can refer to several records. Find it once for the whole purge, while
    // retaining the original response fingerprint. Deleting by request ID clears both
    // receipt tables, so also preserve any paired import preview that will be removed.
    private void TombstoneReceipts(IReadOnlyList<MentorRun> runs, string now, SqliteTransaction tx)
    {
        using var responses = _database.CreateCommand();
        responses.Transaction = tx;
        responses.CommandText = """
            WITH purged_ids(id) AS MATERIALIZED (SELECT value FROM json_each($ids)),
            receipts(request_id, message_type, original, preview_id, payload) AS (
                SELECT receipt.request_id, receipt.message_type, receipt.response_json, imported.preview_id,
                       CASE receipt.message_type
                           WHEN 'BatchMutateRuns' THEN COALESCE(receipt.response_json -> '$.outcome', receipt.response_json)
                           WHEN 'CommitRunImport' THEN COALESCE(receipt.response_json -> '$.response', receipt.response_json)
                           ELSE receipt.response_json
                       END
                FROM ipc_idempotency AS receipt
                LEFT JOIN run_import_batches AS imported ON imported.request_id = receipt.request_id
                UNION ALL
                SELECT request_id, 'CommitRunImport', selection_fingerprint, preview_id, response_json FROM run_import_batches
            )
            SELECT request_id, message_type, original, preview_id FROM receipts
            WHERE json_extract(payload, '$.run_id') IN (SELECT id FROM purged_ids)
               OR EXISTS (SELECT 1 FROM json_each(payload, '$.run_ids') WHERE value IN (SELECT id FROM purged_ids))
               OR (message_type = 'CommitRunImport' AND EXISTS (
                   SELECT 1 FROM json_each(payload, '$.rows') AS row
                   WHERE json_extract(row.value, '$.run_id') IN (SELECT id FROM purged_ids)));
            """;
        responses.Parameters.AddWithValue("$ids", JsonSerializer.Serialize(runs.Select(run => run.RunId)));
        var receipts = new List<(string Request, string Type, string Fingerprint, string? Preview)>();
        using (var reader = responses.ExecuteReader())
            while (reader.Read())
                receipts.Add((reader.GetString(0), reader.GetString(1), Hash(reader.GetString(2)),
                    reader.IsDBNull(3) ? null : reader.GetString(3)));

        using var tombstone = _database.CreateCommand();
        tombstone.Transaction = tx;
        tombstone.CommandText = """
            INSERT INTO ipc_request_tombstones(request_id,message_type,fingerprint,preview_id,purged_at_utc)
            VALUES($request,$type,$fingerprint,$preview,$now) ON CONFLICT(request_id) DO UPDATE
            SET preview_id = COALESCE(excluded.preview_id, ipc_request_tombstones.preview_id);
            DELETE FROM ipc_idempotency WHERE request_id = $request;
            DELETE FROM run_import_batches WHERE request_id = $request;
            """;
        tombstone.Parameters.AddWithValue("$now", now);
        var request = tombstone.Parameters.Add("$request", SqliteType.Text);
        var type = tombstone.Parameters.Add("$type", SqliteType.Text);
        var fingerprint = tombstone.Parameters.Add("$fingerprint", SqliteType.Text);
        var preview = tombstone.Parameters.Add("$preview", SqliteType.Text);
        foreach (var receipt in receipts)
        {
            request.Value = receipt.Request;
            type.Value = receipt.Type;
            fingerprint.Value = receipt.Fingerprint;
            preview.Value = (object?)receipt.Preview ?? DBNull.Value;
            tombstone.ExecuteNonQuery();
        }
    }

    internal static string Hash(string text) => Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(text))).ToLowerInvariant();

    /// <summary>
    /// Runs once at startup and every elapsed day. Never touches backups or exported files.
    /// <para>
    /// Expiry is measured by the wall clock, which can be wrong (review 2026-12-14 item 8):
    /// </para>
    /// <list type="bullet">
    /// <item>A clock running <em>ahead</em> purges too early, so the daily check compares how far the wall clock moved
    /// since the last completed check of this process with how far the monotonic clock did (which counts sleep and
    /// hibernation too). Ahead by more than <see cref="ClockJumpTolerance"/>, it purges nothing, logs, and keeps
    /// comparing with that same last trusted check until the two agree again; the Collector's next start trusts the
    /// clock afresh. A clock that is already ahead when the Collector starts cannot be told from the database, which
    /// holds nothing later than the clock: that case is not covered.</item>
    /// <item>A clock running <em>behind</em> only moves the cutoff earlier, which never purges early; a check behind
    /// the latest change recorded therefore still runs and logs once. Skipping it would stall expiry for good after a
    /// single write stamped by a clock that ran ahead and was put right.</item>
    /// </list>
    /// <para>
    /// The startup check (<paramref name="force"/>) has no earlier check of its own process to compare with. Rows are
    /// purged at most <see cref="ExpiryBatchSize"/> to a transaction, so live capture gets the database between them.
    /// A clock set back behind the previous check does not hold the daily check up until it gets there again.
    /// </para>
    /// </summary>
    /// <param name="force">Run whatever the daily cadence says: the startup check.</param>
    public int CheckExpired(bool force = false)
    {
        lock (_maintenanceGate)
        {
            if (_disposed) return 0;
            var now = UtcTimestamp.Truncate(_clock.UtcNow);
            var elapsed = _clock.Elapsed;
            if (!force && _lastCheck is { } last && now >= last && now - last < TimeSpan.FromDays(1)) return 0;
            if (!force && _anchor is { } anchor && now - (anchor.Wall + (elapsed - anchor.Elapsed)) > ClockJumpTolerance)
            {
                _logger?.Invoke()?.Write(LogLevel.Warn, "storage", "history_retention_clock_jumped", new Dictionary<string, object?>
                {
                    ["now_utc"] = UtcTimestamp.ToText(now),
                    ["expected_utc"] = UtcTimestamp.ToText(UtcTimestamp.Truncate(anchor.Wall + (elapsed - anchor.Elapsed))),
                });
                _lastCheck = now;
                return 0;
            }

            if (!_behindLogged && LatestRecordedChange() is { } latest && now < latest)
            {
                _behindLogged = true;
                _logger?.Invoke()?.Write(LogLevel.Warn, "storage", "history_retention_clock_behind", new Dictionary<string, object?>
                {
                    ["now_utc"] = UtcTimestamp.ToText(now),
                    ["latest_change_utc"] = UtcTimestamp.ToText(latest),
                });
            }

            var purged = 0;
            List<string> batch;
            do
            {
                batch = PurgeExpiredBatch(now);
                if (batch.Count > 0) _onPurged?.Invoke(batch);
                purged += batch.Count;
            }
            while (batch.Count == ExpiryBatchSize);
            _lastCheck = now;
            _anchor = (now, elapsed);
            return purged;
        }
    }

    /// <summary>
    /// The latest change time this software stamped on a record. <c>created_at_utc</c> is left out: an import
    /// carries the source file's own value, which may lie anywhere.
    /// </summary>
    private DateTimeOffset? LatestRecordedChange() => _database.Read(_ =>
    {
        using var command = _database.CreateCommand();
        command.CommandText = "SELECT MAX(updated_at_utc) FROM mentor_runs;";
        return UtcTimestamp.TryParse(command.ExecuteScalar() as string, out var latest) ? latest : (DateTimeOffset?)null;
    });

    /// <summary>Purges, in one transaction, up to <see cref="ExpiryBatchSize"/> rows expired at <paramref name="now"/>.</summary>
    private List<string> PurgeExpiredBatch(DateTimeOffset now) => _database.RunInTransaction(tx =>
    {
        using var command = _database.CreateCommand(); command.Transaction = tx;
        command.CommandText = "SELECT retention_days FROM history_retention_settings WHERE id=1;";
        var days = Convert.ToInt32(command.ExecuteScalar(), System.Globalization.CultureInfo.InvariantCulture);
        if (days == 0) return new List<string>();
        command.CommandText = "SELECT run_id FROM mentor_runs WHERE soft_deleted=1 AND deleted_at_utc <= $cutoff " +
            "ORDER BY run_id LIMIT $limit;";
        command.Parameters.AddWithValue("$cutoff", UtcTimestamp.ToText(now - TimeSpan.FromDays(days)));
        command.Parameters.AddWithValue("$limit", ExpiryBatchSize);
        var ids = new List<string>(); using (var reader = command.ExecuteReader())
            while (reader.Read()) ids.Add(reader.GetString(0));
        var repository = new Repositories.RunRepository(_database);
        var runs = ids.Select(id =>
        {
            _database.YieldToLiveCapture();
            return repository.GetInternal(id, tx)!;
        }).ToArray();
        Purge(runs, tx); return ids;
    });

    public void StartDailyChecks(Action<Exception> onFailure, Action<int>? onPurged = null)
    {
        _timer = new Timer(_ =>
        {
            try { var purged = CheckExpired(); if (purged > 0) onPurged?.Invoke(purged); }
            catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException) { onFailure(ex); }
        }, null, TimeSpan.FromHours(1), TimeSpan.FromHours(1));
    }

    public void Dispose()
    {
        lock (_maintenanceGate) _disposed = true;
        if (_timer is not null)
        {
            using var done = new ManualResetEvent(false);
            if (_timer.Dispose(done)) done.WaitOne();
            _timer = null;
        }
    }
}
