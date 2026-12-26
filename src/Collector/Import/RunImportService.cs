using System.Globalization;
using System.Text.Json.Nodes;
using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Storage;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.Import;

/// <summary>Bounded, read-only previews followed by atomic personal-history merge and durable retry receipts.</summary>
public sealed partial class RunImportService
{
    private sealed record Preview(string Id, string Kind, string? Name, DateTimeOffset Created,
        IReadOnlyList<ImportCandidate> Candidates, IReadOnlySet<string> LegacyBlankKeys, JsonObject? FrozenRender = null, int? PageSize = null, int FrozenBytes = 0)
    {
        /// <summary>
        /// The whole-file key an earlier version gave each row without its own identity, by the own-content
        /// <c>source_key</c> this preview gave it, so a re-check of the same rows still finds what that version
        /// imported or purged (audit 2026-12-02, H2-1).
        /// </summary>
        public IReadOnlyDictionary<string, string> LegacyWholeFileKeys { get; init; } =
            new Dictionary<string, string>(StringComparer.Ordinal);

        // Source row numbers can be sparse in workbooks. Index the immutable preview before taking the writer gate.
        public IReadOnlyDictionary<int, ImportCandidate> ByRowNumber { get; } =
            Candidates.ToDictionary(candidate => candidate.RowNumber);
    }
    private readonly SqliteDatabase _database;
    private readonly IClock _clock;
    private readonly RunRepository _runs;
    private readonly RunImportRepository _imports;
    private readonly RunReflectionRepository _reflections;
    private readonly RunRevisionRepository _revisions;
    private readonly IdempotencyRepository _idempotency;
    private readonly SettingsRepository _settings;
    private readonly long _maxPreviewCacheBytes;
    private readonly Dictionary<string, Preview> _previews = new(StringComparer.Ordinal);
    private readonly object _gate = new();
    public const int MaxRows = 5000;
    public const int MaxPreviews = 8;
    public static readonly TimeSpan PreviewLifetime = TimeSpan.FromMinutes(30);

    /// <summary>Longest verbatim argument a <c>$defs/TextRef</c> carries (contracts/ipc-v1.schema.json).</summary>
    private const int MaxVerbatimArgument = 4000;
    private const int MaxPreviousDutyNameFingerprints = 32;

    public RunImportService(SqliteDatabase database, IClock clock) : this(database, clock, MaxPreviewCacheBytes)
    {
    }

    internal RunImportService(SqliteDatabase database, IClock clock, long maxPreviewCacheBytes)
    {
        if (maxPreviewCacheBytes <= 0) throw new ArgumentOutOfRangeException(nameof(maxPreviewCacheBytes));
        _database = database;
        _clock = clock;
        _maxPreviewCacheBytes = maxPreviewCacheBytes;
        _runs = new RunRepository(database);
        _imports = new RunImportRepository(database);
        _reflections = new RunReflectionRepository(database);
        _revisions = new RunRevisionRepository(database);
        _idempotency = new IdempotencyRepository(database, clock);
        _settings = new SettingsRepository(database, clock);
    }

    /// <summary>No run, reflection, audit or receipt is written while constructing this preview.</summary>
    public JsonObject PreviewSource(string sourceKind, string? filePath = null, string? text = null,
        JsonArray? rows = null, IReadOnlyDictionary<string, string>? columnMapping = null,
        string? timeZone = null, string? sourceName = null, CancellationToken cancellationToken = default,
        int? pageSize = null)
    {
        cancellationToken.ThrowIfCancellationRequested();
        if (pageSize is < 1 or > 100)
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldOutOfRange("page_size", 1, 100), "page_size");
        sourceKind = sourceKind.ToUpperInvariant();
        if (!new[] { "CSV", "XLS", "XLSX", "JSON", "BACKUP", "PASTE", "SCREENSHOT", "ROWS" }.Contains(sourceKind, StringComparer.Ordinal))
            throw CollectorException.BadRequest(CollectorTexts.ImportPreviewKindUnsupported(), "source_kind");
        if (sourceName?.Length > 500) throw CollectorException.BadRequest(CollectorTexts.ImportPreviewSourceNameTooLong(), "source_name");
        if (filePath is not null)
        {
            if (!Path.IsPathFullyQualified(filePath)) throw CollectorException.BadRequest(CollectorTexts.ImportPreviewPathNotAbsolute(), "file_path");
            // Import reads only ordinary local sources; it never changes the source or follows a network destination.
            // The path check is the export one; its refusal is an import request refused, in import words (audit 2026-10-20 H2-7).
            try { Export.ExportPaths.Resolve(filePath, "file_path"); }
            catch (CollectorException refused) when (refused.Code == ErrorCodes.ExportFailed)
            {
                throw CollectorException.BadRequest(refused.Text?.Key switch
                {
                    "export.path.uncheckable" => CollectorTexts.ImportPreviewPathUncheckable(),
                    "export.path.empty" or "export.path.invalid" => CollectorTexts.ImportPreviewPathNotAbsolute(),
                    _ => CollectorTexts.ImportPreviewPathNotLocal(),
                }, "file_path");
            }
        }
        IReadOnlyList<ImportSourceRow> parsed;
        try { parsed = RunImportSourceParser.Parse(sourceKind, filePath, text, rows, columnMapping); }
        catch (Exception failure) when (failure is IOException or InvalidDataException or UnauthorizedAccessException or SqliteException or System.Xml.XmlException or System.Text.Json.JsonException)
        { throw Unreadable(failure); }
        cancellationToken.ThrowIfCancellationRequested();
        if (parsed.Count > MaxRows) throw CollectorException.BadRequest(CollectorTexts.ImportPreviewTooManyRows(), "rows");
        // A row without its own identity is known by its own content and how many identical rows
        // precede it, so adding, removing or moving other rows leaves it recognisable on a later import
        // (audit 2026-10-20 H2-1). Hash the bounded parsed values, never reread a file that could change.
        // The key a row got before (whole parsed snapshot + row number) is still checked, so a file imported
        // by an earlier version and its purge tombstones keep matching.
        var now = UtcTimestamp.Truncate(_clock.UtcNow);
        var blankKeys = new HashSet<string>(StringComparer.Ordinal);
        // A re-check sends the rows back with the own-content key the first reading gave them, and with the
        // Desktop's changes (a default region), so the whole-file key can no longer be computed from them.
        // It is taken from the unexpired preview of the same source that computed it, the newest first.
        var wholeFileKeys = new Dictionary<string, string>(StringComparer.Ordinal);
        if (rows is not null)
        {
            lock (_gate)
                foreach (var cached in _previews.Values.Where(p => p.Kind == sourceKind && p.Name == sourceName
                             && now - p.Created <= PreviewLifetime).OrderByDescending(p => p.Created))
                {
                    blankKeys.UnionWith(cached.LegacyBlankKeys);
                    foreach (var (own, legacy) in cached.LegacyWholeFileKeys)
                        wholeFileKeys.TryAdd(own, legacy);
                }
        }
        var legacyKeys = AssignSourceKeys(parsed, blankKeys, wholeFileKeys, cancellationToken);
        var carriedWholeFileKeys = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var row in parsed)
        {
            if (legacyKeys.GetValueOrDefault(row.RowNumber) is { Length: > 0 } legacy
                && row.Values["source_key"] is JsonValue own && own.TryGetValue<string>(out var ownKey))
                carriedWholeFileKeys.TryAdd(ownKey, legacy);
        }
        var previousDutyNames = SnapshotPreviousDutyNameFingerprints(now, cancellationToken);
        var candidates = parsed.Select(row =>
        {
            cancellationToken.ThrowIfCancellationRequested();
            var candidate = RunImportCandidateNormalizer.Normalize(row, sourceKind, sourceName, timeZone, now,
                legacyKeys.GetValueOrDefault(row.RowNumber));
            // 显式补入的事实与自动推断的事实可能产生相同指纹，不能混用旧表匹配结果。
            if (!candidate.CachePreviousDutyNames || candidate.Run?.ImportMetadata is not { } metadata) return candidate;
            var blank = candidate.BlankIdentity;
            return candidate with
            {
                PreviousDutyNameFingerprints = WithCachedNames(metadata.SourceFingerprint, candidate.PreviousDutyNameFingerprints!),
                BlankIdentity = blank is null ? null : blank with
                { PreviousDutyNameFingerprints = WithCachedNames(blank.Fingerprint, blank.PreviousDutyNameFingerprints) },
            };
        }).ToArray();
        IReadOnlyList<string> WithCachedNames(string fingerprint, IReadOnlyList<string> current) =>
            current.Count > 0 && previousDutyNames.TryGetValue(fingerprint, out var cached)
                ? cached.Concat(current).Distinct(StringComparer.Ordinal).Take(MaxPreviousDutyNameFingerprints).ToArray()
                : current;
        // Classify all rows against one WAL snapshot. The live writer can keep recording
        // until commit rechecks the selected rows against the current database.
        var (preview, rendered) = _database.ReadSnapshot((snapshot, transaction) =>
        {
            var reader = new RunImportService(snapshot, _clock);
            var retained = reader.AssignLegacyBlankMatches(candidates, transaction, cancellationToken);
            var session = new Preview(Guid.NewGuid().ToString("D"), sourceKind, sourceName, now, candidates, retained)
            { LegacyWholeFileKeys = carriedWholeFileKeys };
            return (session, reader.Render(session, transaction, cancellationToken));
        }, cancellationToken);
        return FreezeAndCache(preview, rendered, pageSize, cancellationToken);
    }

    private static Dictionary<int, string> AssignSourceKeys(IReadOnlyList<ImportSourceRow> parsed, IReadOnlySet<string> blankKeys,
        IReadOnlyDictionary<string, string> wholeFileKeys, CancellationToken cancellationToken)
    {
        var snapshot = new JsonArray(parsed.Select(row => (JsonNode)row.Values.DeepClone()).ToArray());
        var legacyInputFingerprint = RunImportCandidateNormalizer.Hash(snapshot.ToJsonString(Wire.JsonOptions));
        var legacyKeys = new Dictionary<int, string>();
        var occurrences = new Dictionary<string, int>(StringComparer.Ordinal);
        foreach (var row in parsed)
        {
            cancellationToken.ThrowIfCancellationRequested();
            var runId = row.Values["run_id"];
            var key = row.Values["source_key"];
            if (!IsBlankIdentity(runId)) continue;
            if (IsBlankIdentity(key))
            {
                var own = RunImportCandidateNormalizer.Hash(RunImportCandidateNormalizer.CanonicalValues(row.Values));
                var occurrence = occurrences[own] = occurrences.GetValueOrDefault(own) + 1;
                row.Values["source_key"] = own + ":" + occurrence.ToString(CultureInfo.InvariantCulture);
                legacyKeys[row.RowNumber] = runId is null && key is null
                    ? legacyInputFingerprint + ":" + row.RowNumber.ToString(CultureInfo.InvariantCulture) : string.Empty;
            }
            else if (key is JsonValue supplied && supplied.TryGetValue<string>(out var value))
            {
                if (blankKeys.Contains(value)) legacyKeys[row.RowNumber] = string.Empty;
                else if (wholeFileKeys.TryGetValue(value, out var wholeFile)) legacyKeys[row.RowNumber] = wholeFile;
            }
        }
        return legacyKeys;
    }

    // Distinct rows (for example, different builds) can have the same historical facts.
    // An extant modern row or tombstone already accounts for its occurrence after a reorder.
    private HashSet<string> AssignLegacyBlankMatches(ImportCandidate[] candidates, SqliteTransaction transaction,
        CancellationToken cancellationToken)
    {
        var retained = new HashSet<string>(StringComparer.Ordinal);
        var groups = Enumerable.Range(0, candidates.Length).Where(i => candidates[i].BlankIdentity is not null)
            .GroupBy(i => candidates[i].BlankIdentity!.Fingerprint);
        foreach (var group in groups)
        {
            var claimed = false;
            var multiple = group.Count() > 1;
            foreach (var index in group)
            {
                cancellationToken.ThrowIfCancellationRequested();
                var candidate = candidates[index];
                var ownIdentity = candidate with { BlankIdentity = null };
                if (!claimed && candidate.Errors.Count == 0
                    && (!multiple || ClassifyIdentity(ownIdentity, transaction).Status is not ("duplicate" or "conflict")))
                {
                    retained.Add(candidate.Input["source_key"]!.GetValue<string>());
                    claimed = true;
                }
                else candidates[index] = ownIdentity;
            }
        }
        return retained;
    }

    private static bool IsBlankIdentity(JsonNode? node) =>
        node is null || node is JsonValue value && value.TryGetValue<string>(out var text) && string.IsNullOrWhiteSpace(text);

    /// <summary>
    /// Keeps server-computed pre-preference identities through unchanged candidate rechecks.
    /// Only unexpired previews contribute; oldest compatible identities win the bounded set.
    /// Snapshotting is linear in the bounded cache and holds only its gate, never the DB gate.
    /// The caller still normalizes every source fact and reclassifies against the current DB.
    /// </summary>
    private Dictionary<string, List<string>> SnapshotPreviousDutyNameFingerprints(DateTimeOffset now,
        CancellationToken cancellationToken)
    {
        var snapshot = new Dictionary<string, List<string>>(StringComparer.Ordinal);
        lock (_gate)
        {
            foreach (var preview in _previews.Values.Where(preview => now - preview.Created <= PreviewLifetime)
                         .OrderBy(preview => preview.Created))
            {
                foreach (var candidate in preview.Candidates)
                {
                    cancellationToken.ThrowIfCancellationRequested();
                    if (!candidate.CachePreviousDutyNames || candidate.Run?.ImportMetadata is not { } metadata) continue;
                    Remember(metadata.SourceFingerprint, candidate.PreviousDutyNameFingerprints);
                    if (candidate.BlankIdentity is { } blank)
                        Remember(blank.Fingerprint, blank.PreviousDutyNameFingerprints);
                }
            }
        }
        return snapshot;

        void Remember(string identity, IReadOnlyList<string>? fingerprints)
        {
            if (fingerprints is not { Count: > 0 }) return;
            if (!snapshot.TryGetValue(identity, out var known))
                snapshot.Add(identity, known = new List<string>());
            foreach (var fingerprint in fingerprints)
            {
                if (known.Count >= MaxPreviousDutyNameFingerprints) break;
                if (!known.Contains(fingerprint, StringComparer.Ordinal)) known.Add(fingerprint);
            }
        }
    }

    /// <summary>Rechecks all selected identities under the write transaction; conflicts never overwrite local data.</summary>
    /// <param name="deductFromBaseline">
    /// The user said these records are already counted in the achievement baseline (the completions
    /// the game showed before this software was installed). The imported completions that contribute
    /// to the progress are then deducted from <c>baseline_completed_count</c> in the same transaction,
    /// so the progress does not count them twice (docs/statistics-definitions.md section 4).
    /// </param>
    /// <param name="profileId">
    /// Character profile the imported records of its region are filed under, and whose baseline the
    /// deduction is taken from. Null, and for the records of every other region, the region's
    /// current profile.
    /// </param>
    public JsonObject Commit(string previewId, IReadOnlyList<int> rowNumbers, bool confirmOwnRecords, string requestId,
        bool deductFromBaseline = false, CancellationToken cancellationToken = default, long? profileId = null)
    {
        cancellationToken.ThrowIfCancellationRequested();
        if (!confirmOwnRecords) throw CollectorException.BadRequest(CollectorTexts.ImportCommitOwnRecordsRequired(), "confirm_own_records");
        if (!WireUuid.IsValid(previewId) || !WireUuid.IsValid(requestId))
            throw CollectorException.BadRequest(CollectorTexts.ImportCommitIdsInvalid());
        if (rowNumbers.Count == 0 || rowNumbers.Count > MaxRows || rowNumbers.Distinct().Count() != rowNumbers.Count)
            throw CollectorException.BadRequest(CollectorTexts.ImportCommitSelectionInvalid(), "row_numbers");
        var selected = rowNumbers.OrderBy(number => number).ToArray();
        // The baseline choice is part of the selection: a retry that changes it is a different commit.
        var selectionFingerprint = RunImportCandidateNormalizer.Hash(previewId + ":" + string.Join(',', selected)
            + (deductFromBaseline ? ":deduct_from_baseline" : "")
            + (profileId is { } named ? ":profile:" + named.ToString(CultureInfo.InvariantCulture) : ""));
        Preview? preview;
        lock (_gate) _previews.TryGetValue(previewId, out preview);
        try
        {
            return CommitInTransaction(previewId, requestId, selected, selectionFingerprint, preview, deductFromBaseline,
                profileId, cancellationToken);
        }
        catch (CollectorException yielded) when (yielded.Code == ErrorCodes.DbBusy
            && yielded.Text?.Key == "history.batch.yielded_to_recording")
        {
            // The whole commit was rolled back before it gave way to live capture: nothing of this import
            // was saved, and the same request may be sent again. Said in the import's words, not as a
            // history batch (audit 2026-12-02, I3-1).
            throw new CollectorException(ErrorCodes.DbBusy, CollectorTexts.ImportCommitYieldedToRecording(),
                retryable: true, inner: yielded);
        }
    }

    private JsonObject CommitInTransaction(string previewId, string requestId, int[] selected, string selectionFingerprint,
        Preview? preview, bool deductFromBaseline, long? profileId, CancellationToken cancellationToken)
    {
        return _database.RunInTransaction(transaction =>
        {
            var storedRequestId = _idempotency.ResolveUnpurgedRequest(requestId, transaction, previewId);
            var receipt = FindReceipt(previewId, transaction);
            // A fresh request id can replay a committed preview. A key already owned by
            // a different import or mutation must never claim that preview's success.
            if (receipt?.RequestId != storedRequestId)
            {
                if (_idempotency.TryGetResponse(requestId, transaction) is not null)
                    throw new CollectorException(ErrorCodes.IdempotencyConflict,
                        CollectorTexts.ImportCommitRequestReused(), field: "request_id");
                if (_idempotency.WasAppliedBeforePrune(requestId, transaction))
                    throw CollectorException.ExpiredIdempotencyResponse(requestId);
            }
            if (receipt is not null)
            {
                if (!string.Equals(receipt.Value.Fingerprint, selectionFingerprint, StringComparison.Ordinal))
                    throw new CollectorException(ErrorCodes.IdempotencyConflict, CollectorTexts.ImportCommitSelectionChanged(), field: "preview_id");
                var replay = JsonNode.Parse(receipt.Value.Json)!.AsObject();
                replay["replayed"] = true;
                return replay;
            }
            if (preview is null || _clock.UtcNow - preview.Created > PreviewLifetime)
                throw CollectorException.BadRequest(CollectorTexts.ImportCommitPreviewExpired(), "preview_id");
            var candidates = selected.Select(number => preview.ByRowNumber.GetValueOrDefault(number)
                ?? throw CollectorException.BadRequest(CollectorTexts.ImportCommitRowNotInPreview(), "row_numbers")).ToArray();
            if (candidates.Any(candidate => candidate.Run is null || candidate.Errors.Count != 0))
                throw CollectorException.BadRequest(CollectorTexts.ImportCommitRowsHaveErrors(), "row_numbers");
            var chosen = profileId is { } chosenId
                ? _settings.Profiles.Find(chosenId, transaction) ?? throw new CollectorException(
                    ErrorCodes.NotFound, CollectorTexts.ProfileNotFound(),
                    new Dictionary<string, object?> { ["profile_id"] = chosenId }, field: "profile_id")
                : null;
            var outcomes = new JsonArray();
            var accepted = new List<string>();
            var acceptedByProfile = new Dictionary<long, List<string>>();
            var duplicateCount = 0;
            var conflictCount = 0;
            foreach (var candidate in candidates)
            {
                cancellationToken.ThrowIfCancellationRequested();
                _database.YieldToLiveCapture();
                var (status, matching) = ClassifyIdentity(candidate, transaction);
                if (status == "duplicate") duplicateCount++;
                else if (status == "conflict") conflictCount++;
                else
                {
                    var owner = chosen is not null && chosen.Region == candidate.Run!.Region
                        ? chosen.ProfileId
                        : _settings.Profiles.EnsureCurrent(candidate.Run!.Region, transaction).ProfileId;
                    var run = candidate.Run! with { ProfileId = owner };
                    // The preview owns the complete validated candidate. Revisions start in this library.
                    _runs.Insert(run, transaction);
                    _imports.Insert(run.RunId, run.ImportMetadata!, transaction);
                    if (run.Reflection is { } reflection)
                        _reflections.Upsert(run.RunId, reflection.Mood, reflection.Text, _clock.UtcNow, transaction);
                    _revisions.Append(new RunRevision
                    {
                        RevisionId = Guid.NewGuid().ToString("D"), RunId = run.RunId, Revision = 1,
                        ChangedAtUtc = UtcTimestamp.Truncate(_clock.UtcNow), ChangeKind = ChangeKind.Import,
                        Actor = RevisionActor.User, Reason = "导入本人的历史记录",
                        RequestId = Guid.ParseExact(RunImportCandidateNormalizer.Hash(requestId + ":" + candidate.RowNumber)[..32], "N").ToString("D"),
                        Changes = Wire.Run(run).Select(pair => new RunFieldChange(pair.Key, null, AuditValue(pair.Value))).ToArray(),
                    }, transaction);
                    accepted.Add(run.RunId);
                    if (!acceptedByProfile.TryGetValue(owner, out var owned))
                        acceptedByProfile.Add(owner, owned = new List<string>());
                    owned.Add(run.RunId);
                    status = "imported";
                    matching = run.RunId;
                }
                outcomes.Add(new JsonObject { ["row_number"] = candidate.RowNumber, ["status"] = status, ["run_id"] = matching });
            }
            _database.YieldToLiveCapture();
            var adjustments = DeductFromBaseline(acceptedByProfile, deductFromBaseline, requestId, transaction);
            var response = new JsonObject
            {
                ["preview_id"] = previewId, ["imported_count"] = accepted.Count,
                ["duplicate_count"] = duplicateCount, ["conflict_count"] = conflictCount,
                ["skipped_count"] = 0, ["replayed"] = false,
                ["run_ids"] = Wire.Strings(accepted), ["rows"] = outcomes,
                ["baseline_deducted_count"] = adjustments.Sum(row => row!["baseline_deducted_count"]!.GetValue<int>()),
                ["baseline_completed_count"] = _settings.GetAchievementSettings(transaction).BaselineCompletedCount,
                ["baseline_adjustments"] = adjustments,
            };
            StoreReceipt(previewId, requestId, selectionFingerprint, response, transaction);
            _idempotency.Store(requestId, "CommitRunImport",
                new JsonObject { ["fingerprint"] = selectionFingerprint, ["response"] = response.DeepClone() }.ToJsonString(Wire.JsonOptions), transaction);
            return response;
        }, cancellationToken);
    }

    /// <summary>
    /// Deducts the newly imported completions that count towards the progress from the stored
    /// baseline, never below zero, and records the change in the baseline history under the
    /// commit's request id. Only the rows this commit inserted are counted: duplicates were
    /// already in the library, and the eligibility test is the statistics query itself.
    /// </summary>
    /// <returns>How many completions were deducted, and the baseline as stored afterwards.</returns>
    private JsonArray DeductFromBaseline(IReadOnlyDictionary<long, List<string>> importedRuns, bool deduct,
        string requestId, SqliteTransaction transaction)
    {
        var output = new JsonArray();
        var statistics = deduct ? new StatisticsRepository(_database, _settings) : null;
        foreach (var (owner, importedRunIds) in importedRuns)
        {
            // The records went to this profile, so it is this profile's baseline that already
            // counted them.
            var stored = _settings.Profiles.Find(owner, transaction)!.ToSettings();
            var contributing = statistics?.CountContributingCompleted(importedRunIds, transaction, stored.Region) ?? 0;
            var deducted = (int)Math.Min(contributing, stored.BaselineCompletedCount);
            var settings = stored;
            if (deducted > 0)
            {
                var now = UtcTimestamp.Truncate(_clock.UtcNow);
                settings = stored with
                {
                    BaselineCompletedCount = stored.BaselineCompletedCount - deducted,
                    BaselineEffectiveAt = now, UpdatedAtUtc = now,
                };
                _settings.UpdateAchievementSettings(settings, transaction);
                var reason = deducted == contributing
                    ? string.Format(CultureInfo.InvariantCulture, "导入 {0} 条已包含在起始次数中的历史通关，从起始次数中扣除", contributing)
                    : string.Format(CultureInfo.InvariantCulture, "导入 {0} 条已包含在起始次数中的历史通关，起始次数只有 {1}，扣到 0", contributing, stored.BaselineCompletedCount);
                _settings.AppendBaselineAudit(Guid.NewGuid().ToString("D"), settings, reason, requestId, transaction);
            }
            output.Add(new JsonObject
            {
                ["region"] = EnumWire<Region>.Format(stored.Region),
                ["profile_id"] = owner,
                ["baseline_deducted_count"] = deducted,
                ["baseline_completed_count"] = settings.BaselineCompletedCount,
            });
        }
        return output;
    }

    private JsonObject Render(Preview preview, SqliteTransaction transaction, CancellationToken cancellationToken)
    {
        var rows = new JsonArray();
        var counts = new Dictionary<string, int>(StringComparer.Ordinal)
        { ["new"] = 0, ["duplicate"] = 0, ["conflict"] = 0, ["possible_duplicate"] = 0, ["invalid"] = 0, ["incomplete"] = 0, ["total"] = preview.Candidates.Count };
        var seenIds = new Dictionary<string, ImportCandidate>(StringComparer.Ordinal);
        var seenFingerprints = new Dictionary<string, ImportCandidate>(StringComparer.Ordinal);
        var seenTwins = new Dictionary<string, ImportCandidate>(StringComparer.Ordinal);
        var classifications = ClassifyPreview(preview.Candidates, transaction, cancellationToken);
        foreach (var candidate in preview.Candidates)
        {
            cancellationToken.ThrowIfCancellationRequested();
            var (status, matching) = classifications[candidate.RowNumber];
            if (candidate.Run is { } run && status is "new" or "possible_duplicate")
            {
                if (candidate.HasStableId && seenIds.TryGetValue(run.RunId, out var earlier))
                {
                    status = RunImportCandidateNormalizer.SameProvidedFacts(candidate, earlier.Run!) ? "duplicate" : "conflict";
                    matching = earlier.Run!.RunId;
                }
                else if (seenFingerprints.TryGetValue(run.ImportMetadata!.SourceFingerprint, out earlier))
                {
                    var earlierRun = earlier.Run!;
                    status = FingerprintStatus(candidate, earlierRun.ImportMetadata!.MentorConfirmed);
                    matching = earlierRun.RunId;
                }
                else
                {
                    if (candidate.HasStableId) seenIds[run.RunId] = candidate;
                    seenFingerprints[run.ImportMetadata!.SourceFingerprint] = candidate;
                    // The same card read twice (overlapping screenshots, one picture added twice) differs only in
                    // what the reading added; it is offered as a possible duplicate of the first (audit 2026-10-20 I3-1).
                    if (TwinKey(run) is { } twin)
                    {
                        if (status == "new" && seenTwins.TryGetValue(twin, out var first))
                        { status = "possible_duplicate"; matching = first.Run!.RunId; }
                        else seenTwins.TryAdd(twin, candidate);
                    }
                }
            }
            counts[status]++;
            if (candidate.Run?.IsIncompleteImport == true) counts["incomplete"]++;
            rows.Add(new JsonObject
            {
                ["row_number"] = candidate.RowNumber, ["status"] = status,
                ["can_import"] = status is "new" or "possible_duplicate",
                ["incomplete"] = candidate.Run?.IsIncompleteImport ?? false,
                ["candidate"] = candidate.Input.DeepClone(), ["run"] = candidate.Run is null ? null : Wire.Run(candidate.Run),
                ["errors"] = Wire.Strings(candidate.Errors.Select(text => text.Chinese)),
                ["warnings"] = Wire.Strings(candidate.Warnings.Select(text => text.Chinese)),
                ["error_refs"] = ImportRowText.Refs(candidate.Errors), ["warning_refs"] = ImportRowText.Refs(candidate.Warnings),
                ["matching_run_id"] = matching,
            });
        }
        var summary = new JsonObject();
        foreach (var pair in counts) summary[pair.Key] = pair.Value;
        return new JsonObject
        {
            ["preview_id"] = preview.Id, ["source_kind"] = preview.Kind,
            ["source_name"] = preview.Name, ["rows"] = rows, ["summary"] = summary,
        };
    }

    /// <summary>
    /// What makes two rows of one batch the same record: the duty, the same clock time (game entry or source
    /// time) and the same reflection text. Neither a day alone nor an unidentified duty establishes a twin.
    /// </summary>
    private static string? TwinKey(MentorRun run)
    {
        var sourceTime = run.ImportMetadata?.SourceRecordedAtUtc;
        if (run.EnteredAtUtc is null && sourceTime is null) return null;
        var content = RunImportCandidateNormalizer.DutyIdentity(run.ContentId, run.TerritoryId, run.Region);
        if (content is null && string.IsNullOrWhiteSpace(run.DutyName)) return null;
        return new JsonArray(
            EnumWire<Region>.Format(run.Region),
            content is { } id ? "content:" + id.ToString(CultureInfo.InvariantCulture) : "name:" + run.DutyName,
            UtcTimestamp.ToTextOrNull(run.EnteredAtUtc), UtcTimestamp.ToTextOrNull(sourceTime),
            run.Reflection?.Text).ToJsonString(Wire.JsonOptions);
    }

    /// <summary>
    /// "无法读取导入内容：" and why. The parser's own sentence nests as a reference; an operating-system, SQLite, XML or
    /// JSON message travels as a verbatim argument, and one longer than a TextRef argument may be stays Chinese only.
    /// </summary>
    private static CollectorException Unreadable(Exception failure)
    {
        if (RunImportSourceParser.TextOf(failure) is { } ours)
            return CollectorException.BadRequest(CollectorTexts.ImportSourceUnreadable(ours), "file_path");
        var verbatim = CollectorTexts.ImportSourceUnreadableSystem(failure.Message);
        return failure.Message.Length <= MaxVerbatimArgument
            ? CollectorException.BadRequest(verbatim, "file_path")
            : CollectorException.BadRequest(verbatim.Chinese, "file_path");
    }

    private static string FingerprintStatus(ImportCandidate candidate, bool mentorConfirmed) =>
        candidate.ComparedFields.Contains("source_key") && !candidate.AgreesOnMentorConfirmation(mentorConfirmed)
            ? "conflict" : "duplicate";

    // Commit and historical blank-key assignment need all identity checks, including region
    // migrations. Time-based suggestions never block an insert and belong only to the preview.
    private (string Status, string? Matching) ClassifyIdentity(ImportCandidate candidate, SqliteTransaction transaction)
    {
        var incoming = candidate.Run!;
        var previous = candidate.PreviousFingerprints();
        var storedId = candidate.HasStableId ? _database.StoredRunIdOrNull(incoming.RunId) : incoming.RunId;
        if (storedId is null) return ("conflict", null);
        if (_idempotency.IsPurgedRun(storedId, incoming.ImportMetadata?.SourceFingerprint, transaction)
            || previous.Any(fingerprint => _idempotency.IsPurgedRun(storedId, fingerprint, transaction)))
            return ("conflict", storedId);
        if (candidate.HasStableId && _runs.GetInternal(storedId, transaction) is { } local)
            return (RunImportCandidateNormalizer.SameProvidedFacts(candidate, local) ? "duplicate" : "conflict", local.RunId);
        if ((_imports.FindFingerprintMatch(incoming.ImportMetadata!.SourceFingerprint, transaction)
            ?? previous.Select(fingerprint => _imports.FindFingerprintMatch(fingerprint, transaction))
                .FirstOrDefault(match => match is not null)) is { } exact)
            return (FingerprintStatus(candidate, exact.MentorConfirmed), exact.RunId);
        // The row may be one an earlier import stored under another region: a region-less row that got a region in
        // that preview (picked by the person or the Desktop's default), one this reading gives a different region,
        // or one 1.8.0 imported without a region that schema 13 made a CN record. It is offered as a possible
        // duplicate, never merged (audit 2026-11-03 H2-4, re-review RV2-2).
        string? regionalMatch = null;
        var regions = candidate.RegionalFingerprints ?? [];
        foreach (var fingerprint in candidate.BlankIdentity is { } blank ? regions.Concat(blank.RegionalFingerprints) : regions)
        {
            if (_imports.FindFingerprintMatch(fingerprint, transaction) is not { } regional)
                continue;
            // Original fingerprints survive an in-place move. The same exact source arriving
            // in the region where that moved record now lives cannot be inserted again.
            if (_runs.GetInternal(regional.RunId, transaction)?.Region == incoming.Region &&
                _revisions.HasRegionMigration(regional.RunId, transaction))
                return (FingerprintStatus(candidate, regional.MentorConfirmed), regional.RunId);
            regionalMatch ??= regional.RunId;
        }
        return regionalMatch is null ? ("new", null) : ("possible_duplicate", regionalMatch);
    }

    private const string NearbyColumns = "r.run_id, r.content_id, r.territory_id, r.region, r.duty_name";
    internal const string NearbyEntrySql = "SELECT " + NearbyColumns +
        ", r.entered_at_utc FROM mentor_runs r WHERE r.entered_at_utc BETWEEN $from AND $to ORDER BY r.entered_at_utc;";

    private readonly record struct EntryKey(Region Region, int? Content, string? Name);
    private readonly record struct EntryWindow(int Row, EntryKey Key, string From, string To);

    // Both window bounds advance in entry order. A later, smaller id outlives and
    // supersedes every larger id at the back. Each stored id enters and leaves at most once.
    private sealed class EntryMatches
    {
        private readonly LinkedList<(string Entered, string Id)> _minima = new();

        public void Include(string entered, string id)
        {
            while (_minima.Last is { } last && string.CompareOrdinal(last.Value.Id, id) >= 0)
                _minima.RemoveLast();
            _minima.AddLast((entered, id));
        }

        public string? First(string from)
        {
            while (_minima.First is { } first && string.CompareOrdinal(first.Value.Entered, from) < 0)
                _minima.RemoveFirst();
            return _minima.First?.Value.Id;
        }
    }

    private readonly record struct SourceKey(string TimeOrDay, Region Region, int? Content, string? Name, bool RequireNoClock);

    // A day-only comparison accepts a missing job on either side. Store the first id
    // separately for those two wildcard cases and for each job this batch requests.
    private sealed class SourceMatches
    {
        private string? _anyJob;
        private string? _missingJob;
        private Dictionary<int, string?>? _jobs;

        public void Request(int? job)
        {
            if (job is { } id) (_jobs ??= []).TryAdd(id, null);
        }

        public void Include(string runId, int? job)
        {
            _anyJob = FirstRunId(_anyJob, runId);
            if (job is null) _missingJob = FirstRunId(_missingJob, runId);
            else if (_jobs is not null && _jobs.TryGetValue(job.Value, out var first))
                _jobs[job.Value] = FirstRunId(first, runId);
        }

        public string? Find(int? job) => job is null ? _anyJob : FirstRunId(_missingJob, _jobs?.GetValueOrDefault(job.Value));
    }

    // Preserve ORDER BY run_id across all matching paths, regardless of query order.
    private static string? FirstRunId(string? first, string? other) =>
        first is null || other is not null && string.CompareOrdinal(other, first) < 0 ? other : first;

    private static bool RegionsMatch(Region incoming, Region stored) =>
        incoming == Region.Unknown || stored == Region.Unknown || incoming == stored;

    /// <summary>
    /// Classifies all rows in the preview's read snapshot. Game entry times use the existing range
    /// index. Source times and days have no index, so collect only the keys needed by this batch
    /// and check the import history once. No history rows are retained in the preview cache.
    /// </summary>
    private Dictionary<int, (string Status, string? Matching)> ClassifyPreview(
        IReadOnlyList<ImportCandidate> candidates, SqliteTransaction transaction, CancellationToken cancellationToken)
    {
        var results = new Dictionary<int, (string Status, string? Matching)>(candidates.Count);
        var sourceTimes = new HashSet<string>(StringComparer.Ordinal);
        var sourceDays = new HashSet<string>(StringComparer.Ordinal);
        var matches = new Dictionary<SourceKey, SourceMatches>();
        var requests = new List<(int Row, SourceMatches Group, int? Job)>();
        var territories = new Dictionary<(Region Region, int Territory), int?>();
        var windows = new List<EntryWindow>();
        foreach (var candidate in candidates)
        {
            cancellationToken.ThrowIfCancellationRequested();
            if (candidate.Run is not { } run || candidate.Errors.Count != 0)
            {
                results[candidate.RowNumber] = ("invalid", null);
                continue;
            }
            var identity = ClassifyIdentity(candidate, transaction);
            results[candidate.RowNumber] = identity;
            if (identity.Status != "new") continue;
            var content = run.ContentId ?? ResolveTerritory(run.Region, run.TerritoryId);
            if (content is null && string.IsNullOrWhiteSpace(run.DutyName)) continue;
            var name = content is null ? run.DutyName : null;
            var time = UtcTimestamp.ToTextOrNull(run.ImportMetadata?.SourceRecordedAtUtc);
            if (time is not null)
            {
                sourceTimes.Add(time);
                Request(candidate.RowNumber, new SourceKey(time, run.Region, content, name, false), null);
            }
            if (RunImportCandidateNormalizer.SourceDay(run.ImportMetadata?.SourceRecordedAt) is { } day)
            {
                sourceDays.Add(day);
                var hasClock = run.EnteredAtUtc is not null || time is not null;
                Request(candidate.RowNumber, new SourceKey(day, run.Region, content, name, hasClock), run.JobId);
            }
            if (run.EnteredAtUtc?.ToUniversalTime() is not { } entered) continue;
            // Clip the inclusive one-minute window at the ends of the representable calendar.
            var from = UtcTimestamp.ToText(entered < DateTimeOffset.MinValue.AddMinutes(1)
                ? DateTimeOffset.MinValue : entered.AddMinutes(-1));
            var to = UtcTimestamp.ToText(entered > DateTimeOffset.MaxValue.AddMinutes(-1)
                ? DateTimeOffset.MaxValue : entered.AddMinutes(1));
            windows.Add(new EntryWindow(candidate.RowNumber, new EntryKey(run.Region, content, name), from, to));
        }
        if (windows.Count != 0) MatchEntries();
        if (requests.Count != 0)
        {
            using var source = _database.CreateCommand();
            source.Transaction = transaction;
            source.CommandText =
                "SELECT " + NearbyColumns + ", im.source_recorded_at_utc, " +
                SourceDaySql("im.source_recorded_at") + " AS source_day, r.entered_at_utc, r.job_id " +
                "FROM run_import_metadata im JOIN mentor_runs r ON r.run_id = im.run_id " +
                "WHERE im.source_recorded_at_utc IN (SELECT value FROM json_each($times)) " +
                "OR source_day IN (SELECT value FROM json_each($days));";
            source.Parameters.AddWithValue("$times", System.Text.Json.JsonSerializer.Serialize(sourceTimes));
            source.Parameters.AddWithValue("$days", System.Text.Json.JsonSerializer.Serialize(sourceDays));
            using var reader = source.ExecuteReader();
            while (reader.Read())
            {
                cancellationToken.ThrowIfCancellationRequested();
                var storedRegion = EnumWire<Region>.Parse(reader.GetString(3));
                var content = StoredContent(reader, storedRegion);
                var name = reader.IsDBNull(4) ? null : reader.GetString(4);
                var id = reader.GetString(0);
                var time = reader.IsDBNull(5) ? null : reader.GetString(5);
                var day = reader.IsDBNull(6) ? null : reader.GetString(6);
                int? job = reader.IsDBNull(8) ? null : reader.GetInt32(8);
                var requestedTime = time is not null && sourceTimes.Contains(time) ? time : null;
                var noClock = time is null && reader.IsDBNull(7);
                // Only a fixed number of lookups per historical row, even if the whole
                // batch shares a source day. UTC timestamps and calendar days have distinct formats.
                foreach (var region in EnumWire<Region>.AllValues)
                {
                    if (!RegionsMatch(region, storedRegion)) continue;
                    if (requestedTime is not null) Include(requestedTime, region, false, null);
                    if (day is null) continue;
                    Include(day, region, false, job);
                    if (noClock) Include(day, region, true, job);
                }

                void Include(string key, Region region, bool requireNoClock, int? matchingJob)
                {
                    if (content is not null)
                        matches.GetValueOrDefault(new SourceKey(key, region, content, null, requireNoClock))?.Include(id, matchingJob);
                    if (name is not null)
                        matches.GetValueOrDefault(new SourceKey(key, region, null, name, requireNoClock))?.Include(id, matchingJob);
                }
            }
            foreach (var (row, group, job) in requests)
                if (group.Find(job) is { } matching) Consider(row, matching);
        }
        return results;

        void MatchEntries()
        {
            // Sorting on both clipped endpoints also orders windows tied at MinValue or MaxValue.
            windows.Sort(static (left, right) =>
            {
                var byStart = string.CompareOrdinal(left.From, right.From);
                return byStart != 0 ? byStart : string.CompareOrdinal(left.To, right.To);
            });
            using var entry = _database.CreateCommand();
            entry.Transaction = transaction;
            entry.CommandText = NearbyEntrySql;
            var from = entry.Parameters.Add("$from", SqliteType.Text);
            var to = entry.Parameters.Add("$to", SqliteType.Text);
            for (var next = 0; next < windows.Count;)
            {
                cancellationToken.ThrowIfCancellationRequested();
                var last = next;
                while (last + 1 < windows.Count && string.CompareOrdinal(windows[last + 1].From, windows[last].To) <= 0)
                    last++;
                var groups = new Dictionary<EntryKey, EntryMatches>();
                for (var i = next; i <= last; i++) groups.TryAdd(windows[i].Key, new EntryMatches());
                from.Value = windows[next].From;
                to.Value = windows[last].To;
                using var reader = entry.ExecuteReader();
                while (reader.Read())
                {
                    cancellationToken.ThrowIfCancellationRequested();
                    var entered = reader.GetString(5);
                    // Finish only windows strictly before this row. Both endpoints are inclusive.
                    while (next <= last && string.CompareOrdinal(windows[next].To, entered) < 0)
                        Finish(windows[next++]);
                    var storedRegion = EnumWire<Region>.Parse(reader.GetString(3));
                    var content = StoredContent(reader, storedRegion);
                    var name = reader.IsDBNull(4) ? null : reader.GetString(4);
                    var id = reader.GetString(0);
                    foreach (var region in EnumWire<Region>.AllValues)
                    {
                        if (!RegionsMatch(region, storedRegion)) continue;
                        if (content is not null)
                            groups.GetValueOrDefault(new EntryKey(region, content, null))?.Include(entered, id);
                        if (name is not null)
                            groups.GetValueOrDefault(new EntryKey(region, null, name))?.Include(entered, id);
                    }
                }
                while (next <= last) Finish(windows[next++]);

                void Finish(EntryWindow window)
                {
                    if (groups[window.Key].First(window.From) is { } id) Consider(window.Row, id);
                }
            }
        }

        int? ResolveTerritory(Region region, int? territory)
        {
            if (territory is not { } id) return null;
            if (!territories.TryGetValue((region, id), out var resolved))
                territories[(region, id)] = resolved = RunImportCandidateNormalizer.DutyIdentity(null, id, region);
            return resolved;
        }

        int? StoredContent(SqliteDataReader reader, Region region) => !reader.IsDBNull(1)
            ? reader.GetInt32(1) : ResolveTerritory(region, reader.IsDBNull(2) ? null : reader.GetInt32(2));

        void Request(int row, SourceKey key, int? job)
        {
            if (!matches.TryGetValue(key, out var group)) matches.Add(key, group = new SourceMatches());
            group.Request(job);
            requests.Add((row, group, job));
        }

        void Consider(int row, string id) =>
            results[row] = ("possible_duplicate", FirstRunId(results[row].Matching, id));
    }

    /// <summary>
    /// SQL twin of <see cref="RunImportCandidateNormalizer.SourceDay"/>: the leading
    /// <c>yyyy-M-d</c> / <c>yyyy/M/d</c> / <c>yyyy.M.d</c> of a stored source text as <c>yyyy-MM-dd</c>, else NULL.
    /// </summary>
    private static string SourceDaySql(string column)
    {
        var text = $"replace(replace({column}, '/', '-'), '.', '-')";
        var rest = $"substr({text}, 6)";
        return $"(CASE WHEN {text} GLOB '[0-9][0-9][0-9][0-9]-[0-9]*' AND instr({rest}, '-') > 1 " +
            $"THEN printf('%04d-%02d-%02d', CAST(substr({text}, 1, 4) AS INTEGER), CAST({rest} AS INTEGER), " +
            $"CAST(substr({rest}, instr({rest}, '-') + 1) AS INTEGER)) END)";
    }

    private (string RequestId, string Fingerprint, string Json)? FindReceipt(string previewId, SqliteTransaction transaction)
    {
        using var command = _database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = "SELECT request_id, selection_fingerprint, response_json FROM run_import_batches WHERE preview_id = $preview;";
        command.Parameters.AddWithValue("$preview", previewId);
        using var reader = command.ExecuteReader();
        return reader.Read() ? (reader.GetString(0), reader.GetString(1), reader.GetString(2)) : null;
    }
    private void StoreReceipt(string previewId, string requestId, string fingerprint, JsonObject response, SqliteTransaction transaction)
    {
        using var command = _database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = "INSERT INTO run_import_batches VALUES ($preview,$request,$fingerprint,$response,$time);";
        command.Parameters.AddWithValue("$preview", previewId);
        command.Parameters.AddWithValue("$request", requestId);
        command.Parameters.AddWithValue("$fingerprint", fingerprint);
        command.Parameters.AddWithValue("$response", response.ToJsonString(Wire.JsonOptions));
        command.Parameters.AddWithValue("$time", UtcTimestamp.ToText(_clock.UtcNow));
        command.ExecuteNonQuery();
    }
    private static object? AuditValue(JsonNode? node)
    {
        if (node is null) return null;
        if (node is JsonValue value)
        {
            if (value.TryGetValue<string>(out var text)) return text;
            if (value.TryGetValue<bool>(out var flag)) return flag;
            if (value.TryGetValue<long>(out var integer)) return integer;
            if (value.TryGetValue<int>(out var small)) return small;
        }
        return node.ToJsonString(Wire.JsonOptions);
    }
}
