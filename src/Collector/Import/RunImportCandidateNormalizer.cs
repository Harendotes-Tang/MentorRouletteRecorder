using System.Globalization;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using MentorRecorder.Collector.Application.Mutations;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Reference;

namespace MentorRecorder.Collector.Import;

/// <param name="LegacyFingerprint">
/// The fingerprint this row had under the identity an earlier version gave a row without its own
/// (whole parsed source + row number), so its stored imports and purge tombstones still match; null otherwise.
/// </param>
/// <param name="PreAliasFingerprint">
/// The fingerprint 1.7.3 gave this row when its 职业 text resolves to another job now - an approved Chinese alias such as
/// 白魔 named no job then - computed with that earlier job under the key 1.7.3 used, so what it imported or purged still
/// matches (re-review 2026-10-21, RV5-3); null when the job resolves as it did.
/// </param>
/// <param name="PreviousDutyNameFingerprints">
/// Earlier catalogue fingerprints for duplicate/purge checks, including older key and job forms.
/// A newly catalogued TC id keeps any explicit source id and drops only newly inferred facts.
/// </param>
/// <param name="RegionalFingerprints">
/// The fingerprints this row would have had under every other region (CN, GLOBAL, TC and UNKNOWN except its own): the
/// identity a preview gives it once a region is picked for it, and the one 1.8.0 gave a region-less row, which schema 13
/// made a CN record - the latter also with the job its 职业 text named before the Traditional job names, and, when the row
/// now has a region, with the duty the earlier name scan gave it without one (audit 2026-12-06, H2-1). Read only to offer
/// an earlier import of the row as a possible duplicate, never to merge it (audit 2026-11-03 H2-4, re-review RV2-2/RV2-3).
/// </param>
/// <param name="PreAliasKeyFingerprint">
/// <paramref name="PreAliasFingerprint"/> under the row's own-content source key when that one is under the earlier
/// whole-file key: 1.8.0 stored its imports under the own-content key, and a 职业 text that only a Traditional job name
/// resolves now named no job then (re-review 2026-11-03 RV2-3); null otherwise.
/// </param>
/// <param name="LegacyRegionlessFingerprints">
/// <paramref name="LegacyFingerprint"/> (and its pre-alias job form) over the facts the row had without a region, when it
/// now has one: an earlier version read a file without a 区服 column as UNKNOWN, and the Desktop's re-check gives such a
/// row its default region afterwards. The region it gets later is not part of the identity that version stored
/// (audit 2026-12-02, H2-1). For a name that resolves only through the audited preference or a loose GLOBAL spelling,
/// also the form with the duty that version resolved, as <paramref name="PreviousDutyNameFingerprints"/> has it for the
/// row's own region (audit 2026-12-06, H2-1); empty otherwise.
/// </param>
internal sealed record ImportCandidate(int RowNumber, JsonObject Input, MentorRun? Run,
    bool HasStableId, IReadOnlySet<string> ComparedFields, IReadOnlyList<ImportRowText> Errors, IReadOnlyList<ImportRowText> Warnings,
    string? LegacyFingerprint = null, string? PreAliasFingerprint = null,
    IReadOnlyList<string>? PreviousDutyNameFingerprints = null, IReadOnlyList<string>? RegionalFingerprints = null,
    string? PreAliasKeyFingerprint = null, BlankImportIdentity? BlankIdentity = null,
    IReadOnlyList<string>? LegacyRegionlessFingerprints = null)
{
    // 只有旧版按名消歧的指纹需要跨预览传递。目录新增行的旧指纹要按本次输入重新计算。
    internal bool CachePreviousDutyNames { get; init; }

    // A source fingerprint predates mentor confirmation. Compare only a supplied value
    // with an imported record, never a captured run or the default of an omitted field.
    internal bool AgreesOnMentorConfirmation(bool? local) =>
        local is null || !ComparedFields.Contains("mentor_confirmed") || Run!.ImportMetadata!.MentorConfirmed == local;

    internal IEnumerable<string> PreviousFingerprints()
    {
        if (LegacyFingerprint is { } legacy) yield return legacy;
        foreach (var value in LegacyRegionlessFingerprints ?? []) yield return value;
        if (PreAliasFingerprint is { } preAlias) yield return preAlias;
        if (PreAliasKeyFingerprint is { } preAliasKey) yield return preAliasKey;
        foreach (var value in PreviousDutyNameFingerprints ?? []) yield return value;
        if (BlankIdentity is not { } blank) yield break;
        yield return blank.Fingerprint;
        if (blank.PreAliasFingerprint is { } oldJob) yield return oldJob;
        foreach (var value in blank.PreviousDutyNameFingerprints) yield return value;
    }
}

/// <summary>Historical identities shared by rows with an explicitly blank ID. Only one occurrence may claim them.</summary>
internal sealed record BlankImportIdentity(string Fingerprint, string? PreAliasFingerprint,
    IReadOnlyList<string> PreviousDutyNameFingerprints, IReadOnlyList<string> RegionalFingerprints);

/// <summary>
/// One sentence of a preview row (<c>rows[].errors</c> / <c>rows[].warnings</c>): the Simplified Chinese the row has
/// always carried and, when the sentence is the Collector's own, its catalogue text for <c>error_refs</c> /
/// <c>warning_refs</c> (contracts/collector-texts.md). The two travel together so the lists cannot drift apart.
/// </summary>
/// <param name="Chinese">The sentence as <c>errors</c> / <c>warnings</c> carry it.</param>
/// <param name="Text">Its catalogue text; null for an operating-system message or a warning the source supplied.</param>
internal readonly record struct ImportRowText(string Chinese, UserText? Text)
{
    /// <summary>A sentence of the catalogue.</summary>
    /// <param name="text">The catalogue text.</param>
    public static implicit operator ImportRowText(UserText text) => new(text.Chinese, text);

    /// <summary>A sentence worded outside the catalogue; it travels with a null reference.</summary>
    /// <param name="chinese">The sentence, shown as it is.</param>
    public static ImportRowText Verbatim(string chinese) => new(chinese, null);

    /// <summary>The <c>$defs/TextRefList</c> parallel to <see cref="Chinese"/> of the same sentences.</summary>
    /// <param name="texts">The sentences, in the order of the Chinese list.</param>
    public static JsonArray Refs(IEnumerable<ImportRowText> texts) =>
        new(texts.Select(text => (JsonNode?)text.Text?.ToJson()).ToArray());
}

/// <summary>Turns external cells into truthful IMPORT facts; source timestamps remain separate.</summary>
internal static class RunImportCandidateNormalizer
{
    public static ImportCandidate Normalize(ImportSourceRow row, string sourceKind, string? sourceName,
        string? timeZone, DateTimeOffset now, string? legacySourceKey = null)
    {
        var input = (JsonObject)row.Values.DeepClone();
        var errors = row.ErrorTexts.Select(text => (ImportRowText)text).ToList();
        var warnings = new List<ImportRowText>();
        var comparedFields = input.Select(pair => pair.Key).ToHashSet(StringComparer.Ordinal);
        if (input["reflection"] is JsonObject)
            comparedFields.UnionWith(new[] { "reflection_text", "reflection_mood" });
        if (input["import_metadata"] is JsonObject)
            comparedFields.Add("source_recorded_at_utc");
        if (input.ContainsKey("source_recorded_at")) comparedFields.Add("source_recorded_at_utc");
        try
        {
            var originalId = Text(input, "run_id", 64);
            var stable = !string.IsNullOrEmpty(originalId);
            if (stable && !WireUuid.IsValid(originalId))
                throw Bad(CollectorTexts.ImportRowRunIdInvalid());
            var id = stable ? Guid.Parse(originalId!).ToString("D") : Guid.NewGuid().ToString("D");
            var importedMetadata = input["import_metadata"] as JsonObject;
            var recordSourceName = Text(input, "source_name", 500)
                ?? (importedMetadata is null ? null : Text(importedMetadata, "source_name", 500)) ?? sourceName;
            var sourceRecorded = input.ContainsKey("source_recorded_at") ? Text(input, "source_recorded_at", 200)
                : importedMetadata is null ? null : Text(importedMetadata, "source_recorded_at", 200);
            // A blank column alone does not invalidate standalone UTC. The editor removes
            // derived UTC on changes, but an explicit clear can also override nested provenance.
            var clearedSource = input.ContainsKey("source_recorded_at") && sourceRecorded is null
                && importedMetadata is not null && Text(importedMetadata, "source_recorded_at", 200) is not null;
            var sourceUtcText = clearedSource ? null : input.ContainsKey("source_recorded_at_utc")
                ? Text(input, "source_recorded_at_utc", 100)
                : importedMetadata is null ? null : Text(importedMetadata, "source_recorded_at_utc", 100);
            var enteredText = Text(input, "entered_at_utc", 100);
            if (sourceKind is "XLS" or "XLSX" or "CSV" or "PASTE"
                && TryCalendarDay(enteredText, out var startDay))
            {
                // A spreadsheet may remember the day without the actual entry clock. Keep
                // that calendar fact in provenance; never replace existing provenance or
                // manufacture a midnight. Leave Input intact until all validation succeeds.
                // A source time with a clock on that very day agrees with it and stays the
                // provenance (audit 2026-10-20 H2-5); a source time held only in UTC cannot
                // be checked against a local day and is never discarded for it.
                var sameDay = sourceRecorded is not null
                    && SourceDay(sourceRecorded) == startDay.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture);
                var timedSameDay = sameDay && !TryCalendarDay(sourceRecorded, out _);
                if (sourceUtcText is not null && !timedSameDay || sourceRecorded is not null && !sameDay)
                    throw Bad(CollectorTexts.ImportRowStartDateSourceConflict(enteredText!, sourceRecorded ?? sourceUtcText!));
                sourceRecorded ??= startDay.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture);
                enteredText = null;
                comparedFields.Add("source_recorded_at");
                comparedFields.Add("source_recorded_at_utc");
            }
            // An editable raw timestamp with an explicit zone owns its derived UTC cache.
            // Native exports without a zone retain their separately stored UTC provenance.
            var unchangedStoredSource = importedMetadata is not null && sourceUtcText is not null
                && string.Equals(sourceRecorded, Text(importedMetadata, "source_recorded_at", 200), StringComparison.Ordinal)
                && string.Equals(sourceUtcText, Text(importedMetadata, "source_recorded_at_utc", 100), StringComparison.Ordinal);
            var parseRawSource = !unchangedStoredSource && sourceRecorded is not null && (!string.IsNullOrWhiteSpace(timeZone)
                || Regex.IsMatch(sourceRecorded, ExplicitZoneSuffix, RegexOptions.CultureInvariant));
            var sourceDateOnly = TryCalendarDay(sourceRecorded, out _);
            var sourceUtc = sourceDateOnly ? null : ParseTime(parseRawSource ? sourceRecorded : sourceUtcText ?? sourceRecorded, timeZone, CollectorTexts.ImportTimeFieldSourceRecorded());
            if (sourceDateOnly) warnings.Add(CollectorTexts.ImportWarningSourceDateOnly());
            if (!sourceDateOnly && parseRawSource && sourceUtcText is not null
                && !string.Equals(sourceUtcText, UtcTimestamp.ToTextOrNull(sourceUtc), StringComparison.Ordinal))
                warnings.Add(CollectorTexts.ImportWarningSourceTimeRecomputed());
            var entered = ParseTime(enteredText, timeZone, CollectorTexts.ImportTimeFieldEntered());
            var ended = ParseTime(Text(input, "ended_at_utc", 100), timeZone, CollectorTexts.ImportTimeFieldEnded());
            var matched = ParseTime(Text(input, "matched_at_utc", 100), timeZone, CollectorTexts.ImportTimeFieldMatched());
            var contentId = Number(input, "content_id", int.MaxValue);
            var hasExplicitContentId = contentId is not null;
            var jobId = Number(input, "job_id", int.MaxValue);
            var jobName = Text(input, "job_name", 200);
            var jobBeforeAliases = jobId;
            if (jobId is null && jobName is not null)
            {
                var identifiedJob = JobCatalog.Default.FindByName(jobName);
                if (identifiedJob is not null) jobId = identifiedJob.JobId;
                else warnings.Add(CollectorTexts.ImportWarningJobUnmatched());
                jobBeforeAliases = JobBeforeAliases(jobName);
            }
            var dutyName = Text(input, "duty_name", 500);
            var region = ParseRegion(input);
            DutyInfo? named = null;
            if (contentId is null && dutyName is not null)
            {
                named = DutyCatalog.Default.FindByName(dutyName, region);
                contentId = named?.ContentId;
                // Like an unmatched job: the name is kept, but the user is told it names no single duty (audit 2026-11-26 H2-2).
                if (named is null) warnings.Add(CollectorTexts.ImportWarningDutyUnmatched());
            }
            // The facts of the row the name resolved to, not of whichever region's row a second lookup
            // by id meets (audit 2026-11-03 H2-3).
            var duty = named ?? DutyCatalog.Default.Find(contentId is null ? null : (int)contentId, region);
            var suppliedTerritoryId = Int(input, "territory_id");
            var suppliedDutyCategory = Text(input, "duty_category", 200);
            var job = JobCatalog.Default.Find(jobId is null ? null : (int)jobId);
            var result = ParseResult(input);
            if (Text(input, "result", 64) is null)
                warnings.Add(CollectorTexts.ImportWarningResultDefaulted());
            var duration = Number(input, "duration_ms", long.MaxValue);
            var text = Text(input, "reflection_text", ReflectionText.MaxLength);
            var moodText = Text(input, "reflection_mood", 32);
            var reflectionInput = input["reflection"] as JsonObject;
            if (!input.ContainsKey("reflection_text"))
                text = reflectionInput is null ? null : Text(reflectionInput, "text", ReflectionText.MaxLength);
            if (!input.ContainsKey("reflection_mood"))
                moodText = reflectionInput is null ? null : Text(reflectionInput, "mood", 32);
            var mood = ReflectionMood.Unknown;
            if (moodText is not null && !ReflectionText.TryParse(moodText, out mood))
                throw Bad(CollectorTexts.ImportRowMoodInvalid());
            var mentorConfirmed = Flag(input, "mentor_confirmed");
            if (mentorConfirmed is null) comparedFields.Remove("mentor_confirmed");
            var metadata = new RunImportMetadata(sourceKind, recordSourceName, sourceRecorded, sourceUtc,
                now, string.Empty, mentorConfirmed ?? true);
            var run = new MentorRun
            {
                RunId = id, Revision = 1, Source = RunSource.Import, Region = region,
                GameBuild = Text(input, "game_build", 200, trim: false),
                MentorRouletteId = Int(input, "mentor_roulette_id"),
                ContentId = contentId is null ? null : (int)contentId,
                TerritoryId = suppliedTerritoryId ?? duty?.TerritoryId,
                DutyName = dutyName ?? duty?.LocalizedName,
                DutyCategory = suppliedDutyCategory ?? duty?.DutyCategory,
                DutySource = contentId is not null ? DutySource.Manual : null,
                JobId = jobId is null ? null : (int)jobId,
                JobName = jobName ?? job?.NameZh ?? JobCatalog.UnknownJobName,
                Role = job?.Role ?? Role.Unknown,
                MatchedAtUtc = matched, EnteredAtUtc = entered, EndedAtUtc = ended,
                DurationMs = duration, Result = result,
                ContributesToGoal = Flag(input, "contributes_to_goal") ?? true,
                SoftDeleted = Flag(input, "soft_deleted") ?? false,
                // Commit requires selected, reviewed personal records. Missing time is
                // informational and imported UNKNOWN stays out of dashboard review too.
                PendingReview = false,
                Note = Text(input, "note", 1000),
                JoinedInProgress = EntryMode(input),
                ImportMetadata = metadata,
                Reflection = text is null ? null : new RunReflection(mood, text, now, now),
                CreatedAtUtc = ParseTime(Text(input, "created_at_utc", 100), timeZone, CollectorTexts.ImportTimeFieldCreated()) ?? now,
                UpdatedAtUtc = now,
            };
            if (run.ContentId is null && run.DutyName is null && run.JobId is null
                && (jobName is null || jobName == JobCatalog.UnknownJobName)
                && matched is null && entered is null && ended is null && sourceRecorded is null && sourceUtc is null
                && text is null && run.Note is null)
                throw Bad(CollectorTexts.ImportRowEmpty());
            run = RunMutationValidation.ValidateFinalValue(run, input.ContainsKey("duration_ms"));
            if (run.IsIncompleteImport) warnings.Add(run.Result == RunResult.Unknown
                ? CollectorTexts.ImportWarningResultUnknown()
                : CollectorTexts.ImportWarningTimeMissing());
            if (text is not null && mood == ReflectionMood.Unknown) warnings.Add(CollectorTexts.ImportWarningMoodMissing());
            if (input["warnings"] is JsonArray sourceWarnings)
                warnings.AddRange(sourceWarnings.OfType<JsonValue>().Select(value => ImportRowText.Verbatim(value.ToString())).Take(20));
            var signature = Facts(run);
            var key = Text(input, "source_key", 500);
            // AssignSourceKeys tracks generated keys (including blank legacy identities)
            // through preview rechecks. Only a source-supplied key asserts identity here.
            if (stable || key is null || legacySourceKey is not null) comparedFields.Remove("source_key");
            var identity = string.Join('\n', sourceKind, recordSourceName ?? string.Empty, stable ? id : key ?? string.Empty);
            var fingerprint = Hash(identity + '\n' + signature);
            var hadBlankIdentity = !stable && legacySourceKey == string.Empty;
            if (hadBlankIdentity) legacySourceKey = null;
            var regionalFingerprints = RegionalFingerprints(run, dutyName, hasExplicitContentId, suppliedTerritoryId,
                suppliedDutyCategory, identity, jobBeforeAliases);
            var legacyFingerprint = stable || legacySourceKey is null ? null
                : Hash(string.Join('\n', sourceKind, recordSourceName ?? string.Empty, legacySourceKey, signature));
            IReadOnlyList<string> legacyRegionless = [];
            if (legacyFingerprint is not null && run.Region != Region.Unknown)
            {
                var legacyIdentity = string.Join('\n', sourceKind, recordSourceName ?? string.Empty, legacySourceKey);
                var regionless = InRegion(run, Region.Unknown, dutyName, hasExplicitContentId, suppliedTerritoryId, suppliedDutyCategory);
                legacyRegionless = jobBeforeAliases == jobId
                    ? [Hash(legacyIdentity + '\n' + Facts(regionless))]
                    : [Hash(legacyIdentity + '\n' + Facts(regionless)),
                        Hash(legacyIdentity + '\n' + Facts(regionless with { JobId = (int?)jobBeforeAliases }))];
            }
            // job_id is one of the hashed facts: a 职业 text 1.7.3 resolved otherwise gave the row other facts then (RV5-3).
            var preAliasFingerprint = jobBeforeAliases == jobId ? null
                : Hash(string.Join('\n', sourceKind, recordSourceName ?? string.Empty,
                    stable ? id : legacySourceKey ?? key ?? string.Empty,
                    Facts(run with { JobId = jobBeforeAliases is null ? null : (int)jobBeforeAliases })));
            var preAliasKeyFingerprint = jobBeforeAliases == jobId || stable || legacySourceKey is null ? null
                : Hash(identity + '\n' + Facts(run with { JobId = jobBeforeAliases is null ? null : (int)jobBeforeAliases }));
            var newlyMatchedName = NamedOnlyLately(named, dutyName);
            var previousDuty = newlyMatchedName ? PreviouslyNamedRun(input, run)
                : BeforeTraditionalCatalogueEntry(run, duty, dutyName, hasExplicitContentId,
                    suppliedTerritoryId, suppliedDutyCategory);
            var previousDutyNameFingerprints = PreviousDutyNameFingerprints(previousDuty, stable ? id : key,
                stable ? null : legacySourceKey, jobBeforeAliases);
            // The same earlier name scan over the row without its region, when a re-check gave it one: what an
            // earlier version stored for a file without a 区服 column (阿修罗歼灭战 named no duty then). Under the
            // whole-file key it is that row's exact identity; under its own key, like the other regions' forms, it
            // only offers a possible duplicate (audit 2026-12-06, H2-1).
            MentorRun? regionlessDuty = null;
            if (run.Region != Region.Unknown)
            {
                var match = hasExplicitContentId ? DutyCatalog.Default.Find(run.ContentId, Region.Unknown)
                    : DutyCatalog.Default.FindByName(dutyName, Region.Unknown);
                if (!hasExplicitContentId && NamedOnlyLately(match, dutyName))
                    regionlessDuty = PreviouslyNamedRun(input, InRegion(run, Region.Unknown, dutyName,
                        hasExplicitContentId, suppliedTerritoryId, suppliedDutyCategory));
                else if (match?.Region == Region.Tc)
                    regionlessDuty = BeforeTraditionalCatalogueEntry(run with { Region = Region.Unknown },
                        match, dutyName, hasExplicitContentId, suppliedTerritoryId, suppliedDutyCategory);
            }
            if (regionlessDuty is not null)
            {
                if (legacyFingerprint is not null)
                    legacyRegionless = [.. legacyRegionless,
                        .. PreviousDutyNameFingerprints(regionlessDuty, legacySourceKey, null, jobBeforeAliases)];
                regionalFingerprints = [.. regionalFingerprints,
                    .. PreviousDutyNameFingerprints(regionlessDuty, stable ? id : key, null, jobBeforeAliases)];
            }
            BlankImportIdentity? blankIdentity = null;
            if (hadBlankIdentity)
            {
                var oldIdentity = string.Join('\n', sourceKind, recordSourceName ?? string.Empty, string.Empty);
                var oldJobHash = jobBeforeAliases == jobId ? null
                    : Hash(oldIdentity + '\n' + Facts(run with { JobId = (int?)jobBeforeAliases }));
                blankIdentity = new(Hash(oldIdentity + '\n' + signature), oldJobHash,
                    PreviousDutyNameFingerprints(previousDuty, string.Empty, null, jobBeforeAliases),
                    RegionalFingerprints(run, dutyName, hasExplicitContentId, suppliedTerritoryId, suppliedDutyCategory,
                        oldIdentity, jobBeforeAliases));
            }
            run = run with { ImportMetadata = metadata with { SourceFingerprint = fingerprint } };
            // Canonical editable values; generated local UUID stays absent when the source had none.
            var canonical = Wire.Run(run);
            // Keep absent source fields absent: a CSV export cannot conflict over JSON-only facts.
            // A game time written without a zone stays as written, like source_recorded_at: it was read in
            // the selected region, and a check in another region must read it again (audit 2026-10-20 H2-4).
            foreach (var field in input.Select(pair => pair.Key).ToArray())
            {
                // Empty catalog fields stay empty in the editable source. A changed name or
                // region must be re-inferred, rather than retaining a previous preview's id/map/category.
                var supplied = field switch
                {
                    "content_id" => hasExplicitContentId,
                    "duty_name" when previousDuty is not null => dutyName is not null,
                    "territory_id" => suppliedTerritoryId is not null,
                    "duty_category" => suppliedDutyCategory is not null,
                    _ => true,
                };
                if (canonical.ContainsKey(field) && supplied
                    && !(canonical[field] is not null && IsLocalTimeText(field, input[field])))
                    input[field] = canonical[field]?.DeepClone();
            }
            // A recheck flattens nested metadata. Do not turn the display default into a claim.
            if (mentorConfirmed is null && input["import_metadata"] is JsonObject editableMetadata)
                editableMetadata.Remove("mentor_confirmed");
            input["run_id"] = stable ? id : null;
            if (sourceRecorded is not null) input["source_recorded_at"] = sourceRecorded;
            if (sourceUtc is not null || clearedSource || sourceDateOnly) input["source_recorded_at_utc"] = UtcTimestamp.ToTextOrNull(sourceUtc);
            input["source_key"] = key;
            if (text is not null)
            {
                input["reflection_text"] = text;
                if (moodText is not null) input["reflection_mood"] = ReflectionText.Format(mood);
            }
            return new ImportCandidate(row.RowNumber, input, run, stable, comparedFields, errors, warnings, legacyFingerprint,
                preAliasFingerprint, previousDutyNameFingerprints, regionalFingerprints, preAliasKeyFingerprint, blankIdentity,
                legacyRegionless) { CachePreviousDutyNames = newlyMatchedName };
        }
        catch (Exception failure) when (failure is CollectorException or FormatException or ArgumentException or InvalidOperationException or TimeZoneNotFoundException or InvalidTimeZoneException)
        {
            // RunMutationValidation and this normalizer word their refusals by the catalogue; the system's
            // FormatException, ArgumentException and time-zone messages travel as they are, without a reference.
            errors.Add(failure is CollectorException { Text: { } known } ? known : ImportRowText.Verbatim(failure.Message));
            return new ImportCandidate(row.RowNumber, input, null, false, comparedFields, errors, warnings);
        }
    }

    public static string Hash(string value) => Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(value))).ToLowerInvariant();

    /// <summary>
    /// The fingerprints of <see cref="ImportCandidate.RegionalFingerprints"/>: the duty identity and its catalogue facts
    /// resolved as that region's preview resolves them, everything else as it is.
    /// </summary>
    private static IReadOnlyList<string> RegionalFingerprints(MentorRun run, string? dutyName, bool hasExplicitContentId,
        int? suppliedTerritoryId, string? suppliedDutyCategory, string identity, long? jobBeforeAliases)
    {
        var fingerprints = new List<string>(4);
        foreach (var other in new[] { Region.Cn, Region.Global, Region.Tc, Region.Unknown }.Where(region => region != run.Region))
        {
            var regional = InRegion(run, other, dutyName, hasExplicitContentId, suppliedTerritoryId, suppliedDutyCategory);
            fingerprints.Add(Hash(identity + '\n' + Facts(regional)));
            if (other == Region.Unknown && jobBeforeAliases != run.JobId)
                fingerprints.Add(Hash(identity + '\n' + Facts(regional with { JobId = jobBeforeAliases is null ? null : (int)jobBeforeAliases })));
        }
        return fingerprints;
    }

    /// <summary>The run as a preview in <paramref name="region"/> resolves it: the duty identity and its catalogue facts.</summary>
    private static MentorRun InRegion(MentorRun run, Region region, string? dutyName, bool hasExplicitContentId,
        int? suppliedTerritoryId, string? suppliedDutyCategory)
    {
        var byName = hasExplicitContentId || dutyName is null ? null : DutyCatalog.Default.FindByName(dutyName, region);
        var contentId = hasExplicitContentId ? run.ContentId : byName?.ContentId;
        var duty = byName ?? DutyCatalog.Default.Find(contentId, region);
        return run with
        {
            Region = region, ContentId = contentId,
            TerritoryId = suppliedTerritoryId ?? duty?.TerritoryId,
            DutyName = dutyName ?? duty?.LocalizedName,
            DutyCategory = suppliedDutyCategory ?? duty?.DutyCategory,
        };
    }

    /// <summary>
    /// True when a duty name resolves only through the audited preference or a loose GLOBAL spelling ("The …", a hyphen
    /// for the en dash), which named no duty before (audit 2026-11-26 H2-2), so its earlier imports carry the identity
    /// of the exact-name scan as well (<see cref="PreviouslyNamedRun"/>). Never for a row with an explicit id, whose
    /// name resolves nothing (<paramref name="named"/> is null then).
    /// </summary>
    /// <param name="named">The duty the name resolves to now.</param>
    /// <param name="dutyName">The name as the source wrote it.</param>
    private static bool NamedOnlyLately(DutyInfo? named, string? dutyName) =>
        named is not null && (named.PreferredForNameMatching
            || !string.Equals(named.LocalizedName, dutyName, StringComparison.Ordinal));

    /// <summary>
    /// Reproduces the pre-preference name scan solely for matching earlier import provenance.
    /// Restores only catalog-derived duty facts; explicit territory/category values remain facts.
    /// Both source-key generations and the pre-alias job form are checked, so upgrading never
    /// recreates a stored or permanently erased row merely because its name is now resolvable.
    /// </summary>
    private static MentorRun? PreviouslyNamedRun(JsonObject input, MentorRun run)
    {
        var matches = DutyCatalog.Default.Documents.SelectMany(document => document.Rows.Values)
            .Where(row => string.Equals(row.LocalizedName, run.DutyName, StringComparison.Ordinal))
            .Select(row => row.ContentId).Distinct().Take(2).ToArray();
        int? previousId = matches.Length == 1 ? matches[0] : null;
        if (previousId == run.ContentId)
        {
            return null;
        }

        var previousDuty = DutyCatalog.Default.Find(previousId, run.Region);
        return run with
        {
            ContentId = previousId,
            TerritoryId = Int(input, "territory_id") ?? previousDuty?.TerritoryId,
            DutyCategory = Text(input, "duty_category", 200) ?? previousDuty?.DutyCategory,
        };
    }

    // 繁中旧表未收录时，导入只保留原始单元格。仅在实际命中繁中行时复原旧指纹，
    // 避免 UNKNOWN 的同编号国服记录被误认。内嵌目录按版本降序排列。
    private static MentorRun? BeforeTraditionalCatalogueEntry(MentorRun run, DutyInfo? duty, string? dutyName,
        bool hasExplicitContentId, int? suppliedTerritoryId, string? suppliedDutyCategory)
    {
        if (duty?.Region != Region.Tc) return null;
        var first = DutyCatalog.Default.Documents.LastOrDefault(document => document.Region == Region.Tc && !document.IsSample);
        if (first is null || first.Rows.ContainsKey(duty.ContentId)) return null;
        return run with
        {
            ContentId = hasExplicitContentId ? run.ContentId : null,
            DutyName = dutyName,
            TerritoryId = suppliedTerritoryId,
            DutyCategory = suppliedDutyCategory,
        };
    }

    private static IReadOnlyList<string> PreviousDutyNameFingerprints(MentorRun? previous, string? sourceKey,
        string? legacySourceKey, long? jobBeforeAliases)
    {
        if (previous is null) return [];
        var keys = new[] { sourceKey ?? string.Empty, legacySourceKey }.OfType<string>().Distinct(StringComparer.Ordinal);
        var jobs = previous.JobId == jobBeforeAliases ? new[] { previous.JobId }
            : new[] { previous.JobId, (int?)jobBeforeAliases };
        return keys.SelectMany(key => jobs.Select(job => Hash(string.Join('\n', previous.ImportMetadata!.SourceKind,
                previous.ImportMetadata.SourceName ?? string.Empty, key, Facts(previous with { JobId = job })))))
            .Distinct(StringComparer.Ordinal).ToArray();
    }

    /// <summary>
    /// The job a 职业 text named in 1.7.3, before approved Chinese aliases: the full Chinese name, the English name or the
    /// abbreviation of exactly one job, ignoring case; null otherwise (re-review 2026-10-21, RV5-3).
    /// </summary>
    private static int? JobBeforeAliases(string jobName)
    {
        var named = JobCatalog.Default.Jobs.Where(job =>
            string.Equals(job.NameZh, jobName, StringComparison.OrdinalIgnoreCase)
            || string.Equals(job.NameEn, jobName, StringComparison.OrdinalIgnoreCase)
            || string.Equals(job.Abbreviation, jobName, StringComparison.OrdinalIgnoreCase)).Take(2).ToArray();
        return named.Length == 1 ? named[0].JobId : null;
    }

    /// <summary>
    /// A source row's own values in a fixed form for its identity: fields in ordinal order, text trimmed,
    /// empty cells left out, so a column added empty or moved does not change who the row is.
    /// </summary>
    public static string CanonicalValues(JsonObject values)
    {
        var canonical = new JsonObject();
        foreach (var (key, value) in values.OrderBy(pair => pair.Key, StringComparer.Ordinal))
        {
            if (value is null) continue;
            if (value is JsonValue scalar && scalar.TryGetValue<string>(out var text))
            {
                if (string.IsNullOrWhiteSpace(text)) continue;
                canonical[key] = text.Trim();
            }
            else canonical[key] = value.DeepClone();
        }
        return canonical.ToJsonString(Wire.JsonOptions);
    }

    /// <summary>
    /// The calendar day a source text begins with (<c>yyyy-M-d</c>, <c>yyyy/M/d</c> or <c>yyyy.M.d</c>, alone or
    /// before its clock) as <c>yyyy-MM-dd</c>: the day as the source wrote it, in no particular zone. Null otherwise.
    /// </summary>
    public static string? SourceDay(string? text)
    {
        if (text is null) return null;
        var match = Regex.Match(text, @"^(\d{4})[-/.](\d{1,2})[-/.](\d{1,2})(?:$|[T\s])", RegexOptions.CultureInvariant);
        if (!match.Success) return null;
        int Part(int index) => int.Parse(match.Groups[index].Value, NumberStyles.None, CultureInfo.InvariantCulture);
        return string.Format(CultureInfo.InvariantCulture, "{0:D4}-{1:D2}-{2:D2}", Part(1), Part(2), Part(3));
    }

    // For comparison only. Keep stored facts and historical fingerprints unchanged.
    internal static int? DutyIdentity(int? content, int? territory, Region region) =>
        DutyCatalog.Default.ResolveContentId(content, territory, region);

    /// <summary>Captured identity and audit counters are excluded; conflicting personal facts are retained.</summary>
    public static bool SameProvidedFacts(ImportCandidate incoming, MentorRun local)
    {
        if (!incoming.AgreesOnMentorConfirmation(local.ImportMetadata?.MentorConfirmed)) return false;
        var run = incoming.Run!;
        var importedFacts = FactValues(run);
        var localFacts = FactValues(local);
        // Native CSV has no territory column. Its blank content_id still agrees with
        // a territory-only run, even when the normalizer inferred an id from the name.
        if (incoming.ComparedFields.Contains("content_id") && run.ContentId != local.ContentId)
        {
            var supplied = Int(incoming.Input, "content_id");
            if (supplied == local.ContentId) importedFacts["content_id"] = supplied;
            else
            {
                importedFacts["content_id"] = DutyIdentity(supplied, Int(incoming.Input, "territory_id"), run.Region);
                localFacts["content_id"] = DutyIdentity(local.ContentId, local.TerritoryId, local.Region);
            }
        }
        // Comparison includes explicit optional facts even when the historical fingerprint
        // omitted their keys. Keep FactValues unchanged so old import identities still match.
        importedFacts["joined_in_progress"] = run.JoinedInProgress;
        localFacts["joined_in_progress"] = local.JoinedInProgress;
        // A note is stored as typed but read back trimmed, so surrounding whitespace is no difference
        // (audit 2026-11-20, H2-1). The fingerprint in FactValues stays as it was.
        localFacts["note"] = string.IsNullOrWhiteSpace(local.Note) ? null : local.Note.Trim();
        return incoming.ComparedFields.Where(importedFacts.ContainsKey)
            .All(field => JsonNode.DeepEquals(importedFacts[field], localFacts[field]));
    }

    public static string Facts(MentorRun run) => FactValues(run).ToJsonString(Wire.JsonOptions);

    private static JsonObject FactValues(MentorRun run)
    {
        var facts = new JsonObject
        {
            ["region"] = EnumWire<Region>.Format(run.Region), ["content_id"] = run.ContentId,
            ["mentor_roulette_id"] = run.MentorRouletteId,
            ["territory_id"] = run.TerritoryId, ["duty_name"] = run.DutyName, ["duty_category"] = run.DutyCategory,
            ["job_id"] = run.JobId, ["job_name"] = run.JobName ?? JobCatalog.UnknownJobName,
            ["matched_at_utc"] = UtcTimestamp.ToTextOrNull(run.MatchedAtUtc),
            ["entered_at_utc"] = UtcTimestamp.ToTextOrNull(run.EnteredAtUtc),
            ["ended_at_utc"] = UtcTimestamp.ToTextOrNull(run.EndedAtUtc), ["duration_ms"] = run.DurationMs,
            ["result"] = EnumWire<RunResult>.Format(run.Result), ["contributes_to_goal"] = run.ContributesToGoal,
            ["soft_deleted"] = run.SoftDeleted, ["note"] = run.Note,
            ["reflection_text"] = run.Reflection?.Text,
            ["reflection_mood"] = run.Reflection is null ? null : ReflectionText.Format(run.Reflection.Mood),
            ["source_recorded_at"] = run.ImportMetadata?.SourceRecordedAt,
            ["source_recorded_at_utc"] = UtcTimestamp.ToTextOrNull(run.ImportMetadata?.SourceRecordedAtUtc),
        };
        // Only when the source said how the duty was entered. A JsonObject writes null
        // properties, so an unconditional key would change the fingerprint of every row from
        // every source, and no import made before the field existed would read as a duplicate
        // (or be kept out by its purge tombstone) any more.
        if (run.JoinedInProgress is { } joined)
        {
            facts["joined_in_progress"] = joined;
        }
        // Build is preserved provenance, but was historically absent from personal-fact
        // fingerprints. Retaining that identity keeps earlier imports and purge markers
        // recognizable when the original JSON/backup already supplied a build.

        return facts;
    }

    private static string? Text(JsonObject input, string key, int max, bool trim = true)
    {
        if (input[key] is null) return null;
        if (input[key] is not JsonValue value) throw Bad(CollectorTexts.ImportRowFieldNotScalar(key));
        var text = value.TryGetValue<string>(out var raw) ? (trim ? raw.Trim() : raw) : value.ToString();
        if (text.Length > max) throw Bad(CollectorTexts.ImportRowFieldTooLong(key, max));
        return string.IsNullOrWhiteSpace(text) ? null : text;
    }

    private static long? Number(JsonObject input, string key, long max)
    {
        var text = Text(input, key, 100);
        if (text is null) return null;
        if (!long.TryParse(text, NumberStyles.None, CultureInfo.InvariantCulture, out var value) || value < 0 || value > max)
            throw Bad(CollectorTexts.ImportRowFieldNotCount(key));
        return value;
    }
    private static int? Int(JsonObject input, string key) => Number(input, key, int.MaxValue) is { } value ? (int)value : null;
    private static bool? Flag(JsonObject input, string key)
    {
        var text = Text(input, key, 20);
        return text?.ToLowerInvariant() switch
        {
            null => null, "true" or "1" or "是" => true, "false" or "0" or "否" => false,
            _ => throw Bad(CollectorTexts.ImportRowFieldNotFlag(key)),
        };
    }

    /// <summary>Only the entry-mode field accepts historical table labels; blank remains unobserved.</summary>
    private static bool? EntryMode(JsonObject input) => Text(input, "joined_in_progress", 20) switch
    {
        "正常" or "开局进入" => false,
        "中途" or "中途加入" => true,
        _ => Flag(input, "joined_in_progress"),
    };
    private static T ParseEnum<T>(JsonObject input, string key, T fallback) where T : struct, Enum =>
        Text(input, key, 64) is { } text
            ? EnumWire<T>.TryParse(text, out var parsed) ? parsed : throw Bad(CollectorTexts.ImportRowFieldValueUnsupported(key))
            : fallback;
    /// <summary>
    /// The record's region: the template's 区服 words (国服 / 繁中服 / 国际服, also in Traditional spelling) or the wire
    /// tokens; a blank cell is UNKNOWN (audit 2026-11-03 H2-5). So is 未知区服, and the candidate carries both as
    /// <c>UNKNOWN</c>: for a row without a run id, the Desktop's default-region re-check gives either one the chosen
    /// region (audit 2026-12-06, H2-2).
    /// </summary>
    private static Region ParseRegion(JsonObject input) => Text(input, "region", 64) switch
    {
        "国服" or "國服" => Region.Cn,
        "繁中服" => Region.Tc,
        "国际服" or "國際服" => Region.Global,
        "未知区服" or "未知區服" => Region.Unknown,
        _ => ParseEnum(input, "region", Region.Unknown),
    };
    private static RunResult ParseResult(JsonObject input)
    {
        var text = Text(input, "result", 64);
        return text switch
        {
            "完成" or "通关" or "已完成" => RunResult.Completed,
            "未知" => RunResult.Unknown,
            null => RunResult.Completed,
            "离开" or "放弃" => RunResult.LeftOrAbandoned,
            "取消" => RunResult.CancelledBeforeEntry,
            "中断" => RunResult.Interrupted,
            "掉线" => RunResult.Disconnected,
            _ => EnumWire<RunResult>.TryParse(text, out var result) ? result : throw Bad(CollectorTexts.ImportRowResultInvalid()),
        };
    }

    /// <summary>A game or creation time in the source as local clock text, read in the selected region.</summary>
    private static bool IsLocalTimeText(string field, JsonNode? value) =>
        field is "matched_at_utc" or "entered_at_utc" or "ended_at_utc" or "created_at_utc"
        && value is JsonValue scalar && scalar.TryGetValue<string>(out var text) && !string.IsNullOrWhiteSpace(text)
        && !Regex.IsMatch(text.Trim(), ExplicitZoneSuffix, RegexOptions.CultureInvariant);

    /// <summary>Accepts only complete calendar days, with no clock or implicit calendar fields.</summary>
    private static bool TryCalendarDay(string? text, out DateTime day) => DateTime.TryParseExact(text,
        new[] { "yyyy-MM-dd", "yyyy/M/d", "yyyy.M.d" }, CultureInfo.InvariantCulture, DateTimeStyles.None, out day);

    private const string ExplicitZoneSuffix = @"(?:Z|[+-]\d{2}:\d{2})$";

    private static DateTimeOffset? ParseTime(string? text, string? zone, UserText field)
    {
        if (text is null) return null;
        // An offset such as +08:00 is not a clock. TryParse would supply midnight.
        var suffix = Regex.Match(text, ExplicitZoneSuffix, RegexOptions.CultureInvariant);
        var wallTime = suffix.Success ? text[..suffix.Index] : text;
        if (!Regex.IsMatch(wallTime, @"\d{1,2}:\d{2}", RegexOptions.CultureInvariant))
            throw Bad(CollectorTexts.ImportRowTimeDateOnly(field));
        if (suffix.Success)
        {
            // TryParse fills missing calendar fields from the host date. Require the same
            // complete numeric date as local imports before accepting an explicit offset.
            if (!Regex.IsMatch(text, @"^\d{4}[-/]\d{1,2}[-/]\d{1,2}(?:T|\s)", RegexOptions.CultureInvariant))
                throw Bad(CollectorTexts.ImportRowTimeDateMissing(field));
            if (DateTimeOffset.TryParse(text, CultureInfo.InvariantCulture, DateTimeStyles.None, out var offsetTime))
                return UtcTimestamp.Truncate(offsetTime);
        }
        var formats = new[] { "yyyy-MM-dd HH:mm:ss", "yyyy-MM-dd HH:mm", "yyyy/M/d H:mm:ss", "yyyy/M/d H:mm",
            "yyyy-MM-ddTHH:mm:ss", "yyyy-MM-ddTHH:mm:ss.FFFFFFF", "yyyy-MM-ddTHH:mm" };
        if (!DateTime.TryParseExact(text, formats, CultureInfo.InvariantCulture, DateTimeStyles.None, out var local))
            throw Bad(CollectorTexts.ImportRowTimeUnrecognized(field));
        if (string.IsNullOrWhiteSpace(zone)) throw Bad(CollectorTexts.ImportRowTimeZoneMissing(field));
        if (Regex.IsMatch(zone, @"^[+-]\d{2}:\d{2}$", RegexOptions.CultureInvariant))
        {
            if (!TimeSpan.TryParseExact(zone[1..], @"hh\:mm", CultureInfo.InvariantCulture, out var magnitude)
                || magnitude > TimeSpan.FromHours(14))
                throw Bad(CollectorTexts.IpcRequestTimeZoneUnknown());
            var offset = zone[0] == '-' ? -magnitude : magnitude;
            return UtcTimestamp.Truncate(new DateTimeOffset(local, offset));
        }
        var timeZone = TimeZoneInfo.FindSystemTimeZoneById(zone);
        local = DateTime.SpecifyKind(local, DateTimeKind.Unspecified);
        if (timeZone.IsInvalidTime(local) || timeZone.IsAmbiguousTime(local))
            throw Bad(CollectorTexts.ImportRowTimeAmbiguous(field));
        return UtcTimestamp.Truncate(new DateTimeOffset(TimeZoneInfo.ConvertTimeToUtc(local, timeZone)));
    }
    private static CollectorException Bad(UserText text) => CollectorException.BadRequest(text);
}
