using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Contracts.Errors;

namespace MentorRecorder.Collector.Storage.Repositories;

/// <summary>
/// Stores the response of every applied mutating request, keyed by its client-generated
/// request id.
///
/// This is what makes "send, lose the connection, resend" safe: the second attempt finds the
/// stored response and returns it verbatim rather than applying the change again
/// (docs/manual-correction.md section 4). The table is persisted, so it survives a restart.
/// </summary>
public sealed class IdempotencyRepository
{
    /// <summary>
    /// How long a stored response stays replayable.
    ///
    /// The window only has to outlast "send, lose the pipe, resend", which is seconds; a day is
    /// generous. Requests without a permanent audit keyed by their original request id retain
    /// a lightweight execution marker after the response body is removed.
    /// </summary>
    public static readonly TimeSpan RetentionWindow = TimeSpan.FromHours(24);

    private const string BaselineMessageType = "UpdateAchievementBaseline";

    // Baseline audit history is bounded, reflections have no revision, batch revisions carry
    // derived child ids, and the character profile and identity requests write no row keyed by
    // their request id at all. None can prove the original request was applied after pruning, so
    // each keeps a marker and a late replay is refused (contracts/error-codes.md rule 13).
    private const string RetainedRequestPredicate =
        "message_type IN ('" + BaselineMessageType + "', 'SetRunReflection', 'BatchMutateRuns', " +
        "'CreateCharacterProfile', 'UpdateCharacterProfile', 'DeleteCharacterProfile', 'ResolveCharacterIdentity')";

    private readonly SqliteDatabase _database;
    private readonly IClock _clock;

    /// <summary>Creates a repository over an open database.</summary>
    /// <param name="database">Open database.</param>
    /// <param name="clock">Clock used to stamp rows.</param>
    public IdempotencyRepository(SqliteDatabase database, IClock clock)
    {
        ArgumentNullException.ThrowIfNull(database);
        ArgumentNullException.ThrowIfNull(clock);
        _database = database;
        _clock = clock;
    }

    /// <summary>
    /// Looks up a stored response, or null when it is absent or only an expired marker remains. The
    /// transaction-less form gates itself, because every repository shares one connection and
    /// a command issued outside the gate is refused while another transaction is open.
    /// </summary>
    /// <param name="requestId">Client-generated request id.</param>
    /// <param name="transaction">Enclosing transaction, or null for a standalone read.</param>
    public string? TryGetResponse(string requestId, SqliteTransaction? transaction = null)
    {
        ArgumentException.ThrowIfNullOrEmpty(requestId);

        return transaction is null
            ? _database.Read(_ => Lookup(requestId, transaction: null))
            : Lookup(requestId, transaction);
    }

    private string? Lookup(string requestId, SqliteTransaction? transaction)
    {
        requestId = ResolveUnpurgedRequest(requestId, transaction, null);
        return ReadReceipt(requestId, transaction);
    }

    private string? ReadReceipt(string requestId, SqliteTransaction? transaction)
    {
        using var command = _database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText =
            "SELECT response_json FROM ipc_idempotency WHERE request_id = $request_id " +
            "AND NOT (" + RetainedRequestPredicate + " AND response_json = 'null');";
        command.Parameters.AddWithValue("$request_id", requestId);
        return command.ExecuteScalar() as string;
    }

    /// <summary>
    /// True when <c>CommitRunImport</c> <paramref name="requestId"/> already finished: its response is
    /// still stored here, or - after that body was pruned - the import receipt keyed by the same id is
    /// kept in <c>run_import_batches</c>, which the commit path replays from (audit 2026-11-26 RB-3).
    /// </summary>
    /// <param name="requestId">Client-generated request id.</param>
    /// <param name="transaction">Enclosing transaction.</param>
    internal bool IsFinishedImportCommit(string requestId, SqliteTransaction transaction)
    {
        ArgumentException.ThrowIfNullOrEmpty(requestId);
        requestId = ResolveUnpurgedRequest(requestId, transaction, null);
        if (ReadReceipt(requestId, transaction) is not null)
            return true;

        using var command = _database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = "SELECT EXISTS(SELECT 1 FROM run_import_batches WHERE request_id = $request_id);";
        command.Parameters.AddWithValue("$request_id", requestId);
        return Convert.ToInt64(command.ExecuteScalar(), System.Globalization.CultureInfo.InvariantCulture) != 0;
    }

    /// <summary>
    /// True when this request id was applied once and its stored response has since been
    /// pruned.
    ///
    /// <c>run_revisions.request_id</c> and <c>candidate_reviews.request_id</c> are UNIQUE, so a
    /// replay arriving after the retention window would otherwise die on the constraint and be
    /// reported as <c>ERR_INTERNAL</c> (review finding M-7). Audit rows or permanent-deletion tombstones retain
    /// execution identity. The request types in <c>RetainedRequestPredicate</c> - baselines, reflections, batch
    /// parents, character profile and identity requests - retain a marker after their response expires; any
    /// surviving legacy baseline audit also proves execution. A missing response therefore means
    /// a conflict rather than a replay. Runs in the caller's transaction so the
    /// answer cannot race the write.
    /// </summary>
    /// <param name="requestId">Client-generated request id.</param>
    /// <param name="transaction">Enclosing transaction, or null for a standalone read.</param>
    public bool WasAppliedBeforePrune(string requestId, SqliteTransaction? transaction = null)
    {
        ArgumentException.ThrowIfNullOrEmpty(requestId);

        return transaction is null
            ? _database.Read(_ => AppliedLookup(requestId, transaction: null))
            : AppliedLookup(requestId, transaction);
    }

    private bool AppliedLookup(string requestId, SqliteTransaction? transaction)
    {
        requestId = _database.RequestIds.Resolve(requestId, _database, transaction);
        using var command = _database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText =
            "SELECT EXISTS(SELECT 1 FROM run_revisions WHERE request_id = $request_id) " +
            "OR EXISTS(SELECT 1 FROM candidate_reviews WHERE request_id = $request_id) " +
            "OR EXISTS(SELECT 1 FROM run_import_batches WHERE request_id = $request_id) " +
            "OR EXISTS(SELECT 1 FROM ipc_idempotency WHERE request_id = $request_id AND " + RetainedRequestPredicate + ") " +
            "OR EXISTS(SELECT 1 FROM ipc_request_tombstones WHERE request_id = $request_id);";
        command.Parameters.AddWithValue("$request_id", requestId);
        if (Convert.ToInt64(command.ExecuteScalar(), System.Globalization.CultureInfo.InvariantCulture) != 0)
            return true;
        // Older versions deleted the response even for baselines. The surviving display
        // history is still evidence, including when another message type reuses this id.
        return new SettingsRepository(_database, _clock).ReadAllBaselineAudit(transaction)
            .Any(entry => string.Equals(entry.RequestId, requestId, StringComparison.OrdinalIgnoreCase));
    }

    /// <summary>
    /// Retains execution ids from surviving legacy baseline history before the next baseline
    /// update can rotate that evidence out. Existing replay responses are never overwritten.
    /// </summary>
    /// <param name="history">Existing audit entries, read in the caller's transaction.</param>
    /// <param name="transaction">Baseline mutation transaction; recovery rolls back with it.</param>
    internal void RememberBaselineHistory(IReadOnlyList<BaselineAuditEntry> history, SqliteTransaction transaction)
    {
        using var command = _database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText =
            "INSERT OR IGNORE INTO ipc_idempotency (request_id, message_type, response_json, created_at_utc) " +
            "VALUES ($request_id, $baseline_type, 'null', $created);";
        var requestId = command.Parameters.Add("$request_id", SqliteType.Text);
        var created = command.Parameters.Add("$created", SqliteType.Text);
        command.Parameters.AddWithValue("$baseline_type", BaselineMessageType);
        foreach (var entry in history)
        {
            if (!Guid.TryParseExact(entry.RequestId, "D", out _) || !UtcTimestamp.TryParse(entry.ChangedAtUtc, out _))
                continue;
            _database.RequestIds.Note(entry.RequestId);
            requestId.Value = entry.RequestId;
            created.Value = entry.ChangedAtUtc;
            command.ExecuteNonQuery();
        }
    }

    /// <summary>Refuses delayed requests without returning any permanently deleted content.</summary>
    public void ThrowIfPurgedRequest(string requestId, SqliteTransaction? transaction = null, string? previewId = null)
    {
        if (transaction is null)
            _database.Read(_ => ResolveUnpurgedRequest(requestId, null, previewId));
        else
            ResolveUnpurgedRequest(requestId, transaction, previewId);
    }

    internal string ResolveUnpurgedRequest(string requestId, SqliteTransaction? transaction, string? previewId)
    {
        var storedId = _database.RequestIds.Resolve(requestId, _database, transaction);
        ThrowIfPurgedRequestCore(storedId, transaction, previewId);
        return storedId;
    }

    private void ThrowIfPurgedRequestCore(string requestId, SqliteTransaction? transaction, string? previewId)
    {
        using var command = _database.CreateCommand(); command.Transaction = transaction;
        command.CommandText = "SELECT EXISTS(SELECT 1 FROM ipc_request_tombstones WHERE request_id=$id OR preview_id=$preview);";
        command.Parameters.AddWithValue("$id", requestId);
        command.Parameters.AddWithValue("$preview", (object?)previewId ?? DBNull.Value);
        if (Convert.ToInt64(command.ExecuteScalar(), System.Globalization.CultureInfo.InvariantCulture) != 0)
            throw new CollectorException(ErrorCodes.IdempotencyConflict,
                CollectorTexts.IdempotencyPurgedRun(),
                new Dictionary<string, object?> { ["request_id"] = requestId, ["reason"] = "RECORD_PURGED" }, field: "request_id");
    }

    /// <summary>Prevents a new import preview from recreating an erased stable ID or source fingerprint.</summary>
    public bool IsPurgedRun(string runId, string? sourceFingerprint = null, SqliteTransaction? transaction = null)
    {
        if (transaction is null) return _database.Read(_ => PurgedRunLookup(runId, sourceFingerprint, null));
        return PurgedRunLookup(runId, sourceFingerprint, transaction);
    }

    private bool PurgedRunLookup(string runId, string? fingerprint, SqliteTransaction? transaction)
    {
        using var command = _database.CreateCommand(); command.Transaction = transaction;
        command.CommandText = "SELECT EXISTS(SELECT 1 FROM purged_run_tombstones WHERE run_id=$id OR source_fingerprint=$fingerprint);";
        command.Parameters.AddWithValue("$id", runId);
        command.Parameters.AddWithValue("$fingerprint", (object?)fingerprint ?? DBNull.Value);
        return Convert.ToInt64(command.ExecuteScalar(), System.Globalization.CultureInfo.InvariantCulture) != 0;
    }

    /// <summary>Records the response of an applied request. Must run in the same transaction as the change.</summary>
    /// <param name="requestId">Client-generated request id.</param>
    /// <param name="messageType">Message type, for diagnostics.</param>
    /// <param name="responseJson">Serialized response payload to replay later.</param>
    /// <param name="transaction">Enclosing transaction.</param>
    public void Store(string requestId, string messageType, string responseJson, SqliteTransaction transaction)
    {
        ArgumentException.ThrowIfNullOrEmpty(requestId);
        ArgumentException.ThrowIfNullOrEmpty(messageType);
        ArgumentNullException.ThrowIfNull(responseJson);
        ArgumentNullException.ThrowIfNull(transaction);

        using var command = _database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText =
            "INSERT INTO ipc_idempotency (request_id, message_type, response_json, created_at_utc) " +
            "VALUES ($request_id, $message_type, $response_json, $created);";
        command.Parameters.AddWithValue("$request_id", requestId);
        _database.RequestIds.Note(requestId);
        command.Parameters.AddWithValue("$message_type", messageType);
        command.Parameters.AddWithValue("$response_json", responseJson);
        command.Parameters.AddWithValue("$created", UtcTimestamp.ToText(UtcTimestamp.Truncate(_clock.UtcNow)));
        command.ExecuteNonQuery();

        Prune(transaction);
    }

    /// <summary>
    /// Removes expired response bodies in the caller's transaction. Rows of the request types in
    /// <c>RetainedRequestPredicate</c> - baseline, reflection, batch-parent, character profile and
    /// identity rows - become JSON-null execution markers; other rows rely on durable audit or
    /// permanent-deletion tombstones. Existing responses are converted without a migration.
    ///
    /// It runs here rather than on a timer because this is the only moment the table is known
    /// to be growing, and because a sweep in the same transaction as the insert cannot leave
    /// the table half-pruned if the mutation is rolled back. The comparison is a plain string
    /// one: <c>created_at_utc</c> is stored as UTC ISO-8601, which sorts lexicographically.
    /// </summary>
    /// <param name="transaction">Transaction the new row was written in.</param>
    private void Prune(SqliteTransaction transaction)
    {
        var cutoff = UtcTimestamp.Truncate(_clock.UtcNow) - RetentionWindow;

        using var command = _database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText =
            "UPDATE ipc_idempotency SET response_json = 'null' " +
            "WHERE created_at_utc < $cutoff AND " + RetainedRequestPredicate + " AND response_json <> 'null'; " +
            "DELETE FROM ipc_idempotency WHERE created_at_utc < $cutoff AND NOT (" + RetainedRequestPredicate + ");";
        command.Parameters.AddWithValue("$cutoff", UtcTimestamp.ToText(cutoff));
        command.ExecuteNonQuery();
    }
}
