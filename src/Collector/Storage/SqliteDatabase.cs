using System.Data;
using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Export;
using Microsoft.Win32.SafeHandles;

namespace MentorRecorder.Collector.Storage;

/// <summary>
/// The one and only writer of the SQLite file (docs/architecture.md section 2.1).
///
/// Opening a database always performs, in this order: pragma setup, an integrity check, a
/// verified copy of the file when an older schema is about to be upgraded, and the forward
/// migration inside a single transaction. A failure never leaves a partially migrated file: it
/// surfaces as <c>ERR_DB_INTEGRITY</c>, or as the retryable <c>ERR_DB_BUSY</c> when the file is
/// locked by another program (<see cref="RefusalToOpen"/>).
/// </summary>
public sealed class SqliteDatabase : IDisposable
{
    private readonly SqliteConnection _connection;
    private readonly Func<string, SqliteConnection> _openReadOnly;
    private readonly bool _canOpenSnapshot;
    private readonly object _gate = new();
    // Snapshots share the writer's hints. Only the database can prove that a request was applied.
    internal RequestIdSpellings RequestIds { get; private init; } = new();
    private RunIdSpellings RunIds { get; init; } = new();

    private bool _disposed;

    // Elevated, the -wal and -shm held from before SQLite opened them until the last close (HoldSideFiles); null otherwise
    // and on every read-only snapshot view.
    private SafeFileHandle[]? _sideFiles;

    /// <summary>Returns null when a UUID identifies several legacy records or tombstones.</summary>
    internal string? StoredRunIdOrNull(string id) => RunIds.Resolve(this, id);

    /// <summary>Refuse a targeted operation if the wire UUID has no unique primary-key spelling.</summary>
    internal string StoredRunId(string id) => StoredRunIdOrNull(id) ?? throw CollectorException.NotFound(id);

    // Stopwatch timestamp of the moment a live-capture write began to wait for _gate; 0 while none waits.
    private long _liveCaptureWaitingSince;

    // The database whose gate waits this thread announces as live-capture waits (AnnounceLiveCaptureWaits);
    // null on every thread outside such a scope.
    [ThreadStatic]
    private static SqliteDatabase? _announcingLiveCapture;

    // The database whose gate this thread waits for only briefly (BoundGateWaits); null outside such a scope.
    [ThreadStatic]
    private static SqliteDatabase? _boundingGateWaits;

    // The capture pipeline's lock (AnnounceWaitsUnder): a thread that waits for the gate while holding it is announced
    // as a live-capture wait. Null until a pipeline over this database registers it.
    private object? _liveCaptureLock;

    // Threads blocked waiting for _gate right now (GateWaiters).
    private int _gateWaiters;

    private SqliteDatabase(
        SqliteConnection connection, string path, int schemaVersion, Func<string, SqliteConnection> openReadOnly,
        TimeZoneInfo? snapshotZone = null)
    {
        _connection = connection;
        Path = path;
        SchemaVersion = schemaVersion;
        _openReadOnly = openReadOnly;
        _canOpenSnapshot = snapshotZone is null && System.IO.Path.IsPathFullyQualified(connection.DataSource)
            && File.Exists(path);
        // The writer and every read-only snapshot view (ReadSnapshot) run the repositories' queries,
        // whose days are cut in the 显示时区. The bare read-only connections of the integrity check,
        // the backup and the candidate-evidence export run no such query and go without.
        DisplayZoneSqlFunctions.Register(connection, snapshotZone);
    }

    /// <summary>Absolute path of the database file.</summary>
    public string Path { get; }

    /// <summary>Schema version after migration.</summary>
    public int SchemaVersion { get; private set; }

    /// <summary>
    /// Opens (creating when absent) the database at <paramref name="path"/> and brings it to
    /// the highest schema version this build supports.
    /// </summary>
    /// <param name="path">Database file path.</param>
    /// <param name="clock">Clock used to stamp migration rows.</param>
    public static SqliteDatabase Open(string path, IClock clock) => Open(path, clock, openReadOnly: null);

    /// <summary>
    /// <see cref="Open(string, IClock)"/> with the read-only connection the backup and the
    /// integrity check run on supplied by the caller, so a test can make that connection fail.
    /// </summary>
    /// <param name="path">Database file path.</param>
    /// <param name="clock">Clock used to stamp migration rows.</param>
    /// <param name="openReadOnly">Opens a read-only connection to a file; the real one when null.</param>
    /// <param name="beforeSqliteOpens">
    /// Called after the checks, just before SQLite opens the file: a seam for the test that tries to put a link in place
    /// of a file SQLite keeps beside it in that instant; null in the shipping Collector.
    /// </param>
    internal static SqliteDatabase Open(
        string path, IClock clock, Func<string, SqliteConnection>? openReadOnly, Action? beforeSqliteOpens = null)
    {
        ArgumentException.ThrowIfNullOrEmpty(path);
        ArgumentNullException.ThrowIfNull(clock);

        var fullPath = System.IO.Path.GetFullPath(path);
        DatabasePaths.EnsureParentDirectory(fullPath);
        RequirePlainDatabaseFiles(fullPath);
        // Replay opens a database without a serve lease. Keep its checked name stable until SQLite has
        // its own handle. The serve lease independently needs the file identity before it opens the host.
        using var mainFile = DataRootFile.IsGuarded(fullPath)
            ? DataRootFile.OpenHandle(fullPath, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.ReadWrite)
            : null;
        var sideFiles = HoldSideFiles(fullPath);

        var builder = new SqliteConnectionStringBuilder
        {
            DataSource = fullPath,
            Mode = SqliteOpenMode.ReadWriteCreate,
            Cache = SqliteCacheMode.Private,
            Pooling = false,
            ForeignKeys = true,
            DefaultTimeout = 5,
        };

        var connection = new SqliteConnection(builder.ConnectionString);
        try
        {
            beforeSqliteOpens?.Invoke();
            connection.Open();
            ApplyPragmas(connection);
            VerifyIntegrity(connection, fullPath);
            var applied = MigrationRunner.ReadAppliedMigrations(connection);
            var priorVersion = applied.Count == 0 ? 0 : applied.Keys.Max();
            var database = new SqliteDatabase(connection, fullPath, priorVersion, openReadOnly ?? OpenReadOnlyConnection)
            {
                _sideFiles = sideFiles,
            };
            string? snapshot = null;
            if (priorVersion > 0 && priorVersion < MigrationRunner.LatestVersion)
            {
                // Every upgrade keeps a verified copy of the file as the previous version left it, so
                // that version can still open the user's history (audit 2026-10-20 H1-2; the daily
                // backup is taken after connecting, so on upgrade day it is already the new schema).
                // The copy is named outside the ordinary rolling-backup pattern and never pruned; only
                // the copy of an upgrade that then fails is removed again, below.
                snapshot = TakePreUpgradeSnapshot(database, fullPath, priorVersion, clock);
            }

            int version;
            try
            {
                version = MigrationRunner.MigrateToLatest(connection, clock);
            }
            catch
            {
                // The migration rolled back, so the file is still the copy's twin. A failure that
                // repeats on every start must not leave one more full copy each time (audit
                // 2026-11-03 H1-2); the upgrade that succeeds takes its own.
                DiscardSnapshot(snapshot);
                throw;
            }

            database.SchemaVersion = version;
            database.RequestIds.Load(connection);
            return database;
        }
        catch (SqliteException ex)
        {
            Release(sideFiles);
            connection.Dispose();
            throw RefusalToOpen(ex, fullPath);
        }
        catch
        {
            Release(sideFiles);
            connection.Dispose();
            throw;
        }
    }

    /// <summary>
    /// Elevated, refuses to let SQLite open the database when it, or a file SQLite keeps beside it, is there as anything
    /// but a plain file of one name in the pinned data directory (docs/privacy-boundary.md section 4.4): SQLite opens and
    /// creates them by name, so a link left in their place would be written through. Not elevated, nothing is checked.
    ///
    /// Nothing narrower is available: <c>SQLITE_FCNTL_PERSIST_WAL</c>, which would keep SQLite from deleting the
    /// <c>-wal</c> by name when it closes, needs <c>sqlite3_file_control</c>, which SQLitePCLRaw 3.0.5 does not expose.
    /// It is not needed for that deletion either: the data directory stays held, so the name is deleted there, and a
    /// deletion by name removes a link, never what it points to. The <c>-wal</c> and <c>-shm</c> are then held from
    /// before SQLite opens them (<see cref="HoldSideFiles"/>); the <c>-journal</c> cannot be: SQLite makes and removes it
    /// for one transaction, in WAL mode only the switch of a new database into it.
    /// </summary>
    /// <param name="fullPath">The database file.</param>
    internal static void RequirePlainDatabaseFiles(string fullPath)
    {
        foreach (var suffix in new[] { string.Empty, "-wal", "-shm", "-journal" })
        {
            DataRootFile.RequirePlainOrAbsent(fullPath + suffix);
        }
    }

    /// <summary>
    /// Elevated, makes the <c>-wal</c> and <c>-shm</c> beside the database - or opens them, when a run left them - as plain
    /// files of one name in the pinned data directory (<see cref="DataRootFile.OpenHandle"/>), and holds them, shared for
    /// reading and writing but not for deleting, until the database closes (review 2026-12-17, M2). SQLite opens them by
    /// name; held from before that, neither can be removed or renamed to put a link in its place, between the check above
    /// and SQLite's own open or later. SQLite uses them as it would have made them: an empty <c>-wal</c> reads as none,
    /// and it opens both shared for reading and writing itself. Not elevated, null: nothing is held.
    /// </summary>
    /// <param name="fullPath">The database file.</param>
    private static SafeFileHandle[]? HoldSideFiles(string fullPath)
    {
        if (!DataRootFile.IsGuarded(fullPath))
        {
            return null;
        }

        var held = new List<SafeFileHandle>(2);
        try
        {
            foreach (var suffix in new[] { "-wal", "-shm" })
            {
                held.Add(DataRootFile.OpenHandle(
                    fullPath + suffix, FileMode.OpenOrCreate, FileAccess.Read, FileShare.ReadWrite));
            }

            return held.ToArray();
        }
        catch
        {
            Release(held.ToArray());
            throw;
        }
    }

    private static void Release(SafeFileHandle[]? handles)
    {
        foreach (var handle in handles ?? Array.Empty<SafeFileHandle>())
        {
            handle.Dispose();
        }
    }

    /// <summary>
    /// Writes the verified pre-upgrade copy into the <c>backups</c> folder next to the database and returns its path.
    /// A copy that cannot be written or fails its check stops the upgrade; the person reads a refusal to start that
    /// says so and names the database, not an export's or a backup's message (audit 2026-11-03 H1-3).
    /// </summary>
    /// <param name="database">The database being opened.</param>
    /// <param name="fullPath">The database file.</param>
    /// <param name="priorVersion">The schema version the file is at.</param>
    /// <param name="clock">Clock that stamps the copy's name.</param>
    private static string TakePreUpgradeSnapshot(SqliteDatabase database, string fullPath, int priorVersion, IClock clock)
    {
        var name = "pre_schema_" + priorVersion.ToString(System.Globalization.CultureInfo.InvariantCulture) + "_upgrade_"
            + clock.UtcNow.ToUniversalTime().ToString("yyyyMMdd_HHmmss", System.Globalization.CultureInfo.InvariantCulture)
            + "_" + Guid.NewGuid().ToString("N") + ".db";
        try
        {
            var snapshot = ExportPaths.Resolve(System.IO.Path.Combine(
                System.IO.Path.GetDirectoryName(fullPath)!, "backups", name));
            ExportPaths.PrepareDestination(snapshot, overwrite: false);
            database.BackupDatabase(snapshot, overwrite: false);
            return snapshot;
        }
        catch (Exception ex) when (ex is CollectorException { Code: ErrorCodes.ExportFailed }
                                       or IOException or UnauthorizedAccessException)
        {
            throw new CollectorException(
                ErrorCodes.DbIntegrity,
                CollectorTexts.StartupPreUpgradeCopyFailed(fullPath),
                new Dictionary<string, object?> { ["snapshot_name"] = name },
                inner: ex);
        }
    }

    /// <summary>Removes the copy an upgrade that did not happen took; best effort, the refusal is what matters.</summary>
    /// <param name="snapshot">The copy, or null when none was taken.</param>
    private static void DiscardSnapshot(string? snapshot)
    {
        if (snapshot is null) return;
        try
        {
            DataRootFile.Delete(snapshot);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            // The refusal that follows is the error the person needs; a copy left behind is only
            // disk space, and the next upgrade attempt does not depend on it.
        }
    }

    /// <summary>
    /// The refusal to open for a failure SQLite itself reported - a file that is not a database,
    /// one locked by another program, a folder that cannot be written. These used to leave Open as
    /// a raw <see cref="SqliteException"/> that nothing above it caught, so the process died as an
    /// unhandled exception instead of exiting with code 3 (audit 2026-10-03, OF-4). The sentence is
    /// the one the person sees, so it says what is true and names the file; SQLite's own words go
    /// to the log with the inner exception.
    /// </summary>
    /// <param name="ex">What SQLite raised.</param>
    /// <param name="path">The database file.</param>
    internal static CollectorException RefusalToOpen(SqliteException ex, string path)
    {
        ArgumentNullException.ThrowIfNull(ex);
        var details = new Dictionary<string, object?> { ["sqlite_error"] = ex.SqliteErrorCode };
        if (ex.SqliteErrorCode is 5 or 6)
        {
            return new CollectorException(
                ErrorCodes.DbBusy,
                CollectorTexts.StartupDbLocked(path),
                details,
                retryable: true,
                inner: ex);
        }

        // One sentence per cause, so each one can be translated whole.
        var refusal = ex.SqliteErrorCode switch
        {
            11 or 26 => CollectorTexts.StartupDbOpenDamaged(path),
            8 or 14 or 23 => CollectorTexts.StartupDbOpenAccess(path),
            13 => CollectorTexts.StartupDbOpenDiskFull(path),
            _ => CollectorTexts.StartupDbOpenIo(path),
        };
        return new CollectorException(
            ErrorCodes.DbIntegrity,
            refusal,
            details,
            inner: ex);
    }

    private static void ApplyPragmas(SqliteConnection connection)
    {
        // WAL keeps readers from blocking the single writer; FULL synchronous is the
        // conservative choice for a file the user cannot regenerate. busy_timeout bounds
        // lock waiting so a stuck writer becomes ERR_DB_BUSY instead of a hang.
        Execute(connection, "PRAGMA journal_mode = WAL;");
        Execute(connection, "PRAGMA synchronous = FULL;");
        Execute(connection, "PRAGMA foreign_keys = ON;");
        Execute(connection, "PRAGMA busy_timeout = 5000;");
        Execute(connection, "PRAGMA temp_store = MEMORY;");
    }

    private static void VerifyIntegrity(SqliteConnection connection, string path)
    {
        using var command = connection.CreateCommand();
        command.CommandText = "PRAGMA integrity_check;";
        var result = command.ExecuteScalar() as string;
        if (!string.Equals(result, "ok", StringComparison.OrdinalIgnoreCase))
        {
            // This is not a read-only mode, whatever the message used to claim. Throwing here ends
            // Open before it ever returns an instance, CollectorHost passes it up unchanged, and the
            // process exits with code 3 without opening the pipe - so BackupDatabase, which is an
            // instance method on this class, is out of reach too (2026-09-21 full audit, finding 15).
            // The message therefore says only what is true and what the person can act on: the
            // software will not start, and the file is theirs to copy somewhere safe first.
            throw new CollectorException(
                ErrorCodes.DbIntegrity,
                CollectorTexts.StartupDbIntegrityFailed(path),
                new Dictionary<string, object?> { ["integrity_check"] = result });
        }
    }

    private static void Execute(SqliteConnection connection, string sql)
    {
        using var command = connection.CreateCommand();
        command.CommandText = sql;
        command.ExecuteNonQuery();
    }

    /// <summary>Creates a command on this database's connection.</summary>
    public SqliteCommand CreateCommand()
    {
        ObjectDisposedException.ThrowIf(_disposed, this);
        return _connection.CreateCommand();
    }

    /// <summary>
    /// Compare only on this writer connection. total_changes includes this connection's writes
    /// (even rolled-back ones), data_version covers commits by other connections. Never wait for
    /// the writer or let a pending transaction supply a reusable result.
    /// </summary>
    internal (long Local, long External)? TryGetChangeVersion()
    {
        if (!_canOpenSnapshot || Monitor.IsEntered(_gate) || !Monitor.TryEnter(_gate))
            return null;
        try
        {
            using var command = CreateCommand();
            if (command.Transaction is not null) return null;
            command.CommandText = "SELECT total_changes();";
            var local = (long)command.ExecuteScalar()!;
            command.CommandText = "PRAGMA data_version;";
            return (local, (long)command.ExecuteScalar()!);
        }
        catch (SqliteException ex) when (ex.SqliteErrorCode is 5 or 6)
        {
            return null;
        }
        finally
        {
            Monitor.Exit(_gate);
        }
    }

    /// <summary>
    /// Use a separate WAL reader for normal queries. Nested reads must see their enclosing
    /// transaction, including uncommitted changes. A private in-memory database cannot be reopened.
    /// </summary>
    internal T ReadConsistent<T>(Func<SqliteDatabase, SqliteTransaction, T> read, TimeZoneInfo? displayZone = null)
    {
        ArgumentNullException.ThrowIfNull(read);
        if (_canOpenSnapshot && !Monitor.IsEntered(_gate))
            return ReadSnapshot(read, displayZone: displayZone);

        return Read(connection =>
        {
            // Microsoft.Data.Sqlite binds a newly created command to the active transaction.
            using var command = connection.CreateCommand();
            if (command.Transaction is { } current) return read(this, current);
            using var transaction = connection.BeginTransaction(IsolationLevel.Serializable, deferred: true);
            return read(this, transaction);
        });
    }

    /// <summary>
    /// 在独立只读连接的同一延迟事务中读取快照，不取得实时写入连接的门闩。
    /// 第一次实际读取确定 WAL 快照；后续分页及附件查询必须使用传入的事务。
    /// 显示时区在创建快照时固定，避免仅有日期的记录在后续页改变排序位置。
    /// </summary>
    /// <typeparam name="T">全部物化后的读取结果，不得返回尚未消费的 reader 或枚举。</typeparam>
    /// <param name="read">仅在回调期间有效的只读数据库视图和事务；不得保存或释放它们。</param>
    /// <param name="cancellationToken">在打开连接前和结束读取前检查的取消请求。</param>
    /// <param name="displayZone">与查询缓存键一致的显示时区，省略时在打开快照前读取。</param>
    internal T ReadSnapshot<T>(
        Func<SqliteDatabase, SqliteTransaction, T> read, CancellationToken cancellationToken = default,
        TimeZoneInfo? displayZone = null)
    {
        ArgumentNullException.ThrowIfNull(read);
        ObjectDisposedException.ThrowIf(_disposed, this);
        cancellationToken.ThrowIfCancellationRequested();
        try
        {
            // This view owns only its read-only connection and its own gate. Reusing the
            // repository against it keeps filtering and attachment hydration in one place.
            var zone = displayZone ?? DisplayTimeZone.Current;
            using var snapshot = new SqliteDatabase(_openReadOnly(Path), Path, SchemaVersion, _openReadOnly, zone)
            {
                RequestIds = RequestIds,
                RunIds = RunIds,
            };
            using var transaction = snapshot._connection.BeginTransaction(IsolationLevel.Serializable, deferred: true);
            var result = read(snapshot, transaction);
            cancellationToken.ThrowIfCancellationRequested();
            return result;
        }
        catch (SqliteException ex) when (ex.SqliteErrorCode is 5 or 6)
        {
            throw new CollectorException(
                ErrorCodes.DbBusy, CollectorTexts.DatabaseBusyRetry(), retryable: true, inner: ex);
        }
    }

    /// <summary>
    /// Runs <paramref name="work"/> inside a transaction, serialised against every other
    /// caller. Committed on success, rolled back on any exception.
    /// </summary>
    /// <typeparam name="T">Result type.</typeparam>
    /// <param name="work">Unit of work; receives the open transaction.</param>
    public T RunInTransaction<T>(Func<SqliteTransaction, T> work)
    {
        ArgumentNullException.ThrowIfNull(work);
        ObjectDisposedException.ThrowIf(_disposed, this);

        EnterGate();
        try
        {
            ObjectDisposedException.ThrowIf(_disposed, this);
            try
            {
                // BeginTransaction 本身也会因其他连接持锁而失败；与提交错误统一映射。
                // 未提交的事务由 Dispose 回滚，包括 work 抛出的非 SQLite 异常。
                using var transaction = _connection.BeginTransaction(IsolationLevel.Serializable);
                var result = work(transaction);
                transaction.Commit();
                return result;
            }
            catch (SqliteException ex) when (ex.SqliteErrorCode is 5 or 6)
            {
                throw new CollectorException(
                    ErrorCodes.DbBusy,
                    CollectorTexts.DatabaseBusyRetry(),
                    retryable: true,
                    inner: ex);
            }
        }
        finally
        {
            Monitor.Exit(_gate);
        }
    }

    /// <summary>
    /// Waits cancellably for the shared database gate, then rolls back if cancellation is
    /// observed before committing. A successful commit is returned even if cancellation
    /// arrives afterwards, so callers can retain and recover their durable receipt.
    /// </summary>
    /// <typeparam name="T">Result type.</typeparam>
    /// <param name="work">Unit of work; receives the open transaction.</param>
    /// <param name="cancellationToken">Cancels gate admission and uncommitted work.</param>
    public T RunInTransaction<T>(Func<SqliteTransaction, T> work, CancellationToken cancellationToken)
    {
        ArgumentNullException.ThrowIfNull(work);
        if (!cancellationToken.CanBeCanceled) return RunInTransaction(work);
        return Read(_ => RunInTransaction(transaction =>
        {
            cancellationToken.ThrowIfCancellationRequested();
            var result = work(transaction);
            // This is the last cancellation check before the existing transaction commits.
            // Throwing here disposes that transaction and rolls back receipts with the rows.
            cancellationToken.ThrowIfCancellationRequested();
            return result;
        }), cancellationToken);
    }

    /// <summary>Runs <paramref name="work"/> inside a transaction with no result.</summary>
    /// <param name="work">Unit of work; receives the open transaction.</param>
    public void RunInTransaction(Action<SqliteTransaction> work)
    {
        ArgumentNullException.ThrowIfNull(work);
        RunInTransaction<object?>(tx =>
        {
            work(tx);
            return null;
        });
    }

    /// <summary>How long a manual mutation waits for a lock before it gives up, in ms.</summary>
    public const int DefaultBusyTimeoutMs = 5000;

    /// <summary>
    /// How long one live-capture write waits for a lock before it gives up, in ms.
    ///
    /// The capture path retries three times, so this bounds a locked-database stall at three
    /// seconds rather than fifteen, keeping the pipeline lock off the bounded queue that
    /// carries run-ending messages. Manual mutations keep
    /// <see cref="DefaultBusyTimeoutMs"/>.
    /// </summary>
    public const int LiveCaptureBusyTimeoutMs = 1000;

    /// <summary>
    /// Runs one live-capture unit of work with the short busy timeout, restoring the default
    /// afterwards. Serialised like every other transaction.
    ///
    /// Both budgets must move together: <c>PRAGMA busy_timeout</c> bounds SQLite's own busy
    /// handler, while Microsoft.Data.Sqlite retries every prepare/step until
    /// <see cref="SqliteCommand.CommandTimeout"/>, which defaults to the connection's
    /// <see cref="SqliteConnection.DefaultTimeout"/>. Lowering <c>DefaultTimeout</c> for the
    /// scope also covers the transaction's own <c>BEGIN IMMEDIATE</c>, which the provider
    /// creates without passing through this class.
    /// </summary>
    /// <param name="work">Unit of work; receives the open transaction.</param>
    public void RunLiveCaptureTransaction(Action<SqliteTransaction> work)
    {
        ArgumentNullException.ThrowIfNull(work);
        ObjectDisposedException.ThrowIf(_disposed, this);

        // The busy budgets below apply only once the gate is held; the wait for the gate itself is
        // announced so a long unit of work can give way (YieldToLiveCapture).
        EnterGateAnnounced();
        try
        {
            ObjectDisposedException.ThrowIf(_disposed, this);
            var restoreTimeout = _connection.DefaultTimeout;
            _connection.DefaultTimeout = LiveCaptureCommandTimeoutSeconds;
            SetBusyTimeout(LiveCaptureBusyTimeoutMs);
            try
            {
                RunInTransaction(work);
            }
            finally
            {
                SetBusyTimeout(DefaultBusyTimeoutMs);
                _connection.DefaultTimeout = restoreTimeout;
            }
        }
        finally
        {
            Monitor.Exit(_gate);
        }
    }

    /// <summary>
    /// How long a live-capture write may wait for the gate before a long unit of work that calls
    /// <see cref="YieldToLiveCapture"/> gives way, in ms. While the parser thread waits here, the bounded
    /// decoded-message queue (DropOldest) absorbs the duty's traffic; a long batch held it for seconds
    /// (audit 2026-11-26 H1b-1), this bounds the wait to a fraction of one.
    /// </summary>
    internal const int LiveCaptureYieldAfterMs = 200;

    /// <summary>Whether a live-capture write is waiting for the gate right now.</summary>
    internal bool IsLiveCaptureWaiting => Volatile.Read(ref _liveCaptureWaitingSince) != 0;

    /// <summary>
    /// Until the returned scope is disposed, every wait of this thread for the gate - through
    /// <see cref="RunInTransaction{T}(Func{SqliteTransaction, T})"/> and <see cref="Read{T}(Func{SqliteConnection, T})"/>
    /// as well as <see cref="RunLiveCaptureTransaction"/> - is announced as a live-capture wait, so a long unit
    /// of work that calls <see cref="YieldToLiveCapture"/> gives way to it. The capture pipeline opens one
    /// around each message it accepts: besides the semantic writes, that thread writes the login
    /// identification, parser-error rows, candidate rows and shared-calibration flags through the plain
    /// entry points, and each of those used to wait out a long batch whole (audit 2026-12-02, H1a-1). It
    /// opens one as well around each step it applies to its state machine, a confirmed calibration and a
    /// capture start or stop, whichever thread asks for them: they hold the pipeline's lock while they wait,
    /// and a step half applied must not be refused by an outer <see cref="BoundGateWaits"/> (RV-C1, RV-C2).
    /// An announced wait is never bounded. Scopes nest; the outer one is restored on dispose.
    /// </summary>
    internal GateWaitScope AnnounceLiveCaptureWaits()
    {
        var scope = new GateWaitScope(_announcingLiveCapture, _boundingGateWaits);
        _announcingLiveCapture = this;
        return scope;
    }

    /// <summary>
    /// How long a request answered on a pipe connection's read loop waits for the gate before it is
    /// refused with the retryable <c>ERR_DB_BUSY</c>, in ms. One live-capture write's busy budget
    /// (<see cref="LiveCaptureBusyTimeoutMs"/>): an ordinary holder lets go well within it, while a staged batch or
    /// region-move preview over a large history, an import or a purge holds the gate for seconds.
    /// </summary>
    internal const int ReadLoopGateWaitMs = LiveCaptureBusyTimeoutMs;

    /// <summary>
    /// Until the returned scope is disposed, this thread waits at most <see cref="ReadLoopGateWaitMs"/> for the
    /// gate and is then refused with the retryable <c>ERR_DB_BUSY</c> instead of waiting on. A pipe
    /// connection answers its read-only requests inside one (<c>MessageDispatcher.ReadOnlyMessageTypes</c>), so
    /// a long unit of work holding the gate cannot stall the connection's read loop, and every status poll
    /// behind it, for its whole length (audit 2026-12-02, G2-1). Only where a refusal is harmless: a request
    /// that changes something waits as before (RV-C1, RV-C2). A thread that already holds the gate re-enters
    /// it at once, and an announced wait (<see cref="AnnounceLiveCaptureWaits"/>) inside the scope is not bounded.
    /// </summary>
    internal GateWaitScope BoundGateWaits()
    {
        var scope = new GateWaitScope(_announcingLiveCapture, _boundingGateWaits);
        _boundingGateWaits = this;
        return scope;
    }

    /// <summary>
    /// From now on every wait for the gate by a thread that holds <paramref name="captureLock"/> - the capture pipeline's
    /// lock - is announced as a live-capture wait, as inside <see cref="AnnounceLiveCaptureWaits"/>, unless the thread
    /// waits only briefly (<see cref="BoundGateWaits"/>). The capture thread queues for that lock and nobody knows it
    /// waits, so a holder that waits for the gate unannounced - a request handler confirming, rejecting or importing a
    /// calibration or saving the capture settings, a shared-calibration task binding or withdrawing a code - kept it
    /// there for the whole length of a long batch, purge or import, which never gave way, until the bounded decoded
    /// queue overflowed (review 2026-12-16 M5). Covers every such entry, in whichever file it takes the lock.
    /// </summary>
    /// <param name="captureLock">The lock the capture pipeline over this database serialises on.</param>
    internal void AnnounceWaitsUnder(object captureLock)
    {
        ArgumentNullException.ThrowIfNull(captureLock);
        Volatile.Write(ref _liveCaptureLock, captureLock);
    }

    /// <summary>See <see cref="AnnounceLiveCaptureWaits"/> and <see cref="BoundGateWaits"/>.</summary>
    internal readonly struct GateWaitScope : IDisposable
    {
        private readonly SqliteDatabase? _announcing;
        private readonly SqliteDatabase? _bounding;

        internal GateWaitScope(SqliteDatabase? announcing, SqliteDatabase? bounding)
        {
            _announcing = announcing;
            _bounding = bounding;
        }

        /// <summary>Restores how this thread waited before the scope began.</summary>
        public void Dispose()
        {
            _announcingLiveCapture = _announcing;
            _boundingGateWaits = _bounding;
        }
    }

    /// <summary>
    /// Takes the gate: announced as a live-capture wait inside <see cref="AnnounceLiveCaptureWaits"/>, bounded
    /// inside <see cref="BoundGateWaits"/>, announced again for a thread that holds the capture pipeline's lock
    /// (<see cref="AnnounceWaitsUnder"/>), for this database and a thread that does not hold the gate already.
    /// </summary>
    private void EnterGate()
    {
        if (!Monitor.IsEntered(_gate))
        {
            if (ReferenceEquals(_announcingLiveCapture, this))
            {
                EnterGateAnnounced();
                return;
            }

            if (ReferenceEquals(_boundingGateWaits, this))
            {
                if (!WaitForGate(ReadLoopGateWaitMs))
                    throw new CollectorException(
                        ErrorCodes.DbBusy, CollectorTexts.DatabaseBusy(), retryable: true);
                return;
            }

            if (Volatile.Read(ref _liveCaptureLock) is { } captureLock && Monitor.IsEntered(captureLock))
            {
                EnterGateAnnounced();
                return;
            }
        }

        WaitForGate(Timeout.Infinite);
    }

    /// <summary>Threads waiting for the gate right now; the tests watch it to know a wait has begun.</summary>
    internal int GateWaiters => Volatile.Read(ref _gateWaiters);

    /// <summary>
    /// Takes the gate within <paramref name="millisecondsTimeout"/> (<see cref="Timeout.Infinite"/> waits on), counted in
    /// <see cref="GateWaiters"/> while it waits. A gate that is free, or already held by this thread, is taken uncounted.
    /// </summary>
    private bool WaitForGate(int millisecondsTimeout)
    {
        if (Monitor.TryEnter(_gate))
        {
            return true;
        }

        Interlocked.Increment(ref _gateWaiters);
        try
        {
            return Monitor.TryEnter(_gate, millisecondsTimeout);
        }
        finally
        {
            Interlocked.Decrement(ref _gateWaiters);
        }
    }

    /// <summary>
    /// Takes the gate, marking the wait for <see cref="YieldToLiveCapture"/> meanwhile. Only the first waiter's
    /// mark is kept and only that waiter clears it: live-capture waits come from the thread that holds the
    /// capture pipeline's lock, one at a time.
    /// </summary>
    private void EnterGateAnnounced()
    {
        var waitingSince = System.Diagnostics.Stopwatch.GetTimestamp();
        var announced = Interlocked.CompareExchange(ref _liveCaptureWaitingSince, waitingSince, 0) == 0;
        try
        {
            WaitForGate(Timeout.Infinite);
        }
        finally
        {
            if (announced) Interlocked.CompareExchange(ref _liveCaptureWaitingSince, 0, waitingSince);
        }
    }

    /// <summary>
    /// Called between rows by a long unit of work that holds the gate: an inline or staged batch over the
    /// history, a batch region move and its preview, a purge and the retention pass, an import commit. Never
    /// inside one record's correction, whose refusal would read as a batch's. Throws <c>ERR_DB_BUSY</c>
    /// once a live-capture write has waited <see cref="LiveCaptureYieldAfterMs"/> or longer, so the
    /// caller's transaction rolls back whole and the recording goes first; the request can be sent again
    /// unchanged. Costs one volatile read while no live write waits.
    /// </summary>
    internal void YieldToLiveCapture()
    {
        var since = Volatile.Read(ref _liveCaptureWaitingSince);
        if (since != 0 && System.Diagnostics.Stopwatch.GetElapsedTime(since).TotalMilliseconds >= LiveCaptureYieldAfterMs)
            throw new CollectorException(
                ErrorCodes.DbBusy, CollectorTexts.HistoryBatchYieldedToRecording(), retryable: true);
    }

    /// <summary>
    /// Managed-layer retry budget used for the duration of a live-capture transaction, in
    /// seconds. Kept in step with <see cref="LiveCaptureBusyTimeoutMs"/>: the provider only
    /// accepts whole seconds, so one second is the smallest budget that is not "no budget".
    /// </summary>
    internal const int LiveCaptureCommandTimeoutSeconds = 1;

    /// <summary>Command timeout currently in force on the shared connection, in seconds.</summary>
    internal int CommandTimeoutSeconds => Read(_ => _connection.DefaultTimeout);

    /// <summary>Current <c>busy_timeout</c> of the shared connection, in milliseconds.</summary>
    public int BusyTimeoutMs => Read(_ =>
    {
        using var command = _connection.CreateCommand();
        command.CommandText = "PRAGMA busy_timeout;";
        return Convert.ToInt32(command.ExecuteScalar(), System.Globalization.CultureInfo.InvariantCulture);
    });

    private void SetBusyTimeout(int milliseconds)
    {
        using var command = _connection.CreateCommand();

        // The value is an int constant of this class, never anything a client sent; SQLite
        // does not accept a bound parameter in a PRAGMA.
        command.CommandText = "PRAGMA busy_timeout = " +
            milliseconds.ToString(System.Globalization.CultureInfo.InvariantCulture) + ";";
        command.ExecuteNonQuery();
    }

    /// <summary>Longest problem line <see cref="CheckIntegrity"/> reports.</summary>
    public const int MaxIntegrityDetailLength = 200;

    /// <summary>
    /// How long the read-only connection of the integrity check or the backup waits for a lock. In WAL mode a reader never
    /// waits for the writer, so waiting at all is the exceptional case, and one second bounds it.
    /// </summary>
    private const int IntegrityCheckTimeoutSeconds = 1;

    /// <summary>
    /// Runs <c>PRAGMA integrity_check</c> on its own read-only connection to the file and returns
    /// whether it passed and its first line: <c>ok</c>, or the first problem SQLite named.
    /// Read-only: the check never repairs anything.
    /// </summary>
    /// <remarks>
    /// The check reads the whole file and can take seconds, so it deliberately does not take
    /// <c>_gate</c>: that lock is held by every live-capture write
    /// (<see cref="RunLiveCaptureTransaction"/>). In WAL mode the extra reader and the writer do
    /// not block each other, and the check sees a consistent snapshot. A file too damaged for the
    /// check to run is a failed check carrying SQLite's own message, not an exception; a lock held
    /// elsewhere is <c>ERR_DB_BUSY</c>.
    /// </remarks>
    /// <param name="cancellationToken">
    /// Interrupts the scan: the caller's connection went away, or the host is stopping. SQLite
    /// abandons the statement at its next step and the check ends as cancelled rather than as a
    /// verdict on the file.
    /// </param>
    public IntegrityCheckOutcome CheckIntegrity(CancellationToken cancellationToken = default) =>
        CheckIntegrity(() => _openReadOnly(Path), cancellationToken);

    /// <summary>
    /// <see cref="CheckIntegrity()"/> over a connection supplied by <paramref name="openConnection"/>,
    /// so the tests can hand it a connection that is locked or gone.
    /// </summary>
    /// <param name="openConnection">Opens the connection the check runs on; disposed after use.</param>
    /// <param name="cancellationToken">See <see cref="CheckIntegrity(CancellationToken)"/>.</param>
    internal IntegrityCheckOutcome CheckIntegrity(
        Func<SqliteConnection> openConnection, CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(openConnection);
        ObjectDisposedException.ThrowIf(_disposed, this);
        cancellationToken.ThrowIfCancellationRequested();
        try
        {
            using var connection = openConnection();
            using var command = connection.CreateCommand();
            command.CommandText = "PRAGMA integrity_check;";
            // sqlite3_interrupt on this check's own connection: the running statement fails with
            // SQLITE_INTERRUPT at its next step instead of reading the rest of the file.
            // SqliteCommand.Cancel cannot do this - in Microsoft.Data.Sqlite 8 it is an empty
            // method (audit 2026-10-03, OF-3). The registration is disposed before the connection,
            // and disposing it waits for a callback already running, so the handle is never
            // interrupted after it has been closed. The handle read below is SQLite's own handle for
            // this connection, not a process handle; static rule INJ-009 matches the member name
            // alone, so that line carries an allowance pinned in tools/static-boundary-check/rules.json.
            using var interrupt = cancellationToken.Register(
                static state =>
                {
                    var sqlite = ((SqliteConnection)state!).Handle; // BOUNDARY-ALLOW(INJ-009): SQLite's own connection handle, not a process handle
                    if (sqlite is not null)
                    {
                        SQLitePCL.raw.sqlite3_interrupt(sqlite);
                    }
                },
                connection);
            using var reader = command.ExecuteReader();
            var first = reader.Read() && !reader.IsDBNull(0) ? reader.GetString(0) : string.Empty;
            var passed = string.Equals(first, "ok", StringComparison.OrdinalIgnoreCase);
            return new IntegrityCheckOutcome(passed, passed ? "ok" : ShortDetail(first));
        }
        catch (SqliteException ex) when (ex.SqliteErrorCode is 9 && cancellationToken.IsCancellationRequested)
        {
            throw new OperationCanceledException("数据库校验已中断。", ex, cancellationToken);
        }
        catch (SqliteException ex) when (ex.SqliteErrorCode is 5 or 6)
        {
            throw new CollectorException(
                ErrorCodes.DbBusy, CollectorTexts.DatabaseBusyIntegrityCheck(), retryable: true, inner: ex);
        }
        catch (SqliteException ex)
        {
            return new IntegrityCheckOutcome(false, ShortDetail(ex.Message));
        }
    }

    /// <summary>Opens the read-only connection the integrity check and the backup run on.</summary>
    /// <param name="path">Database file.</param>
    internal static SqliteConnection OpenReadOnlyConnection(string path)
    {
        var builder = new SqliteConnectionStringBuilder
        {
            DataSource = path,
            Mode = SqliteOpenMode.ReadOnly,
            Cache = SqliteCacheMode.Private,
            Pooling = false,
            DefaultTimeout = IntegrityCheckTimeoutSeconds,
        };
        var connection = new SqliteConnection(builder.ConnectionString);
        try
        {
            connection.Open();
            return connection;
        }
        catch
        {
            connection.Dispose();
            throw;
        }
    }

    /// <summary>
    /// The first line of <paramref name="text"/>, redacted like a log line and cut to
    /// <see cref="MaxIntegrityDetailLength"/> characters.
    /// </summary>
    /// <param name="text">What SQLite said.</param>
    internal static string ShortDetail(string text)
    {
        var line = text.Split('\n', 2)[0].Trim();
        if (line.Length == 0)
        {
            line = "integrity_check returned nothing";
        }

        line = Diagnostics.RotatingFileLogger.Sanitize(line);
        return line.Length > MaxIntegrityDetailLength ? line[..MaxIntegrityDetailLength] : line;
    }

    /// <summary>
    /// Where storage components that only hold the database report what they had to work around, such as a
    /// correction whose audit row cannot be read. The host points it at its log once the log exists; nothing is
    /// logged while it is null.
    /// </summary>
    internal Func<Diagnostics.RotatingFileLogger?>? DiagnosticLog { get; set; }

    /// <summary>Runs a read-only <paramref name="work"/> serialised against writers.</summary>
    /// <typeparam name="T">Result type.</typeparam>
    /// <param name="work">Unit of work.</param>
    public T Read<T>(Func<SqliteConnection, T> work)
    {
        ArgumentNullException.ThrowIfNull(work);
        ObjectDisposedException.ThrowIf(_disposed, this);

        EnterGate();
        try
        {
            ObjectDisposedException.ThrowIf(_disposed, this);
            return work(_connection);
        }
        finally
        {
            Monitor.Exit(_gate);
        }
    }

    /// <summary>Like <see cref="Read{T}(Func{SqliteConnection, T})"/>, but gate admission can be cancelled.</summary>
    /// <typeparam name="T">Result type.</typeparam>
    /// <param name="work">Read-only work; the shared connection remains owned by this database.</param>
    /// <param name="cancellationToken">Cancels waiting; work checks it while running when needed.</param>
    public T Read<T>(Func<SqliteConnection, T> work, CancellationToken cancellationToken)
    {
        ArgumentNullException.ThrowIfNull(work);
        ObjectDisposedException.ThrowIf(_disposed, this);
        if (!cancellationToken.CanBeCanceled) return Read(work);
        cancellationToken.ThrowIfCancellationRequested();
        var entered = false;
        try
        {
            // Keep the existing reentrant monitor used by all other database operations.
            // The short waits only observe cancellation; they do not change the lock budget.
            if (!(entered = Monitor.TryEnter(_gate)))
            {
                Interlocked.Increment(ref _gateWaiters);
                try
                {
                    while (!(entered = Monitor.TryEnter(_gate, millisecondsTimeout: 50)))
                        cancellationToken.ThrowIfCancellationRequested();
                }
                finally
                {
                    Interlocked.Decrement(ref _gateWaiters);
                }
            }

            cancellationToken.ThrowIfCancellationRequested();
            return Read(work);
        }
        finally
        {
            if (entered) Monitor.Exit(_gate);
        }
    }

    /// <summary>
    /// Writes a consistent copy of the database to <paramref name="targetPath"/> using
    /// VACUUM INTO a temporary file, verifies it, then atomically publishes the copy.
    /// A failed write or integrity check preserves an existing destination.
    /// </summary>
    /// <remarks>
    /// The copy reads the whole file, so like <see cref="CheckIntegrity(CancellationToken)"/> it runs
    /// on a read-only connection of its own and never takes <c>_gate</c>. Under the gate it stalled
    /// every live-capture write - and with it the parser thread - for as long as the copy took
    /// (audit 2026-10-03, OG-7). In WAL mode the copy is a consistent snapshot of what was committed
    /// when it began, and the writer is not blocked meanwhile.
    /// </remarks>
    /// <param name="targetPath">Destination file; must not already exist unless <paramref name="overwrite"/> is set.</param>
    /// <param name="overwrite">Whether an existing destination may be replaced.</param>
    public BackupOutcome BackupDatabase(string targetPath, bool overwrite)
    {
        ArgumentException.ThrowIfNullOrEmpty(targetPath);
        ObjectDisposedException.ThrowIf(_disposed, this);

        var fullPath = System.IO.Path.GetFullPath(targetPath);
        try
        {
            using var pending = new AtomicExportFile(fullPath, overwrite);
            // SQLite writes the staging file by name; elevated, it is held meanwhile so nothing can put a link there.
            using (pending.HoldForPathWriter())
            using (var connection = _openReadOnly(Path))
            using (var command = connection.CreateCommand())
            {
                command.CommandText = "VACUUM INTO $target;";
                command.Parameters.AddWithValue("$target", pending.TemporaryPath);
                command.ExecuteNonQuery();
            }

            var byteCount = new FileInfo(pending.TemporaryPath).Length;
            pending.Commit(VerifyCopy);
            return new BackupOutcome(fullPath, byteCount, IntegrityCheckPassed: true);
        }
        catch (Exception ex) when (ex is SqliteException or IOException or UnauthorizedAccessException)
        {
            throw new CollectorException(
                ErrorCodes.ExportFailed,
                CollectorTexts.ExportBackupFailed(),
                new Dictionary<string, object?> { ["target_path"] = fullPath },
                inner: ex);
        }
    }

    /// <summary>
    /// Integrity check of a staged copy, on a read-only connection opened like every other one this class
    /// opens, so a test can make the check fail and prove a damaged copy is never published (audit 2026-10-20 H1-5).
    /// </summary>
    private bool VerifyCopy(string path)
    {
        try
        {
            using var connection = _openReadOnly(path);
            using var command = connection.CreateCommand();
            command.CommandText = "PRAGMA integrity_check;";
            return string.Equals(command.ExecuteScalar() as string, "ok", StringComparison.OrdinalIgnoreCase);
        }
        catch (SqliteException)
        {
            return false;
        }
    }

    /// <inheritdoc />
    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        // Every transaction and read runs under the gate. Taking it here means a worker that
        // is still inside a statement - a pipe connection the server gave up draining, say -
        // finishes before the connection goes away, instead of having it disposed under it.
        // The parent watchdog's hard-exit deadline bounds how long that can take.
        WaitForGate(Timeout.Infinite);
        try
        {
            if (_disposed)
            {
                return;
            }

            _disposed = true;

            // The last close deletes the -wal and -shm by name, a deletion the holds would refuse - and SQLite retries a
            // refused one for over a second per file. SQLite has both open itself, not shared for deleting, until then,
            // and so does every read-only connection still open; a deletion by name in the held data directory removes
            // that name alone, never what a link there points to.
            Release(_sideFiles);
            _connection.Dispose();
        }
        finally
        {
            Monitor.Exit(_gate);
        }

        SqliteConnection.ClearAllPools();
    }
}

/// <summary>Outcome of a database backup.</summary>
/// <param name="TargetPath">Absolute path written.</param>
/// <param name="ByteCount">Size of the written file.</param>
/// <param name="IntegrityCheckPassed">Whether the copy passed its own integrity check.</param>
public sealed record BackupOutcome(string TargetPath, long ByteCount, bool IntegrityCheckPassed);

/// <summary>Outcome of <see cref="SqliteDatabase.CheckIntegrity"/>.</summary>
/// <param name="Passed">True when SQLite answered <c>ok</c>.</param>
/// <param name="Detail"><c>ok</c>, or the first problem line, sanitized and at most 200 characters.</param>
public sealed record IntegrityCheckOutcome(bool Passed, string Detail);
