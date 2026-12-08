using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Mutations;
using MentorRecorder.Collector.Domain.Queries;
using MentorRecorder.Collector.Domain.Statistics;
using MentorRecorder.Collector.Domain.Time;

namespace MentorRecorder.Collector.Ipc;

/// <summary>Paging arguments read from a request.</summary>
/// <param name="Page">One-based page number.</param>
/// <param name="PageSize">Page size, already capped at the contract maximum.</param>
public sealed record PageRequest(int Page, int PageSize);

/// <summary>
/// Turns validated payloads into domain requests.
///
/// Nothing here touches storage. A payload that gets past these functions is known to be
/// structurally valid, within every declared bound, and free of unknown fields, so the
/// storage layer only ever has to enforce business rules.
/// </summary>
public static class RequestParsers
{
    /// <summary>Reads a strict calendar month without accepting partial or normalized dates.</summary>
    public static string CalendarMonth(PayloadReader reader)
    {
        var month = reader.RequiredString("month", 7);
        if (month.Length != 7 || !DateOnly.TryParseExact(month + "-01", "yyyy-MM-dd",
                System.Globalization.CultureInfo.InvariantCulture,
                System.Globalization.DateTimeStyles.None, out var date) ||
            date.ToString("yyyy-MM", System.Globalization.CultureInfo.InvariantCulture) != month)
            throw CollectorException.BadRequest(CollectorTexts.IpcRequestMonthInvalid(), "payload.month");
        return month;
    }

    /// <summary>Reads a <c>$defs/RunFilter</c>.</summary>
    /// <param name="reader">Payload containing the filter, or null.</param>
    public static RunFilter? Filter(PayloadReader? reader)
    {
        if (reader is null)
        {
            return null;
        }

        reader.RejectUnknown(
            "from_utc", "to_utc", "date_field", "content_id", "duty_category", "job_id",
            "result", "source", "corrected_only", "include_deleted", "deleted_only", "with_reflection",
            "pending_review", "text", "name_text", "name_exact", "reflection_text", "run_id", "history_from_day",
            "history_to_day", "joined_in_progress", "region", "profile_id", "profile_unassigned");

        var filter = new RunFilter
        {
            Region = reader.Enum<Region>("region"),
            ProfileId = reader.Long("profile_id", 1),
            ProfileUnassigned = reader.Bool("profile_unassigned") ?? false,
            FromUtc = reader.Timestamp("from_utc"),
            RunIds = RunIds(reader, "run_id"),
            HistoryFromDay = HistoryDay(reader, "history_from_day"),
            HistoryToDay = HistoryDay(reader, "history_to_day"),
            ToUtc = reader.Timestamp("to_utc"),
            DateField = DateField(reader.String("date_field", 32)),
            ContentIds = reader.IntArray("content_id", 500, minimum: 0),
            DutyCategories = reader.StringArray("duty_category", 100),
            JobIds = reader.IntArray("job_id", 100, minimum: 0),
            Results = reader.EnumArray<RunResult>("result", 6),
            Sources = reader.EnumArray<RunSource>("source", 3),
            CorrectedOnly = reader.Bool("corrected_only") ?? false,
            IncludeDeleted = reader.Bool("include_deleted") ?? false,
            DeletedOnly = reader.Bool("deleted_only") ?? false,
            WithReflection = reader.Bool("with_reflection") ?? false,
            PendingReview = reader.Bool("pending_review"),
            JoinedInProgress = reader.Bool("joined_in_progress"),
            Text = reader.String("text", 200),
            NameText = reader.String("name_text", 200),
            NameExact = reader.StringArray("name_exact", RunFilter.MaxExactNames, 200, minLength: 1),
            ReflectionText = reader.String("reflection_text", 200),
        };

        if (filter.FromUtc is { } from && filter.ToUtc is { } to && from > to)
        {
            throw CollectorException.BadRequest(CollectorTexts.IpcFilterFromAfterTo(), "filter.from_utc");
        }

        if (filter.ProfileId is not null && filter.ProfileUnassigned)
        {
            throw CollectorException.BadRequest(CollectorTexts.IpcFilterProfileConflict(), "filter.profile_id");
        }

        if ((filter.HistoryFromDay is not null && (filter.DateField != RunDateField.HistoryDate || filter.FromUtc is null)) ||
            (filter.HistoryToDay is not null && (filter.DateField != RunDateField.HistoryDate || filter.ToUtc is null)))
            throw CollectorException.BadRequest(CollectorTexts.IpcFilterHistoryDayNeedsBounds(), "filter.history_from_day");
        if (filter.HistoryFromDay is { } fromDay && filter.HistoryToDay is { } toDay && string.CompareOrdinal(fromDay, toDay) > 0)
            throw CollectorException.BadRequest(CollectorTexts.IpcFilterHistoryFromAfterTo(), "filter.history_from_day");

        return filter;
    }

    /// <summary>Reads a <c>$defs/RunSort</c>.</summary>
    /// <param name="reader">Payload containing the sort, or null.</param>
    public static RunSort Sort(PayloadReader? reader)
    {
        if (reader is null)
        {
            return RunSort.Default;
        }

        reader.RejectUnknown("field", "direction");
        return new RunSort(SortField(reader.String("field", 32)), Direction(reader.String("direction", 8)));
    }

    /// <summary>Reads paging arguments and applies the contract cap.</summary>
    /// <param name="reader">Payload containing page and page_size.</param>
    public static PageRequest Paging(PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        return new PageRequest(
            reader.Int("page", 1, int.MaxValue) ?? 1,
            reader.Int("page_size", 1, Domain.Queries.Paging.MaxPageSize)
                ?? Domain.Queries.Paging.DefaultPageSize);
    }

    /// <summary>Reads a <c>$defs/CreateManualRunRequest</c>.</summary>
    /// <param name="requestId">Envelope request id, used as the idempotency key.</param>
    /// <param name="reader">Request payload.</param>
    public static CreateManualRunCommand CreateManualRun(string requestId, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        reader.RejectUnknown(
            "content_id", "duty_name", "duty_category", "job_id", "matched_at_utc",
            "entered_at_utc", "ended_at_utc", "duration_ms", "result", "contributes_to_goal",
            "reason", "note", "joined_in_progress", "region", "profile_id");

        return new CreateManualRunCommand
        {
            Region = reader.Has("region") ? reader.RequiredEnum<Region>("region") : Region.Unknown,
            ProfileId = reader.Long("profile_id", 1),
            RequestId = requestId,
            Reason = RequireReason(reader),
            Result = reader.RequiredEnum<RunResult>("result"),
            ContentId = reader.Int("content_id", 0),
            DutyName = reader.String("duty_name", 200),
            DutyCategory = reader.String("duty_category", 100),
            JobId = reader.Int("job_id", 0),
            MatchedAtUtc = reader.Timestamp("matched_at_utc"),
            EnteredAtUtc = reader.Timestamp("entered_at_utc"),
            EndedAtUtc = reader.Timestamp("ended_at_utc"),
            DurationMs = reader.Long("duration_ms"),
            DurationSpecified = reader.Has("duration_ms"),
            ContributesToGoal = reader.Bool("contributes_to_goal") ?? true,
            Note = reader.String("note", 1000),
            JoinedInProgress = reader.Bool("joined_in_progress"),
        };
    }

    /// <summary>Reads a <c>$defs/CorrectRunRequest</c>.</summary>
    /// <param name="requestId">Envelope request id, used as the idempotency key.</param>
    /// <param name="reader">Request payload.</param>
    public static CorrectRunCommand CorrectRun(string requestId, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        reader.RejectUnknown("run_id", "expected_revision", "reason", "changes");
        var runId = reader.RequiredUuid("run_id");
        var expectedRevision = reader.RequiredInt("expected_revision", 1);
        var reason = RequireReason(reader);
        var changes = reader.Object("changes")
            ?? throw CollectorException.BadRequest(CollectorTexts.IpcFieldMissing("changes"), "payload.changes");

        RunRegionMigration? assignment = null;
        if (changes.Has("region_assignment"))
        {
            var destination = changes.Object("region_assignment") ??
                throw CollectorException.BadRequest(CollectorTexts.IpcFieldMissing("region_assignment"),
                    "payload.changes.region_assignment");
            destination.RejectUnknown("region", "profile_id", "expected_baseline", "baseline_overlap");
            assignment = ReadRegionMigration(destination, maxOverlap: 1);
        }

        return new CorrectRunCommand(requestId, runId, expectedRevision, reason,
            Changes(changes, assignment is not null), assignment);
    }

    /// <summary>Reads the <c>changes</c> object of a correction.</summary>
    /// <param name="reader">Changes object.</param>
    /// <param name="allowsRegionAssignment">Whether the caller has already validated the separate assignment.</param>
    public static RunChangeSet Changes(PayloadReader reader, bool allowsRegionAssignment = false)
    {
        ArgumentNullException.ThrowIfNull(reader);

        reader.RejectUnknown(allowsRegionAssignment
            ? [.. RunFields.Correctable, "region_assignment"]
            : RunFields.Correctable.ToArray());
        var specified = new HashSet<string>(reader.Names, StringComparer.Ordinal);
        specified.Remove("region_assignment");

        var duration = reader.Long(RunFields.DurationMs);
        if (duration is < 0)
        {
            throw new CollectorException(
                ErrorCodes.NegativeDuration, CollectorTexts.MutationDurationNegative(), field: "changes.duration_ms");
        }

        // result and contributes_to_goal cannot be cleared - the contract allows no null for either - and a null
        // result would still count as specified, acknowledging a 待复核 record while changing nothing
        // (audit 2026-10-20, G-4). Refused as UpdateCaptureSettings refuses a null switch.
        if (reader.IsNull(RunFields.Result))
        {
            throw CollectorException.BadRequest(
                CollectorTexts.IpcFieldNotOneOf(RunFields.Result, string.Join(" / ", EnumWire<RunResult>.AllTokens)),
                "payload.changes." + RunFields.Result);
        }

        if (reader.IsNull(RunFields.ContributesToGoal))
        {
            throw CollectorException.BadRequest(
                CollectorTexts.IpcFieldNotBoolean(RunFields.ContributesToGoal), "payload.changes." + RunFields.ContributesToGoal);
        }

        // A correction may confirm a 待复核 record (false) but never send one back into review:
        // pending_review is set only by the machine, when it could not observe an ending. Null is no
        // confirmation either.
        var pendingReview = reader.Bool(RunFields.PendingReview);
        if (pendingReview is true || reader.IsNull(RunFields.PendingReview))
        {
            throw new CollectorException(
                ErrorCodes.BadRequest, CollectorTexts.MutationPendingReviewOnlyFalse(),
                field: "changes.pending_review");
        }

        return new RunChangeSet
        {
            Specified = specified,
            ContentId = reader.Int(RunFields.ContentId, 0),
            DutyName = reader.String(RunFields.DutyName, 200),
            DutyCategory = reader.String(RunFields.DutyCategory, 100),
            JobId = reader.Int(RunFields.JobId, 0),
            MatchedAtUtc = reader.Timestamp(RunFields.MatchedAtUtc),
            EnteredAtUtc = reader.Timestamp(RunFields.EnteredAtUtc),
            EndedAtUtc = reader.Timestamp(RunFields.EndedAtUtc),
            DurationMs = duration,
            Result = reader.Enum<RunResult>(RunFields.Result),
            ContributesToGoal = reader.Bool(RunFields.ContributesToGoal),
            Note = reader.String(RunFields.Note, 1000),
            JoinedInProgress = reader.Bool(RunFields.JoinedInProgress),
            PendingReview = pendingReview,
        };
    }

    /// <summary>Reads a <c>$defs/RunReasonRequest</c>.</summary>
    /// <param name="requestId">Envelope request id, used as the idempotency key.</param>
    /// <param name="reader">Request payload.</param>
    public static RunReasonCommand RunReason(string requestId, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        reader.RejectUnknown("run_id", "expected_revision", "reason");
        return new RunReasonCommand(
            requestId,
            reader.RequiredUuid("run_id"),
            reader.RequiredInt("expected_revision", 1),
            RequireReason(reader));
    }

    /// <summary>Reads a <c>$defs/UpdateAchievementBaselineRequest</c>.</summary>
    /// <param name="requestId">Envelope request id, used as the idempotency key.</param>
    /// <param name="reader">Request payload.</param>
    public static UpdateAchievementBaselineCommand UpdateBaseline(string requestId, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        reader.RejectUnknown(
            "goal_count", "baseline_completed_count", "baseline_effective_at", "reason", "region", "profile_id");
        return new UpdateAchievementBaselineCommand(
            requestId,
            reader.Int("goal_count", 1) ?? AchievementSettings.DefaultGoalCount,
            reader.RequiredInt("baseline_completed_count", 0),
            reader.RequiredTimestamp("baseline_effective_at"),
            RequireReason(reader),
            reader.Has("region") ? reader.RequiredEnum<Region>("region") : Region.Cn,
            reader.Long("profile_id", 1));
    }

    /// <summary>Reads a <c>$defs/CreateCharacterProfileRequest</c>.</summary>
    /// <param name="requestId">Envelope request id, used as the idempotency key.</param>
    /// <param name="reader">Request payload.</param>
    public static CreateCharacterProfileCommand CreateCharacterProfile(string requestId, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        reader.RejectUnknown(
            "region", "display_name", "goal_count", "baseline_completed_count", "make_current", "identity_id");
        return new CreateCharacterProfileCommand(
            requestId,
            reader.RequiredEnum<Region>("region"),
            reader.RequiredString("display_name", 200),
            reader.Int("goal_count", 1) ?? AchievementSettings.DefaultGoalCount,
            reader.Int("baseline_completed_count", 0) ?? 0,
            reader.Bool("make_current") ?? false,
            reader.Has("identity_id") ? RequiredIdentityId(reader) : null);
    }

    /// <summary>Reads a <c>$defs/UpdateCharacterProfileRequest</c>.</summary>
    /// <param name="requestId">Envelope request id, used as the idempotency key.</param>
    /// <param name="reader">Request payload.</param>
    public static UpdateCharacterProfileCommand UpdateCharacterProfile(string requestId, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        reader.RejectUnknown("profile_id", "display_name", "make_current", "forget_identities");
        var command = new UpdateCharacterProfileCommand(
            requestId,
            RequiredProfileId(reader),
            reader.Has("display_name") ? reader.RequiredString("display_name", 200) : null,
            reader.Bool("make_current") ?? false,
            reader.Bool("forget_identities") ?? false);
        if (command.DisplayName is null && !command.MakeCurrent && !command.ForgetIdentities)
        {
            throw CollectorException.BadRequest(CollectorTexts.MutationNoChanges(), "payload");
        }

        return command;
    }

    /// <summary>Reads a <c>$defs/DeleteCharacterProfileRequest</c>.</summary>
    /// <param name="requestId">Envelope request id, used as the idempotency key.</param>
    /// <param name="reader">Request payload.</param>
    public static DeleteCharacterProfileCommand DeleteCharacterProfile(string requestId, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        reader.RejectUnknown("profile_id");
        return new DeleteCharacterProfileCommand(requestId, RequiredProfileId(reader));
    }

    /// <summary>Reads a <c>$defs/ResolveCharacterIdentityRequest</c>.</summary>
    /// <param name="requestId">Envelope request id, used as the idempotency key.</param>
    /// <param name="reader">Request payload.</param>
    public static ResolveCharacterIdentityCommand ResolveCharacterIdentity(string requestId, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        reader.RejectUnknown("identity_id", "action", "profile_id", "display_name");
        var action = reader.RequiredEnum<CharacterIdentityAction>("action");
        // A profile says nothing for the other two answers; taking it silently would let a client
        // believe it had bound something.
        if (action != CharacterIdentityAction.Bind && reader.Has("profile_id"))
        {
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldUnknown("profile_id"), "payload.profile_id");
        }

        if (action != CharacterIdentityAction.Bind && reader.Has("display_name"))
        {
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldUnknown("display_name"), "payload.display_name");
        }

        return new ResolveCharacterIdentityCommand(
            requestId,
            RequiredIdentityId(reader),
            action,
            action == CharacterIdentityAction.Bind
                ? reader.Long("profile_id", 1)
                  ?? throw CollectorException.BadRequest(CollectorTexts.IdentityProfileRequired(), "payload.profile_id")
                : null,
            reader.Has("display_name") ? reader.RequiredString("display_name", 200) : null);
    }

    private static long RequiredIdentityId(PayloadReader reader) =>
        reader.Long("identity_id", 1)
        ?? throw CollectorException.BadRequest(CollectorTexts.IpcFieldMissing("identity_id"), "payload.identity_id");

    private static long RequiredProfileId(PayloadReader reader) =>
        reader.Long("profile_id", 1)
        ?? throw CollectorException.BadRequest(CollectorTexts.IpcFieldMissing("profile_id"), "payload.profile_id");

    /// <summary>Reads a <c>$defs/SetRunReflectionRequest</c>.</summary>
    /// <param name="requestId">Envelope request id, used as the idempotency key.</param>
    /// <param name="reader">Request payload.</param>
    public static SetRunReflectionCommand SetRunReflection(string requestId, PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        reader.RejectUnknown("run_id", "mood", "text");
        var runId = reader.RequiredUuid("run_id");

        if (!ReflectionText.TryParse(reader.RequiredString("mood", 16), out var mood))
        {
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldOnlyValues("mood", "good / ok / bad"), "payload.mood");
        }

        // Present but empty is legal and clears the reflection, so required-ness is checked
        // here rather than through RequiredString, which refuses the empty string.
        var text = reader.String("text", ReflectionText.MaxLength)
            ?? throw CollectorException.BadRequest(CollectorTexts.IpcFieldMissing("text"), "payload.text");

        return new SetRunReflectionCommand(requestId, runId, mood, text);
    }

    /// <summary>Reads the optional <c>recent_limit</c> of a <c>$defs/GetReflectionSummaryRequest</c>.</summary>
    /// <param name="reader">Request payload.</param>
    public static int ReflectionRecentLimit(PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        reader.RejectUnknown("recent_limit");
        return reader.Int("recent_limit", 0, 20) ?? 3;
    }

    /// <summary>
    /// Reads the optional <c>trend_granularity</c> of a <c>$defs/StatsRequest</c>.
    /// </summary>
    /// <param name="reader">Request payload.</param>
    public static TrendGranularity TrendGranularity(PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        return reader.String("trend_granularity", 16) switch
        {
            null or "day" => Domain.Statistics.TrendGranularity.Day,
            "week" => Domain.Statistics.TrendGranularity.Week,
            "month" => Domain.Statistics.TrendGranularity.Month,
            _ => throw CollectorException.BadRequest(
                CollectorTexts.IpcFieldOnlyValues("trend_granularity", "day / week / month"), "trend_granularity"),
        };
    }

    /// <summary>
    /// Reads the optional <c>trend_time_zone</c> of a <c>$defs/StatsRequest</c>: the calendar the
    /// completion trend is cut in.
    ///
    /// Left out, the trend keeps the legacy UTC days. Null asks for the 显示时区 in force
    /// (<see cref="DisplayTimeZone.Current"/>): while the Desktop follows the computer that is
    /// <see cref="TimeZoneInfo.Local"/> as Windows has it configured - the calendar
    /// <c>QueryRunCalendarDays</c> cuts - with no zone id to look up again, so a computer whose
    /// automatic daylight-saving adjustment is off gets the same days on both. A zone id this
    /// Collector cannot resolve, a blank one included, never fails the dashboard: the trend falls
    /// back to the display zone in force and the reply says so (audit 2026-12-06, G2-1). A value
    /// that is not a string, or is longer than the contract allows, is refused like any malformed
    /// field.
    /// </summary>
    /// <param name="reader">Request payload.</param>
    public static TrendCalendar TrendTimeZone(PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        const string field = "trend_time_zone";
        if (!reader.Has(field))
            return TrendCalendar.Utc;

        var id = reader.String(field, DisplayTimeZone.MaxIdLength);
        if (id is null)
            return new TrendCalendar(DisplayTimeZone.Current);

        if (!string.IsNullOrWhiteSpace(id))
        {
            try
            {
                return new TrendCalendar(DisplayTimeZone.ResolveZone(id));
            }
            catch (TimeZoneNotFoundException)
            {
                // Not refused: the fallback below is reported to the client through the flag.
            }
        }

        return new TrendCalendar(DisplayTimeZone.Current, Unresolved: true);
    }

    /// <summary>
    /// Reads a <c>$defs/ExportDiagnosticsReportRequest</c>: an optional destination, an
    /// optional permission to replace a file that is already there, and the Desktop's optional
    /// description of itself. The destination is validated by the export layer, not here: where
    /// a path lands is a filesystem fact rather than a payload shape.
    /// </summary>
    /// <param name="reader">Request payload.</param>
    public static DiagnosticsReportRequest DiagnosticsReport(PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        reader.RejectUnknown("target_path", "overwrite", "desktop");
        return new DiagnosticsReportRequest(
            reader.String("target_path", 32000),
            reader.Bool("overwrite") ?? false,
            reader.Object("desktop") is { } desktop ? DesktopState(desktop) : null);
    }

    /// <summary>
    /// Reads a <c>$defs/DiagnosticsDesktopState</c>. Every field is required and every value is a
    /// declared token or a flag: the state is copied into a report users attach to a public
    /// issue, so nothing the Desktop could fill with free text is accepted (issue #69).
    /// </summary>
    /// <param name="reader">The <c>desktop</c> object.</param>
    private static Diagnostics.DesktopReportState DesktopState(PayloadReader reader)
    {
        reader.RejectUnknown("graphics_api", "gpu_vendor", "animations", "floating_window");
        var window = reader.RequiredObject("floating_window");
        window.RejectUnknown("visible", "form", "locked");
        return new Diagnostics.DesktopReportState(
            reader.RequiredEnum<Diagnostics.DesktopGraphicsApi>("graphics_api"),
            reader.RequiredEnum<Diagnostics.DesktopGpuVendor>("gpu_vendor"),
            reader.RequiredBool("animations"),
            new Diagnostics.FloatingWindowState(
                window.RequiredBool("visible"),
                window.RequiredEnum<Diagnostics.FloatingWindowForm>("form"),
                window.RequiredBool("locked")));
    }

    /// <summary>Reads a <c>$defs/UpdateCaptureSettingsRequest</c>.</summary>
    /// <param name="reader">Request payload.</param>
    public static Capture.CaptureSettingsUpdate CaptureSettings(PayloadReader reader)
    {
        ArgumentNullException.ThrowIfNull(reader);

        reader.RejectUnknown(
            "follow_game", "autostart", "adapter_id", "log_retention_days",
            "allow_without_profile", "region_override", "candidate_validation_enabled", "research_payload_opcodes",
            "auto_calibration_enabled", "shared_calibration_enabled", "update_check_enabled",
            "character_identification_enabled", "candidate_round_id", "candidate_round_profile_id");

        var candidate = reader.Bool("candidate_validation_enabled");
        var roundId = reader.Has("candidate_round_id")
            ? Guid.Parse(reader.RequiredUuid("candidate_round_id")).ToString("D") : null;
        var roundProfile = reader.Has("candidate_round_profile_id")
            ? reader.RequiredString("candidate_round_profile_id", 256) : null;
        if (roundId is not null || roundProfile is not null)
        {
            reader.RejectUnknown("candidate_validation_enabled", "research_payload_opcodes",
                "candidate_round_id", "candidate_round_profile_id");
            if (roundId is null)
                throw CollectorException.BadRequest(CollectorTexts.IpcFieldMissing("candidate_round_id"), "payload.candidate_round_id");
            if (candidate is null)
                throw CollectorException.BadRequest(CollectorTexts.IpcFieldMissing("candidate_validation_enabled"), "payload.candidate_validation_enabled");
            if (candidate == true && roundProfile is null)
                throw CollectorException.BadRequest(CollectorTexts.IpcFieldMissing("candidate_round_profile_id"), "payload.candidate_round_profile_id");
            if (candidate == false && roundProfile is not null)
                throw CollectorException.BadRequest(CollectorTexts.IpcFieldUnknown("candidate_round_profile_id"), "payload.candidate_round_profile_id");
        }

        // adapter_id and region_override distinguish "not named" from "named as null": for
        // both, null is a request to clear the value, not a request to leave it alone.
        var adapterSpecified = reader.Has("adapter_id");
        if (reader.IsNull("research_payload_opcodes"))
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldArrayOrEmpty("research_payload_opcodes"), "payload.research_payload_opcodes");
        if (reader.Has("candidate_validation_enabled") && reader.Bool("candidate_validation_enabled") is null)
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldNotBoolean("candidate_validation_enabled"), "payload.candidate_validation_enabled");
        if (reader.Has("update_check_enabled") && reader.Bool("update_check_enabled") is null)
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldNotBoolean("update_check_enabled"), "payload.update_check_enabled");
        if (reader.Has("character_identification_enabled") && reader.Bool("character_identification_enabled") is null)
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldNotBoolean("character_identification_enabled"), "payload.character_identification_enabled");
        var regionSpecified = reader.Has("region_override");
        var regionText = reader.String("region_override", 16);
        if (regionSpecified && regionText is not (null or "CN" or "TC" or "GLOBAL"))
        {
            throw CollectorException.BadRequest(
                CollectorTexts.IpcFieldEither("region_override", "CN / TC / GLOBAL", "null"), "payload.region_override");
        }

        return new Capture.CaptureSettingsUpdate
        {
            CandidateValidationEnabled = candidate,
            CandidateRoundId = roundId,
            CandidateRoundProfileId = roundProfile,
            ResearchPayloadOpcodes = reader.Has("research_payload_opcodes")
                ? Capture.ResearchPayloadPolicy.Normalize(reader.StringArray("research_payload_opcodes", Capture.ResearchPayloadPolicy.MaxOpcodes)) : null,
            AutoCalibrationEnabled = reader.Bool("auto_calibration_enabled"),
            SharedCalibrationEnabled = reader.Bool("shared_calibration_enabled"),
            UpdateCheckEnabled = reader.Bool("update_check_enabled"),
            CharacterIdentificationEnabled = reader.Bool("character_identification_enabled"),
            FollowGame = reader.Bool("follow_game"),
            Autostart = reader.Bool("autostart"),
            AdapterId = reader.String("adapter_id", 400),
            AdapterSpecified = adapterSpecified,
            LogRetentionDays = reader.Int(
                "log_retention_days",
                Diagnostics.RotatingFileLogger.MinRetentionDays,
                Diagnostics.RotatingFileLogger.MaxRetentionDays),
            AllowWithoutProfile = reader.Bool("allow_without_profile"),
            RegionOverride = regionText switch
            {
                "CN" => Domain.Region.Cn,
                "TC" => Domain.Region.Tc,
                "GLOBAL" => Domain.Region.Global,
                _ => null,
            },
            RegionOverrideSpecified = regionSpecified,
        };
    }

    private static string RequireReason(PayloadReader reader)
    {
        var reason = reader.String("reason", MutationText.MaxReasonLength);
        return MutationText.IsUsableReason(reason)
            ? reason!.Trim()
            : throw new CollectorException(
                ErrorCodes.ReasonRequired,
                CollectorTexts.MutationReasonRequired(),
                field: "reason");
    }

    private static RunDateField DateField(string? text) => text switch
    {
        "history_date" => RunDateField.HistoryDate,
        null or "entered_at_utc" => RunDateField.EnteredAtUtc,
        "matched_at_utc" => RunDateField.MatchedAtUtc,
        "ended_at_utc" => RunDateField.EndedAtUtc,
        _ => throw CollectorException.BadRequest(
            CollectorTexts.IpcFieldOnlyValues("date_field", "history_date / matched_at_utc / entered_at_utc / ended_at_utc"), "filter.date_field"),
    };

    private static RunSortField SortField(string? text) => text switch
    {
        "history_date" => RunSortField.HistoryDate,
        null or "entered_at_utc" => RunSortField.EnteredAtUtc,
        "matched_at_utc" => RunSortField.MatchedAtUtc,
        "ended_at_utc" => RunSortField.EndedAtUtc,
        "duration_ms" => RunSortField.DurationMs,
        "duty_name" => RunSortField.DutyName,
        _ => throw CollectorException.BadRequest(CollectorTexts.IpcFieldUndeclaredValue("sort.field"), "sort.field"),
    };

    private static SortDirection Direction(string? text) => text switch
    {
        null or "desc" => SortDirection.Desc,
        "asc" => SortDirection.Asc,
        _ => throw CollectorException.BadRequest(CollectorTexts.IpcFieldEither("sort.direction", "asc", "desc"), "sort.direction"),
    };

    public static BatchMutateRunsCommand BatchMutateRuns(string requestId, PayloadReader reader)
    {
        var action = reader.RequiredString("action", 16);
        var selectionId = HistorySelectionHandlers.ReadTargetId(reader);
        var assigning = action == Storage.Mutations.RunMutationService.AssignProfileAction;
        if (action == Storage.Mutations.RunMutationService.MoveRegionAction)
        {
            reader.RejectUnknown("action", "runs", "selection_id", "reason", "region", "profile_id",
                "expected_baseline", "baseline_overlap");
            return new BatchMutateRunsCommand(requestId, action, selectionId is null ? BatchRunTargets(reader) : [],
                RequireReason(reader), Migration: ReadRegionMigration(reader), SelectionId: selectionId);
        }
        // A null profile_id is meaningful only for assign_profile.
        if (assigning) reader.RejectUnknown("action", "runs", "selection_id", "reason", "profile_id");
        else reader.RejectUnknown("action", "runs", "selection_id", "reason");
        // "profile_id": null files the runs under no profile, so the field itself has to be there.
        if (assigning && !reader.Has("profile_id"))
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldMissing("profile_id"), "payload.profile_id");
        return new BatchMutateRunsCommand(requestId, action, selectionId is null ? BatchRunTargets(reader) : [],
            RequireReason(reader), reader.IsNull("profile_id") ? null : reader.Long("profile_id", 1),
            SelectionId: selectionId);
    }

    public static (Region Region, long ProfileId) RegionDestination(PayloadReader reader)
    {
        var region = reader.RequiredEnum<Region>("region");
        var profileId = reader.Long("profile_id", 1) ??
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldMissing("profile_id"), "payload.profile_id");
        return (region, profileId);
    }

    private static RunRegionMigration ReadRegionMigration(PayloadReader reader, int maxOverlap = int.MaxValue)
    {
        var (region, profileId) = RegionDestination(reader);
        return new RunRegionMigration(region, profileId, reader.RequiredInt("expected_baseline", 0),
            reader.RequiredInt("baseline_overlap", 0, maxOverlap));
    }

    public static IReadOnlyList<BatchRunTarget> BatchRunTargets(
        PayloadReader reader, int maxCount = Storage.Mutations.HistoryRetentionService.MaxBatchSize)
    {
        var targets = reader.ObjectArray("runs", maxCount).Select(item =>
        {
            item.RejectUnknown("run_id", "expected_revision");
            return new BatchRunTarget(Guid.Parse(item.RequiredUuid("run_id")).ToString("D"), item.RequiredInt("expected_revision", 1));
        }).ToArray();
        Storage.Mutations.HistoryRetentionService.ValidateIds(targets.Select(item => item.RunId).ToArray());
        return targets;
    }

    public static IReadOnlyList<string> RunIds(PayloadReader reader, string field = "run_ids", bool allowEmpty = true)
    {
        if (reader.IsNull(field)) throw CollectorException.BadRequest(CollectorTexts.IpcFieldNotArray(field), field);
        var ids = reader.StringArray(field, Storage.Mutations.HistoryRetentionService.MaxBatchSize, 36);
        Storage.Mutations.HistoryRetentionService.ValidateIds(ids, allowEmpty);
        return ids.Select(id => Guid.Parse(id).ToString("D")).ToArray();
    }

    private static string? HistoryDay(PayloadReader reader, string field)
    {
        if (!reader.Has(field)) return null;
        var text = reader.String(field, 10);
        if (text is null || !DateOnly.TryParseExact(text, "yyyy-MM-dd", System.Globalization.CultureInfo.InvariantCulture,
            System.Globalization.DateTimeStyles.None, out _))
            throw CollectorException.BadRequest(CollectorTexts.IpcFieldNotCalendarDay(field), "filter." + field);
        return text;
    }
}

/// <summary>
/// One <c>ExportDiagnosticsReport</c> request.
/// </summary>
/// <param name="TargetPath">Destination, or null for the generated name under the database folder.</param>
/// <param name="Overwrite">
/// Whether a file the exporter did not name may be replaced. Defaults to false, so a mistyped
/// path is refused; the exporter's own generated name is replaced regardless.
/// </param>
/// <param name="Desktop">The Desktop's description of itself, or null when the request carried none.</param>
public sealed record DiagnosticsReportRequest(
    string? TargetPath, bool Overwrite, Diagnostics.DesktopReportState? Desktop = null);
