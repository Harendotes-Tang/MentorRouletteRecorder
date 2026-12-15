using System.Text.Json;
using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Mutations;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.Storage.Mutations;

/// <summary>
/// 在自动写入的同一事务内读取人工修订，仅保留人实际更正过的字段。
/// 不建立第二份持久化标记，也不把系统恢复、创建记录或来源标记当成人工决定。
/// </summary>
/// <param name="database">The database whose revisions are read in the caller's transaction.</param>
/// <param name="logger">
/// Where an unreadable correction is reported; <see cref="SqliteDatabase.DiagnosticLog"/> when null, so the live
/// pipeline reports it too.
/// </param>
internal sealed class ManualRunFieldProtection(SqliteDatabase database, RotatingFileLogger? logger = null)
{
    private readonly HashSet<string> _reportedUnreadable = new(StringComparer.Ordinal);

    /// <summary>
    /// 合并当前人工值与自动建议。调用者持有数据库事务；返回新行，不自行写库或追加修订。
    /// 人工标识所关联的显示字段一起保留，其他字段可继续由抓包补齐。
    /// </summary>
    /// <param name="current">事务中读取的当前行。</param>
    /// <param name="proposed">该次自动观察建议写入的行。</param>
    /// <param name="transaction">串行保护人工修订读取与自动写入的事务。</param>
    public MentorRun Merge(MentorRun current, MentorRun proposed, SqliteTransaction transaction) =>
        Merge(current, proposed, ReadFields(current.RunId, transaction));

    /// <summary>重启收尾及旧数据修复共用同一轮修订重放。人工清空时间不抹去已经进本的事实。</summary>
    internal MentorRun SettleAfterRestart(MentorRun current, DateTimeOffset now, SqliteTransaction transaction)
    {
        var fields = ReadFields(current.RunId, transaction);
        var entered = current.EnteredAtUtc is not null || fields?.Contains(RunFields.EnteredAtUtc) == true;
        return Merge(current, current with
        {
            Result = entered ? RunResult.Interrupted : RunResult.CancelledBeforeEntry,
            DetectionConfidence = DetectionConfidence.Low,
            PendingReview = true,
            EndedAtUtc = current.EndedAtUtc ?? now,
            UpdatedAtUtc = now,
        }, fields);
    }

    /// <param name="fields">人工决定的字段；为 null 表示有人工修订无法读取，按全部可审计字段受保护处理。</param>
    private static MentorRun Merge(MentorRun current, MentorRun proposed, HashSet<string>? fields)
    {
        // 读不出的人工修订可能决定过任何可审计字段：这些字段与可信度一律保留当前值，
        // 人无法更正的自动字段照常写入（评审 2026-12-14 第 7 项）。
        if (fields is null)
        {
            var kept = proposed with { Region = current.Region, DetectionConfidence = current.DetectionConfidence };
            foreach (var change in RunMutationRules.Diff(kept, current))
            {
                kept = RunFieldWriter.Apply(kept, change.Field, change.NewValue);
            }

            return kept;
        }

        foreach (var change in RunMutationRules.Diff(proposed, current))
        {
            if (fields.Contains(change.Field))
            {
                proposed = RunFieldWriter.Apply(proposed, change.Field, change.NewValue);
            }
        }

        if (fields.Contains(RunFields.JobId))
        {
            proposed = proposed with { JobId = current.JobId, JobName = current.JobName, Role = current.Role };
        }

        if (fields.Contains(RunFields.ContentId))
        {
            proposed = proposed with
            {
                ContentId = current.ContentId,
                TerritoryId = current.TerritoryId,
                DutyName = current.DutyName,
                DutyCategory = current.DutyCategory,
                DutySource = current.DutySource,
            };
        }

        // 明确结果或待复核确认才表示结果决定；改备注不授予此保护。
        var protectsResult = fields.Contains(RunFields.Result) || fields.Contains(RunFields.PendingReview);
        if (protectsResult)
        {
            proposed = proposed with
            {
                Result = current.Result,
                DetectionConfidence = current.DetectionConfidence,
                PendingReview = current.PendingReview,
            };
        }

        proposed = ReconcileTimeline(current, proposed, fields, protectsResult);
        return current.SoftDeleted ? proposed with { PendingReview = false } : proposed;
    }

    /// <summary>
    /// 将自动观测的越界时间贴到相邻端点，保留单调时长。冲突涉及人工端点时保留已存时间；
    /// 完成结果缺少端点时，保留已确认的结果及其时间，否则标为未知并待复核。
    /// </summary>
    /// <param name="current">事务中读取的当前行。</param>
    /// <param name="proposed">已按人工保护合并过的候选行。</param>
    /// <param name="fields">人实际决定过、且尚未撤回的字段集合。</param>
    /// <param name="protectsResult">用户已明确设置结果或待复核状态。</param>
    private static MentorRun ReconcileTimeline(
        MentorRun current, MentorRun proposed, HashSet<string> fields, bool protectsResult)
    {
        var (matched, entered, ended) = (proposed.MatchedAtUtc, proposed.EnteredAtUtc, proposed.EndedAtUtc);
        var manualMatch = fields.Contains(RunFields.MatchedAtUtc);
        var manualEntry = fields.Contains(RunFields.EnteredAtUtc);
        var manualEnd = fields.Contains(RunFields.EndedAtUtc);
        var matchAfterEntry = matched > entered;
        var earliestEnd = entered ?? matched;
        var endBeforeStart = ended < earliestEnd;
        var manualStart = entered is null ? manualMatch : manualEntry;
        var incomplete = proposed.Result == RunResult.Completed && (entered is null || ended is null);

        if ((matchAfterEntry && (manualMatch || manualEntry)) ||
            (endBeforeStart && (manualStart || manualEnd)) ||
            (incomplete && (protectsResult || (manualEntry && entered is null) || (manualEnd && ended is null))))
        {
            var restored = proposed with
            {
                MatchedAtUtc = current.MatchedAtUtc,
                EnteredAtUtc = current.EnteredAtUtc,
                EndedAtUtc = current.EndedAtUtc,
                DurationMs = current.DurationMs,
            };
            return protectsResult ? restored : MarkForReview(restored);
        }

        // 自动端点的墙钟回拨不影响单调时钟给出的时长（评审 H-8）。
        if (matchAfterEntry || endBeforeStart)
        {
            proposed = proposed with
            {
                MatchedAtUtc = matchAfterEntry ? entered : matched,
                EndedAtUtc = endBeforeStart ? earliestEnd : ended,
            };
        }

        // 人工改过时长相关端点，需按最终端点推导；明确填写的时长优先。
        if ((manualEntry || manualEnd) && !fields.Contains(RunFields.DurationMs))
        {
            proposed = proposed with { DurationMs = RunMutationRules.DeriveDuration(proposed) };
        }
        return incomplete ? MarkForReview(proposed) : proposed;
    }

    private static MentorRun MarkForReview(MentorRun run) => run with
    {
        Result = RunResult.Unknown,
        DetectionConfidence = DetectionConfidence.Low,
        PendingReview = true,
    };

    /// <summary>
    /// 人实际决定过、且尚未撤回的字段集合。
    ///
    /// 按修订顺序重放人工更正：字段被改成别的值即受保护，被改回“此人动手之前的值”（撤销的
    /// 典型形态）则解除保护，否则撤销会永久冻结该字段的自动补齐（评审 L-19）。
    ///
    /// 参照物是本轮保护开始时 USER/CORRECT 修订的 OldValue，而非创建初值或历史第一轮旧值。
    /// 解除保护后自动补齐可能已改变字段；下次更正必须以当时的值开始新一轮保护。
    ///
    /// 任何一条人工更正读不出时返回 null：无法证明哪些字段未被人决定，全部按受保护处理。
    /// 与 <c>FindReviewConfirmed</c>、<c>CorrectedFlagMaintenance</c> 一样取保守结论，不让一条坏修订阻断启动。
    /// </summary>
    /// <param name="runId">记录标识。</param>
    /// <param name="transaction">串行保护读取与写入的事务。</param>
    private HashSet<string>? ReadFields(string runId, SqliteTransaction transaction)
    {
        var baseline = new Dictionary<string, object?>(StringComparer.Ordinal);
        var fields = new HashSet<string>(StringComparer.Ordinal);
        if (ReadChangeSets(runId, "actor = 'USER' AND change_kind = 'CORRECT'", transaction) is not { } changeSets)
        {
            ReportUnreadable(runId);
            return null;
        }

        foreach (var changes in changeSets)
        {
            foreach (var change in changes)
            {
                if (!fields.Contains(change.Field))
                {
                    baseline[change.Field] = change.OldValue;
                }

                if (Equals(baseline[change.Field], change.NewValue))
                {
                    fields.Remove(change.Field);
                }
                else
                {
                    fields.Add(change.Field);
                }
            }
        }

        return fields;
    }

    /// <summary>每条记录只记一次：实时管线对同一记录的每个事件都会读修订。</summary>
    private void ReportUnreadable(string runId)
    {
        lock (_reportedUnreadable)
        {
            if (!_reportedUnreadable.Add(runId))
            {
                return;
            }
        }

        (logger ?? database.DiagnosticLog?.Invoke())?.Write(LogLevel.Warn, "storage", "manual_field_audit_unreadable",
            new Dictionary<string, object?> { ["run_id"] = runId });
    }

    /// <summary>按修订顺序返回匹配修订的变更列表；任何一条读不出时返回 null。</summary>
    private List<IReadOnlyList<RunFieldChange>>? ReadChangeSets(
        string runId, string predicate, SqliteTransaction transaction)
    {
        using var command = database.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = "SELECT changes_json FROM run_revisions " +
            "WHERE run_id = $run_id AND " + predicate + " ORDER BY revision;";
        command.Parameters.AddWithValue("$run_id", runId);
        using var reader = command.ExecuteReader();
        var sets = new List<IReadOnlyList<RunFieldChange>>();
        while (reader.Read())
        {
            try
            {
                sets.Add(RunRevisionRepository.DeserializeChanges(reader.GetString(0)));
            }
            catch (Exception ex) when (ex is JsonException or ArgumentException or InvalidOperationException)
            {
                return null;
            }
        }

        return sets;
    }
}
