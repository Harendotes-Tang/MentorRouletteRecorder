using System.Runtime.ExceptionServices;
using System.Text.Json;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Mutations;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Storage.Mutations;
using MentorRecorder.Collector.Storage;
using Microsoft.Data.Sqlite;

namespace MentorRecorder.Collector.Recovery;

/// <summary>What the startup recovery pass did.</summary>
/// <param name="RecoveredRunIds">Runs processed at restart, preserving their existing human decisions.</param>
/// <param name="ClosedSessionCount">Capture sessions that were still open and got closed.</param>
public sealed record CrashRecoveryReport(
    IReadOnlyList<string> RecoveredRunIds,
    int ClosedSessionCount)
{
    /// <summary>An empty report: nothing needed recovering.</summary>
    public static CrashRecoveryReport Empty { get; } = new(Array.Empty<string>(), 0);

    /// <summary>Number of open runs this pass processed.</summary>
    public int RecoveredCount => RecoveredRunIds.Count;
}

/// <summary>
/// Closes what a previous process left open (docs/state-machine.md section 3.9).
///
/// Any run that is still open (<c>ended_at_utc IS NULL</c>) under a capture session that is
/// not this process's own is closed as <c>INTERRUPTED</c> with <c>LOW</c> confidence and
/// <c>pending_review = 1</c> unless the human revision trail protects those fields, and a
/// <c>PROCESS_RESTART</c> event is appended to its trail. Its stable identity also prevents
/// repeated recovery when a protected human end time remains null.
/// A run that never entered a duty is closed as <c>CANCELLED_BEFORE_ENTRY</c> instead, at the
/// same <c>LOW</c> and pending review: it was a match nobody saw end, and a non-cancelled result
/// with no entry time is a row the correction rules refuse to let the player confirm or annotate
/// (audit 2026-10-03, ODp-3). Rows earlier versions already stored in that shape are put right
/// once, through a system revision like every other automatic change; so are automatic runs an
/// earlier version left looking as if still in flight after a restart had closed them, which go
/// back on the review list (V3-2).
/// A run that already has an end time was finished by the state machine -- including the
/// <c>UNKNOWN</c> + pending review a profile without <c>DUTY_RESULT</c> produces for every
/// duty (section 3.10) -- and is left exactly as it was.
///
/// The one rule that matters here is what this code does <em>not</em> do: it never infers a
/// completion. A run that was in flight when the process died is unfinished; only a human,
/// through <c>CorrectRun</c> with a reason, can turn it into <c>COMPLETED</c>.
/// The <c>PROCESS_RESTART</c> event carries a stable <c>event_key</c>, so restarting twice
/// over the same run cannot append the marker twice.
///
/// Each run is repaired inside a savepoint of its own: a run whose repair fails is left exactly as it
/// was and logged, the others are still repaired, and the next launch tries it again (review 2026-12-14
/// item 7). A player's correction whose audit row cannot be read protects every field of its run.
/// </summary>
public static class CrashRecoveryService
{
    /// <summary>Event type written to the run trail.</summary>
    public const string EventType = "PROCESS_RESTART";

    private const string RunSavepoint = "crash_recovery_run";

    /// <summary>Runs the recovery pass and publishes one live event per recovered run.</summary>
    /// <param name="host">Host whose database and event bus to use.</param>
    /// <param name="logger">Where a run whose repair failed is reported; nothing is logged when null.</param>
    public static CrashRecoveryReport Run(CollectorHost host, RotatingFileLogger? logger = null)
    {
        ArgumentNullException.ThrowIfNull(host);

        var now = UtcTimestamp.Truncate(host.Clock.UtcNow);
        var recovered = new List<MentorRun>();
        var repairedEarlier = new List<MentorRun>();
        var flaggedEarlier = new List<MentorRun>();
        var retimedEarlier = new List<MentorRun>();
        var protection = new ManualRunFieldProtection(host.Database, logger);

        var closedSessions = host.Database.RunInTransaction(tx =>
        {
            var leftInFlight = new List<MentorRun>();
            foreach (var runId in host.Runs.FindOpenRunIdsFromOtherSessions(host.CaptureSessionId, tx))
            {
                RepairOne(tx, runId, logger, () =>
                {
                    if (host.Runs.GetInternal(runId, tx) is not { } run)
                    {
                        return;
                    }

                    if (!host.Events.ExistsByKey(RestartKey(run), tx))
                    {
                        run = CloseOpenRun(host, protection, run, now, tx);
                        recovered.Add(run);
                    }

                    // A protected end time may still be null after recovery. Keep the same
                    // second repair pass without re-reading rows that just failed to load.
                    if (RunMutationRules.ReadsAsInFlight(run))
                    {
                        leftInFlight.Add(run);
                    }
                });
            }

            repairedEarlier.AddRange(RepairNeverEnteredRuns(host, protection, now, tx, logger));
            retimedEarlier.AddRange(RepairEndedBeforeMatchedRuns(host, protection, now, tx, logger));
            flaggedEarlier.AddRange(FlagRunsLeftInFlight(host, leftInFlight, now, tx, logger));
            return host.Sessions.CloseAllOpen(host.CaptureSessionId, now, CaptureEndReason.Unknown, tx);
        });

        foreach (var run in recovered.Concat(repairedEarlier).Concat(retimedEarlier).Concat(flaggedEarlier))
        {
            host.LiveEvents.PublishRun(LiveEventKind.RunUpdated, run);
        }

        if (recovered.Count > 0)
        {
            var pendingCount = recovered.Count(run => run.PendingReview);
            host.LiveEvents.PublishStatsInvalidated(
                $"启动时恢复了 {recovered.Count} 条未完结记录，其中 {pendingCount} 条需要复核。");
        }

        if (repairedEarlier.Count > 0)
        {
            host.LiveEvents.PublishStatsInvalidated(
                $"启动时更正了 {repairedEarlier.Count} 条尚未进入副本的记录，已改记为进本前取消并标记待复核。");
        }

        if (flaggedEarlier.Count > 0)
        {
            host.LiveEvents.PublishStatsInvalidated(
                $"启动时发现 {flaggedEarlier.Count} 条结果未知、没有结束时间的早期记录，已标记为待复核。");
        }

        return new CrashRecoveryReport(recovered.Select(run => run.RunId).ToArray(), closedSessions);
    }

    /// <summary>
    /// Closes one run a previous process left open, unless the player's revisions protect its fields, and marks
    /// it with the restart event so no later pass takes it up again.
    /// </summary>
    /// <param name="host">Host whose database to use.</param>
    /// <param name="protection">Manual field protection, shared with the recovery pass.</param>
    /// <param name="run">The open run, as read in <paramref name="transaction"/>.</param>
    /// <param name="now">Discovery time.</param>
    /// <param name="transaction">Enclosing transaction.</param>
    private static MentorRun CloseOpenRun(
        CollectorHost host,
        ManualRunFieldProtection protection,
        MentorRun run,
        DateTimeOffset now,
        SqliteTransaction transaction)
    {
        var repaired = protection.SettleAfterRestart(run, now, transaction) with { Revision = run.Revision + 1 };

        host.Runs.Update(repaired, run.Revision, transaction);
        host.Revisions.Append(
            new RunRevision
            {
                RevisionId = Guid.NewGuid().ToString("D"),
                RunId = repaired.RunId,
                Revision = repaired.Revision,
                ChangedAtUtc = now,
                ChangeKind = ChangeKind.Correct,
                Actor = RevisionActor.System,

                // A system revision still carries a reason: the audit timeline in the
                // UI must be able to say why a row changed without the user guessing.
                Reason = (repaired.Result, repaired.PendingReview) switch
                {
                    (RunResult.Interrupted, true) => "程序重启时发现未完结记录，已记为中断并标记待复核。",
                    (RunResult.CancelledBeforeEntry, true) =>
                        "程序重启时发现未完结记录，它尚未进入副本，已记为进本前取消并标记待复核。",
                    _ => "程序重启时发现未完结记录，已保留人工决定并处理未保护的结束字段。",
                },
                RequestId = null,
                Changes = Changes(run, repaired),
            },
            transaction);

        AppendRestartEvent(host, repaired, now, transaction);
        return repaired;
    }

    /// <summary>
    /// Puts right the closed automatic runs that never entered a duty yet carry a result other than
    /// <c>CANCELLED_BEFORE_ENTRY</c>: what crash recovery and a profile lost mid-match wrote before
    /// audit 2026-10-03 (ODp-3, OG-5). Skip rows whose entry time was deliberately cleared or whose
    /// outcome was decided by the player. Each repair adds one system revision and no longer matches.
    /// </summary>
    /// <param name="host">Host whose database to use.</param>
    /// <param name="protection">Manual field protection, shared with the recovery pass.</param>
    /// <param name="now">Discovery time.</param>
    /// <param name="transaction">Enclosing transaction.</param>
    /// <param name="logger">Where a run whose repair failed is reported.</param>
    private static List<MentorRun> RepairNeverEnteredRuns(
        CollectorHost host,
        ManualRunFieldProtection protection,
        DateTimeOffset now,
        SqliteTransaction transaction,
        RotatingFileLogger? logger)
    {
        var runIds = FindClosedAutomaticRunsWithoutEntryTime(host, "result IN ($interrupted, $unknown)", transaction,
            ("$interrupted", EnumWire<RunResult>.Format(RunResult.Interrupted)),
            ("$unknown", EnumWire<RunResult>.Format(RunResult.Unknown)));

        var repairedRuns = new List<MentorRun>();
        foreach (var runId in runIds)
        {
            RepairOne(transaction, runId, logger, () =>
            {
                if (host.Runs.GetInternal(runId, transaction) is not { } run)
                {
                    return;
                }

                var repaired = protection.SettleAfterRestart(run, now, transaction) with { Revision = run.Revision + 1 };
                if (repaired.Result != RunResult.CancelledBeforeEntry)
                {
                    return;
                }

                host.Runs.Update(repaired, run.Revision, transaction);
                host.Revisions.Append(
                    new RunRevision
                    {
                        RevisionId = Guid.NewGuid().ToString("D"),
                        RunId = repaired.RunId,
                        Revision = repaired.Revision,
                        ChangedAtUtc = now,
                        ChangeKind = ChangeKind.Correct,
                        Actor = RevisionActor.System,
                        Reason = "这条记录尚未进入副本，早期版本却记为中断或结局未知，因而无法确认或补充说明；" +
                            "现改记为进本前取消并标记待复核。",
                        RequestId = null,
                        Changes = Changes(run, repaired),
                    },
                    transaction);
                repairedRuns.Add(repaired);
            });
        }

        return repairedRuns;
    }

    /// <summary>
    /// Puts right the closed automatic runs that never entered a duty yet end before they were matched:
    /// what crash recovery or a live close before entry wrote under a backwards clock before audit
    /// 2026-11-10 D1-1 clamped such writes. The correction rules refuse every edit of such a row, a plain
    /// confirmation included. The end is moved up to the match time, exactly as a new automatic write is
    /// clamped now, through a system revision; nothing else changes. A row whose end time a human
    /// corrected is left as it is. Once repaired a row no longer matches, so this runs once per row.
    /// </summary>
    /// <param name="host">Host whose database to use.</param>
    /// <param name="protection">Manual field protection, shared with the recovery pass.</param>
    /// <param name="now">Discovery time.</param>
    /// <param name="transaction">Enclosing transaction.</param>
    /// <param name="logger">Where a run whose repair failed is reported.</param>
    private static List<MentorRun> RepairEndedBeforeMatchedRuns(
        CollectorHost host,
        ManualRunFieldProtection protection,
        DateTimeOffset now,
        SqliteTransaction transaction,
        RotatingFileLogger? logger)
    {
        // Both columns hold UtcTimestamp.Format text (fixed width, UTC), so text order is time order.
        var runIds = FindClosedAutomaticRunsWithoutEntryTime(host,
            "matched_at_utc IS NOT NULL AND matched_at_utc > ended_at_utc", transaction);

        var repairedRuns = new List<MentorRun>();
        foreach (var runId in runIds)
        {
            RepairOne(transaction, runId, logger, () =>
            {
                if (host.Runs.GetInternal(runId, transaction) is not { MatchedAtUtc: { } matched } run
                    || run.EndedAtUtc is not { } ended || matched <= ended)
                {
                    return;
                }

                var repaired = protection.Merge(run, run with
                {
                    EndedAtUtc = matched,
                    UpdatedAtUtc = now,
                }, transaction) with { Revision = run.Revision + 1 };

                // Field protection keeps a hand-corrected end time; then this row is not ours to change.
                if (repaired.EndedAtUtc != matched || repaired.Result != run.Result)
                {
                    return;
                }

                host.Runs.Update(repaired, run.Revision, transaction);
                host.Revisions.Append(
                    new RunRevision
                    {
                        RevisionId = Guid.NewGuid().ToString("D"),
                        RunId = repaired.RunId,
                        Revision = repaired.Revision,
                        ChangedAtUtc = now,
                        ChangeKind = ChangeKind.Correct,
                        Actor = RevisionActor.System,
                        Reason = "这条记录尚未进入副本，早期版本在本机时钟回拨时把结束时间记得早于匹配时间，" +
                            "因而无法确认或补充说明；现把结束时间改为匹配时间。",
                        RequestId = null,
                        Changes = Changes(run, repaired),
                    },
                    transaction);
                repairedRuns.Add(repaired);
            });
        }

        return repairedRuns;
    }

    /// <summary>
    /// Closed automatic runs without an entry timestamp that meet <paramref name="condition"/>, oldest first.
    /// An absent timestamp alone does not establish that the player never entered the duty.
    /// </summary>
    /// <param name="host">Host whose database to use.</param>
    /// <param name="condition">Further SQL condition on <c>mentor_runs</c>; values go in <paramref name="parameters"/>.</param>
    /// <param name="transaction">Enclosing transaction.</param>
    /// <param name="parameters">Named values the condition uses.</param>
    private static List<string> FindClosedAutomaticRunsWithoutEntryTime(
        CollectorHost host,
        string condition,
        SqliteTransaction transaction,
        params (string Name, string Value)[] parameters)
    {
        var runIds = new List<string>();
        using var command = host.Database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText =
            "SELECT run_id FROM mentor_runs " +
            "WHERE soft_deleted = 0 AND capture_session_id IS NOT NULL " +
            "AND entered_at_utc IS NULL AND ended_at_utc IS NOT NULL " +
            "AND " + condition + " AND NOT " +
            RunFilterSql.ImportedHistoryPredicate + " ORDER BY created_at_utc ASC;";
        foreach (var (name, value) in parameters)
        {
            command.Parameters.AddWithValue(name, value);
        }

        using var reader = command.ExecuteReader();
        while (reader.Read())
        {
            runIds.Add(reader.GetString(0));
        }

        return runIds;
    }

    /// <summary>
    /// Puts back on the review list the automatic runs an earlier version left looking as if still in flight
    /// after a restart had already closed them: UNKNOWN, no end time, not pending review, with a restart marker
    /// (audit 2026-10-03, V3-2). 1.5.0 let the player undo the recovery revision, or correct the run, into that
    /// shape. Every statistic and the review list leave such a run out, and the recovery pass skips it because
    /// its marker exists, so nothing would ever bring it back. Only the review flag is set, through a system
    /// revision; the result, the times and every other field stay as they are, for the player to settle. The
    /// flag is set even where the player's own revision cleared it - the field protection would otherwise keep
    /// every such row exactly as lost as it is - and a deleted row is left alone. Once flagged a run no longer
    /// matches, so this runs once per run.
    /// </summary>
    /// <param name="host">Host whose database to use.</param>
    /// <param name="runs">Open, restart-marked runs still outside the review list.</param>
    /// <param name="now">Discovery time.</param>
    /// <param name="transaction">Enclosing transaction.</param>
    /// <param name="logger">Where a run whose repair failed is reported.</param>
    private static List<MentorRun> FlagRunsLeftInFlight(
        CollectorHost host,
        IReadOnlyList<MentorRun> runs,
        DateTimeOffset now,
        SqliteTransaction transaction,
        RotatingFileLogger? logger)
    {
        var flagged = new List<MentorRun>();
        foreach (var run in runs)
        {
            RepairOne(transaction, run.RunId, logger, () =>
            {
                var repaired = run with
                {
                    PendingReview = true,
                    UpdatedAtUtc = now,
                    Revision = run.Revision + 1,
                };
                host.Runs.Update(repaired, run.Revision, transaction);
                host.Revisions.Append(
                    new RunRevision
                    {
                        RevisionId = Guid.NewGuid().ToString("D"),
                        RunId = repaired.RunId,
                        Revision = repaired.Revision,
                        ChangedAtUtc = now,
                        ChangeKind = ChangeKind.Correct,
                        Actor = RevisionActor.System,
                        Reason = "这条记录结果未知、没有结束时间，早期版本因此把它当作仍在进行：既不计入统计，" +
                            "也不出现在待复核中，以后也不会再被收尾。现标记为待复核，其他内容保持不变，请补上实际结果或结束时间。",
                        RequestId = null,
                        Changes = Changes(run, repaired),
                    },
                    transaction);
                flagged.Add(repaired);
            });
        }

        return flagged;
    }

    /// <summary>
    /// Repairs one run inside a savepoint of the enclosing transaction. A run whose repair fails is put back as it
    /// was and logged, and the pass goes on with the next run; the next launch tries it again. A failure the
    /// savepoint cannot contain, such as one of the transaction itself, still fails the pass.
    /// </summary>
    /// <param name="transaction">Enclosing transaction.</param>
    /// <param name="runId">The run being repaired, for the log.</param>
    /// <param name="logger">Where a failed repair is reported.</param>
    /// <param name="repair">Reads, writes and records one run.</param>
    internal static void RepairOne(SqliteTransaction transaction, string runId, RotatingFileLogger? logger, Action repair)
    {
        transaction.Save(RunSavepoint);
        try
        {
            repair();
        }
        catch (Exception ex) when (ex is CollectorException or RunRuleViolationException or SqliteException
            or JsonException or FormatException or ArgumentException or InvalidOperationException)
        {
            logger?.WriteError("storage", "crash_recovery_run_failed", ex, "run_id=" + runId);
            try
            {
                transaction.Rollback(RunSavepoint);
            }
            catch (Exception rollback) when (rollback is SqliteException or InvalidOperationException)
            {
                // SQLite has rolled the whole transaction back itself (SQLITE_FULL, an I/O error): the pass cannot go
                // on. What it reports is why the run failed, not that the savepoint was gone.
                logger?.WriteError("storage", "crash_recovery_rollback_failed", rollback, "run_id=" + runId);
                ExceptionDispatchInfo.Capture(ex).Throw();
            }
        }

        transaction.Release(RunSavepoint);
    }

    private static void AppendRestartEvent(
        CollectorHost host,
        MentorRun run,
        DateTimeOffset now,
        SqliteTransaction transaction)
    {
        host.Events.Append(
            new RunEvent
            {
                EventId = Guid.NewGuid().ToString("D"),
                RunId = run.RunId,
                Sequence = host.Events.NextSequence(run.RunId, transaction),
                OccurredAtUtc = now,
                MonotonicOffsetMs = 0,
                EventType = EventType,
                FromState = null,
                // INTERRUPTED_PENDING_REVIEW stores as INTERRUPTED; a run that never entered was cancelled.
                ToState = run.PendingReview && run.Result != RunResult.CancelledBeforeEntry
                    ? RunState.InterruptedPendingReview
                    : RunStateProjection.TerminalFromResult(run.Result),
                Confidence = run.DetectionConfidence,
                EventKey = RestartKey(run),
                DetailJson = null,
            },
            transaction);
    }

    private static string RestartKey(MentorRun run) => new EventKey(
        run.CaptureSessionId ?? run.RunId, PacketDirection.None, EventType, 0, null,
        "restart:" + run.RunId).ToCanonicalString();

    private static IReadOnlyList<RunFieldChange> Changes(MentorRun before, MentorRun after)
    {
        var changes = RunMutationRules.Diff(before, after).ToList();
        if (before.DetectionConfidence != after.DetectionConfidence)
        {
            changes.Add(new RunFieldChange("detection_confidence",
                EnumWire<DetectionConfidence>.Format(before.DetectionConfidence),
                EnumWire<DetectionConfidence>.Format(after.DetectionConfidence)));
        }

        return changes;
    }
}
