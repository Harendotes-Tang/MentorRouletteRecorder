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
            // The normalizer produces these only for an inferred preferred duty. An
            // explicit id can have exactly the same facts hash and must not inherit them.
            if (candidate.Run?.ImportMetadata is not { } metadata) return candidate;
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
                    && (!multiple || Classify(ownIdentity, transaction).Status is not ("duplicate" or "conflict")))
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
                    if (candidate.Run?.ImportMetadata is not { } metadata) continue;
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
        if (!Guid.TryParseExact(previewId, "D", out _) || !Guid.TryParseExact(requestId, "D", out _))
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
            _idempotency.ThrowIfPurgedRequest(requestId, transaction, previewId);
            var receipt = FindReceipt(previewId, transaction);
            // A fresh request id can replay a committed preview. A key already owned by
            // a different import or mutation must never claim that preview's success.
            if (receipt?.RequestId != requestId)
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
                var (status, matching) = Classify(candidate, transaction);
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
        foreach (var candidate in preview.Candidates)
        {
            cancellationToken.ThrowIfCancellationRequested();
            var (status, matching) = candidate.Run is null || candidate.Errors.Count != 0
                ? ("invalid", (string?)null) : Classify(candidate, transaction);
            if (candidate.Run is { } run && status is "new" or "possible_duplicate")
            {
                if (candidate.HasStableId && seenIds.TryGetValue(run.RunId, out var earlier))
                {
                    status = RunImportCandidateNormalizer.SameProvidedFacts(candidate, earlier.Run!) ? "duplicate" : "conflict";
                    matching = earlier.Run!.RunId;
                }
                else if (seenFingerprints.TryGetValue(run.ImportMetadata!.SourceFingerprint, out earlier))
                { status = "duplicate"; matching = earlier.Run!.RunId; }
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
    /// time) and the same reflection text. Null without a clock time: one day can hold several runs of a duty.
    /// </summary>
    private static string? TwinKey(MentorRun run) =>
        run.EnteredAtUtc is null && run.ImportMetadata?.SourceRecordedAtUtc is null ? null
            : new JsonArray(
                EnumWire<Region>.Format(run.Region),
                run.ContentId is { } content ? "content:" + content.ToString(CultureInfo.InvariantCulture) : "name:" + run.DutyName,
                UtcTimestamp.ToTextOrNull(run.EnteredAtUtc), UtcTimestamp.ToTextOrNull(run.ImportMetadata?.SourceRecordedAtUtc),
                run.Reflection?.Text).ToJsonString(Wire.JsonOptions);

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

    private (string Status, string? Matching) Classify(ImportCandidate candidate, SqliteTransaction transaction)
    {
        var incoming = candidate.Run!;
        var previous = candidate.PreviousFingerprints();
        if (_idempotency.IsPurgedRun(incoming.RunId, incoming.ImportMetadata?.SourceFingerprint, transaction)
            || previous.Any(fingerprint => _idempotency.IsPurgedRun(incoming.RunId, fingerprint, transaction)))
            return ("conflict", incoming.RunId);
        if (candidate.HasStableId && _runs.GetInternal(incoming.RunId, transaction) is { } local)
            return (RunImportCandidateNormalizer.SameProvidedFacts(candidate, local) ? "duplicate" : "conflict", local.RunId);
        if ((_imports.FindFingerprint(incoming.ImportMetadata!.SourceFingerprint, transaction)
            ?? previous.Select(fingerprint => _imports.FindFingerprint(fingerprint, transaction))
                .FirstOrDefault(runId => runId is not null)) is { } exact)
            return ("duplicate", exact);
        // The row may be one an earlier import stored under another region: a region-less row that got a region in
        // that preview (picked by the person or the Desktop's default), one this reading gives a different region,
        // or one 1.8.0 imported without a region that schema 13 made a CN record. It is offered as a possible
        // duplicate, never merged (audit 2026-11-03 H2-4, re-review RV2-2).
        string? regionalMatch = null;
        var regions = candidate.RegionalFingerprints ?? [];
        foreach (var fingerprint in candidate.BlankIdentity is { } blank ? regions.Concat(blank.RegionalFingerprints) : regions)
        {
            if (_imports.FindFingerprint(fingerprint, transaction) is not { } regional)
                continue;
            // Original fingerprints survive an in-place move. The same exact source arriving
            // in the region where that moved record now lives cannot be inserted again.
            if (_runs.GetInternal(regional, transaction)?.Region == incoming.Region &&
                _revisions.HasRegionMigration(regional, transaction))
                return ("duplicate", regional);
            regionalMatch ??= regional;
        }
        if (regionalMatch is not null) return ("possible_duplicate", regionalMatch);
        var nearby = FindNearby(incoming, transaction);
        return nearby is null ? ("new", null) : ("possible_duplicate", nearby);
    }

    /// <summary>
    /// A local run of the same duty that may be this record: entered within a minute, the same source
    /// time, or - when one of the two has no clock time - the same source day as written in the source
    /// and, where both name one, the same job (audit 2026-10-20 H2-1). Two clock times decide on their own.
    /// Only a row that stays UNKNOWN - from a command-line or JSON caller, or a Desktop candidate that keeps 未知区服 -
    /// is looked for in every region, since a region may have been picked for it when it was imported before (audit
    /// 2026-11-03 H2-4). A row with a named region, including one the Desktop gave its default region before this
    /// reading, is looked for in that region and among UNKNOWN runs only; its fingerprints are still compared under
    /// every other region (see Classify). Two named regions are never compared by time (contracts/CHANGELOG.md 2026-10-24).
    /// </summary>
    private string? FindNearby(MentorRun incoming, SqliteTransaction transaction)
    {
        var sourceTime = incoming.ImportMetadata?.SourceRecordedAtUtc;
        var sourceDay = RunImportCandidateNormalizer.SourceDay(incoming.ImportMetadata?.SourceRecordedAt);
        if (incoming.EnteredAtUtc is null && sourceTime is null && sourceDay is null) return null;
        if (incoming.ContentId is null && string.IsNullOrWhiteSpace(incoming.DutyName)) return null;
        var entered = incoming.EnteredAtUtc?.ToUniversalTime();
        // Valid imported timestamps can be at either endpoint of the representable range.
        // Clip the search window there while preserving its inclusive one-minute boundary.
        DateTimeOffset? from = entered is { } start
            ? start < DateTimeOffset.MinValue.AddMinutes(1) ? DateTimeOffset.MinValue : start.AddMinutes(-1)
            : null;
        DateTimeOffset? to = entered is { } end
            ? end > DateTimeOffset.MaxValue.AddMinutes(-1) ? DateTimeOffset.MaxValue : end.AddMinutes(1)
            : null;
        using var command = _database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = "SELECT r.run_id FROM mentor_runs r LEFT JOIN run_import_metadata im ON im.run_id = r.run_id " +
            "WHERE ($region IS NULL OR r.region = $region OR r.region = 'UNKNOWN') AND " +
            "(r.content_id = $content OR ($content IS NULL AND r.duty_name = $name)) AND " +
            "(($entered IS NOT NULL AND r.entered_at_utc BETWEEN $from AND $to) OR " +
            "($source IS NOT NULL AND im.source_recorded_at_utc = $source) OR " +
            "($day IS NOT NULL AND ($undated = 1 OR (r.entered_at_utc IS NULL AND im.source_recorded_at_utc IS NULL)) " +
            "AND ($job IS NULL OR r.job_id IS NULL OR r.job_id = $job) AND " + SourceDaySql("im.source_recorded_at") + " = $day)) " +
            "ORDER BY r.run_id LIMIT 1;";
        command.Parameters.AddWithValue("$region", incoming.Region == Region.Unknown ? DBNull.Value : (object)EnumWire<Region>.Format(incoming.Region));
        command.Parameters.AddWithValue("$content", (object?)incoming.ContentId ?? DBNull.Value);
        command.Parameters.AddWithValue("$name", (object?)incoming.DutyName ?? DBNull.Value);
        command.Parameters.AddWithValue("$entered", (object?)UtcTimestamp.ToTextOrNull(incoming.EnteredAtUtc) ?? DBNull.Value);
        command.Parameters.AddWithValue("$from", (object?)UtcTimestamp.ToTextOrNull(from) ?? DBNull.Value);
        command.Parameters.AddWithValue("$to", (object?)UtcTimestamp.ToTextOrNull(to) ?? DBNull.Value);
        command.Parameters.AddWithValue("$source", (object?)UtcTimestamp.ToTextOrNull(sourceTime) ?? DBNull.Value);
        command.Parameters.AddWithValue("$day", (object?)sourceDay ?? DBNull.Value);
        command.Parameters.AddWithValue("$undated", incoming.EnteredAtUtc is null && sourceTime is null ? 1 : 0);
        command.Parameters.AddWithValue("$job", (object?)incoming.JobId ?? DBNull.Value);
        return command.ExecuteScalar() as string;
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
