#include "HistoryController.h"
#include "CollectorText.h"
#include "IBackend.h"
#include "DutyCatalog.h"
#include "Formatters.h"
#include "DisplayTimeZone.h"
#include "RunFormValidator.h"
#include "RunStatistics.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTimeZone>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <optional>
#include <utility>

namespace {
constexpr int kMaxRetentionDays = 36500;

/// Keep only fields accepted by both creation and correction contracts; the
/// edit form also carries catalogue-only display fields that cannot be sent.
QJsonObject contractRunFields(const QJsonObject &fields)
{
    static const char *kAllowed[] = {
        "content_id", "duty_name",      "duty_category",       "job_id",
        "matched_at_utc", "entered_at_utc", "ended_at_utc",     "duration_ms",
        "result",     "contributes_to_goal", "note",           "pending_review",
        "joined_in_progress",
    };

    QJsonObject out;
    for (const char *name : kAllowed) {
        const QString key = QString::fromLatin1(name);
        if (fields.contains(key))
            out.insert(key, fields.value(key));
    }
    return out;
}

/// The 显示时区 day \a key of \a filter names: "" unless the bound is exactly the
/// start (or, with \a endOfDay, the end) of a day in the zone in force, as the
/// history page's date fields send it (Formatters::dayBoundaryUtc).
QString boundDay(const QJsonObject &filter, const QString &key, bool endOfDay)
{
    const QString bound = filter.value(key).toString();
    const QDateTime at = QDateTime::fromString(bound, Qt::ISODateWithMs);
    if (!at.isValid())
        return {};
    const QString day = mr::DisplayTimeZone::dateOf(at).toString(QStringLiteral("yyyy-MM-dd"));
    return mr::Formatters::dayBoundaryUtc(day, endOfDay) == bound ? day : QString();
}

/// \a filter with the bounds of \a days recomputed in the zone in force; a
/// bound that named no whole day is left as it is.
QJsonObject withDayBounds(QJsonObject filter, const QString &fromDay, const QString &toDay)
{
    const auto put = [&filter](const QString &key, const QString &day, bool endOfDay) {
        const QString bound = day.isEmpty() ? QString() : mr::Formatters::dayBoundaryUtc(day, endOfDay);
        if (!bound.isEmpty())
            filter.insert(key, bound);
    };
    put(QStringLiteral("from_utc"), fromDay, false);
    put(QStringLiteral("to_utc"), toDay, true);
    return filter;
}

/// True when a failed request was sent and then lost (a timeout, a closed pipe): the
/// Collector may have applied it all the same. A refusal or a request that never left is not.
bool outcomeUncertain(const mr::BackendReply *reply, bool ok, const QString &code)
{
    if (ok || (reply && reply->neverSent()))
        return false;
    return (reply && reply->transportFailed()) || code == QLatin1String("ERR_PIPE_CLOSED")
        || code == QLatin1String("ERR_TIMEOUT") || code == QLatin1String("ERR_DISCONNECTED");
}

/// \a run as undoing a revision with \a changes would leave it: every changed field back at its
/// old value, as RunMutationService.UndoRevision restores it (manually_corrected is kept there).
QJsonObject undoneRun(QJsonObject run, const QVariantList &changes)
{
    for (const QVariant &value : changes) {
        const QVariantMap change = value.toMap();
        const QString field = change.value(QStringLiteral("field")).toString();
        if (!field.isEmpty() && field != QLatin1String("manually_corrected"))
            run.insert(field, QJsonValue::fromVariant(change.value(QStringLiteral("old_value"))));
    }
    return run;
}

bool hasEntryTime(const QJsonObject &run)
{
    const QJsonValue entered = run.value(QStringLiteral("entered_at_utc"));
    return entered.isString() && !entered.toString().isEmpty();
}

/// RunMutationService.RestoresAnAttemptWithoutEntry: \a restored has no entry time and an
/// outcome that counts it as an attempt, which the revision undone had taken away.
bool restoresAnAttemptWithoutEntry(const QJsonObject &before, const QJsonObject &restored)
{
    const QString result = restored.value(QStringLiteral("result")).toString();
    return !hasEntryTime(restored) && result != QLatin1String("UNKNOWN")
           && result != QLatin1String("CANCELLED_BEFORE_ENTRY")
           && (result != before.value(QStringLiteral("result")).toString() || hasEntryTime(before));
}

/// A reason the Collector accepts for a batch: 1 to 500 characters once trimmed
/// (MutationText.MaxReasonLength).
bool usableReason(const QString &reason)
{
    const qsizetype length = reason.trimmed().size();
    return length > 0 && length <= mr::RunFormValidator::kMaxReasonLength;
}
} // namespace

namespace mr {

HistoryController::HistoryController(IBackend *backend, QObject *parent)
    : QObject(parent)
    , m_backend(backend)
    , m_runs(new RunListModel(this))
    , m_filterFacets(new HistoryFilterFacets(backend, this))
{
    // 日期列仍按 actual/source 投影排序，筛选按用户选择的匹配时间口径查询。
    // sortBy() on the current field reverses it; the model already defaults to
    // history_date newest first (review K1-8), so only another field is changed.
    if (m_runs->sortField() != QLatin1String("history_date"))
        m_runs->sortBy(QStringLiteral("history_date"));
    m_historyFilter.insert(QStringLiteral("date_field"), QStringLiteral("matched_at_utc"));
    m_runs->setFilter(m_historyFilter.toVariantMap());
    m_filterFacets->setFilter(m_historyFilter);
    m_runs->setBackend(backend);
    // The existing model borrows a raw backend pointer. Keep that borrow within
    // this workflow's backend lifetime, including independently owned models.
    connect(backend, &QObject::destroyed, this, [this] {
        invalidateRetentionSettings();
        m_runs->setBackend(nullptr);
        cancelCheckAll();
    });
    connect(m_runs, &QAbstractItemModel::modelReset, this, &HistoryController::checkedRunsChanged);
    connect(m_runs, &QAbstractItemModel::modelReset, m_filterFacets, &HistoryFilterFacets::refresh);
    connect(m_runs, &RunListModel::loadingChanged, this, &HistoryController::checkedRunsChanged);
    connect(m_runs, &RunListModel::reloadStarted, m_filterFacets, &HistoryFilterFacets::refresh);
    connect(DisplayTimeZone::notifier(), &DisplayTimeZone::changed, this, &HistoryController::rebaseFilterDays);
    connect(backend, &IBackend::connectionChanged, this, [this] {
        invalidateResultRequests();
        invalidateRetentionSettings();
        cancelCheckAll();
        if (m_regionPreviewLoading)
            clearRegionMigrationPreview();
        if (m_backend && m_backend->isConnected()) {
            refreshRetentionSettings();
            // The open record's chain was not read before the pipe dropped (audit 2026-12-06, I2-2).
            if (!m_selectedRun.isEmpty() && m_revisionsState != QLatin1String("ready"))
                loadRevisionsForSelection();
        }
    });
    onLanguageChanged(this, [this] {
        Q_EMIT runEventsChanged();
        Q_EMIT batchChanged();
        Q_EMIT regionMigrationChanged();
        Q_EMIT retentionChanged();
    });
}

void HistoryController::invalidateResultRequests()
{
    ++m_resultRequestContextGeneration;
}

void HistoryController::invalidateDatabaseScope()
{
    invalidateResultRequests();
    invalidateRetentionSettings();
    refreshRetentionSettings();
    m_unansweredCorrection = {};
    m_unansweredBatch = {};
    clearSelection();
    discardCheckedRuns();
    clearRegionMigrationPreview();
    // Profile numbers can refer to someone else in the new database. A pending
    // change belonged to the discarded selection, even if it named no profile.
    m_historyFilter.remove(QStringLiteral("profile_id"));
    m_historyFilter.remove(QStringLiteral("profile_unassigned"));
    m_filterFacets->setFilter(m_historyFilter);
    if (m_filterConfirmationPending)
        confirmHistoryFilterChange(false);
    else
        Q_EMIT historyFilterChanged();
    m_runs->reloadForNewDatabase(m_historyFilter);
}

void HistoryController::adoptRunRevisionFromEvent(const QJsonObject &run)
{
    const QString runId = run.value(QStringLiteral("run_id")).toString();
    if (runId.isEmpty() || !run.contains(QStringLiteral("revision")))
        return;
    const int revision = run.value(QStringLiteral("revision")).toInt();
    if (revision <= 0)
        return;

    bool revisionAdvanced = false;
    const auto merge = [&run, &runId, revision, &revisionAdvanced](QJsonObject &current) {
        if (current.value(QStringLiteral("run_id")).toString() != runId
            || current.value(QStringLiteral("revision")).toInt() > revision)
            return false;
        QJsonObject next = current;
        for (auto field = run.begin(); field != run.end(); ++field)
            next.insert(field.key(), field.value());
        if (next == current)
            return false;
        revisionAdvanced |= current.value(QStringLiteral("revision")).toInt() < revision;
        current = std::move(next);
        return true;
    };
    bool changed = false;
    if (merge(m_selectedRun)) {
        Q_EMIT selectionChanged();
        changed = true;
        // A newer revision of the open record has a longer chain: re-read it, or
        // 修正历史 stops at the old row and 撤销 is withheld (review S2-6).
        if (revisionAdvanced)
            loadRevisionsForSelection();
    }
    if (changed && revisionAdvanced)
        Q_EMIT runRevisionChanged(runId, revision);
}

QVariantMap HistoryController::selectedRun() const
{
    // duty_level / duty_expansion are not fields $defs/Run can carry, so they
    // are joined in from the bundled catalogue for display only.
    return DutyCatalog::shared()->enrich(m_selectedRun.toVariantMap());
}

bool HistoryController::selectedRunCanUndo() const
{
    if (m_selectedRun.isEmpty() || m_selectedRunRevisions.isEmpty())
        return false;
    int newest = 0;
    QVariantMap latest;
    for (const QVariant &value : m_selectedRunRevisions) {
        const QVariantMap revision = value.toMap();
        if (revision.value(QStringLiteral("revision")).toInt() > newest) {
            newest = revision.value(QStringLiteral("revision")).toInt();
            latest = revision;
        }
    }
    // RunMutationService.UndoRevision refuses each of the following (ERR_UNDO_NOT_ALLOWED);
    // offering the button for them would be a lie (review 2026-12-16, 4.2).
    const QVariantList changes = latest.value(QStringLiteral("changes")).toList();
    const auto touches = [&changes](QLatin1StringView field) {
        return std::ranges::any_of(changes, [field](const QVariant &change) {
            return change.toMap().value(QStringLiteral("field")).toString() == field;
        });
    };
    if (touches(QLatin1StringView("region")))
        return false;
    // An older duty revision kept no duty identity to put back.
    if (touches(QLatin1StringView("content_id")) && !touches(QLatin1StringView("duty_identity")))
        return false;
    if (latest.value(QStringLiteral("actor")).toString() == QLatin1String("SYSTEM")) {
        if (latest.value(QStringLiteral("reason")).toString()
            // The Collector's own reason, stored in its source text; marked so the
            // revision list can show it translated (qsTranslate "SystemReason").
            == QStringLiteral(QT_TRANSLATE_NOOP("SystemReason",
                                                "依据导入来源审计维护历史身份；缺游戏时间保留待补充，不作为采集结果待复核。")))
            return false;
        if (touches(QLatin1StringView("source")))
            return false; // 导入来源维护不能通过普通撤销还原成自动采集身份。
        // The system revisions that settled an unfinished run (crash recovery) or turned a run
        // that never entered its duty into 进本前取消 cannot be taken back into that shape.
        const QJsonObject restored = undoneRun(m_selectedRun, changes);
        if (readsAsInFlight(restored) || restoresAnAttemptWithoutEntry(m_selectedRun, restored))
            return false;
    }
    // Revision 1 is the creation record; the Collector refuses to undo it
    // (ERR_UNDO_NOT_ALLOWED) and offering the button would be a lie.
    if (newest <= 1)
        return false;
    return newest == m_selectedRun.value(QStringLiteral("revision")).toInt();
}

void HistoryController::selectRun(const QVariantMap &run)
{
    const QJsonObject next = QJsonObject::fromVariantMap(run);
    if (next.value(QStringLiteral("run_id")) == m_selectedRun.value(QStringLiteral("run_id"))) {
        clearSelection();
        return;
    }
    m_selectedRun = next;
    resetSelectedDetails(/*clearErrorMessage=*/true);
    loadRevisionsForSelection();
}

void HistoryController::clearSelection()
{
    if (m_selectedRun.isEmpty())
        return;
    m_selectedRun = QJsonObject();
    resetSelectedDetails(/*clearErrorMessage=*/true);
}

void HistoryController::resetSelectedDetails(bool clearErrorMessage)
{
    ++m_selectionGeneration;
    m_selectedRunRevisions.clear();
    m_selectedRunEvents.clear();
    m_runEventsState = QStringLiteral("idle");
    if (clearErrorMessage)
        m_runEventsMessage.clear();
    m_runEventsRunId.clear();
    // The callers read the chain of a newly selected record at once.
    m_revisionsState = m_selectedRun.isEmpty() ? QStringLiteral("idle") : QStringLiteral("loading");
    Q_EMIT selectionChanged();
    Q_EMIT runEventsChanged();
}

void HistoryController::setRevisionsState(const QString &state)
{
    if (state == m_revisionsState)
        return;
    m_revisionsState = state;
    Q_EMIT selectionChanged();
}

void HistoryController::loadRevisionsForSelection(int attempt)
{
    if (!m_backend || m_selectedRun.isEmpty())
        return;
    const QString runId = m_selectedRun.value(QStringLiteral("run_id")).toString();
    const quint64 generation = ++m_revisionLoadGeneration;
    setRevisionsState(QStringLiteral("loading"));
    loadRevisionPage(runId, generation, 1, {}, attempt);
}

void HistoryController::loadRevisionPage(const QString &runId, quint64 generation, int page,
                                         QVariantList collected, int attempt)
{
    if (!m_backend)
        return;
    // The chain is paged oldest-first, 50 rows unless asked otherwise. Every page
    // is read, so the newest revision - the one 撤销 acts on - is always in the
    // list however long the chain grew (review OI-5).
    BackendReply *reply = m_backend->getRunRevisions(runId, page, kRevisionPageSize);
    const QPointer<BackendReply> guard(reply);
    reply->whenDone(
        this, [this, runId, generation, page, attempt, guard, collected = std::move(collected)](
                  bool ok, const QVariantMap &payload, const QString &code, const QString &) mutable {
            if (generation != m_revisionLoadGeneration
                || m_selectedRun.value(QStringLiteral("run_id")).toString() != runId)
                return;
            if (!ok) {
                // A failed read is not an empty chain: 「尚无修改记录」 and a withheld 撤销 would be
                // false. A read that was put off (ERR_DB_BUSY behind a purge or a backup), lost or
                // never sent is asked again while connected; a reconnect asks again after that,
                // and a refusal stands (audit 2026-12-06, I2-2).
                const bool putOff = BackendReply::wasPutOff(guard, code);
                if (putOff && attempt + 1 < kRevisionReadAttempts && m_backend && m_backend->isConnected()) {
                    QTimer::singleShot(kRevisionRetryMs, this, [this, runId, generation, attempt] {
                        if (generation == m_revisionLoadGeneration
                            && m_selectedRun.value(QStringLiteral("run_id")).toString() == runId)
                            loadRevisionsForSelection(attempt + 1);
                    });
                    return;
                }
                setRevisionsState(QStringLiteral("error"));
                return;
            }
            const QVariantList items = payload.value(QStringLiteral("items")).toList();
            collected.append(items);
            const int total = payload.value(QStringLiteral("page_info")).toMap()
                                  .value(QStringLiteral("total"), static_cast<int>(collected.size())).toInt();
            if (!items.isEmpty() && collected.size() < total && page < kMaxRevisionPages) {
                loadRevisionPage(runId, generation, page + 1, std::move(collected), attempt);
                return;
            }
            m_selectedRunRevisions = collected;
            m_revisionsState = QStringLiteral("ready");
            Q_EMIT selectionChanged();
        });
}

void HistoryController::refreshRunEvents()
{
    if (!m_backend || m_selectedRun.isEmpty())
        return;
    const QString runId = m_selectedRun.value(QStringLiteral("run_id")).toString();
    if (runId.isEmpty())
        return;
    // Already loaded (or loading) for this very run: the tab can be reopened
    // without re-asking the Collector.
    if (m_runEventsRunId == runId
        && (m_runEventsState == QLatin1String("loading")
            || m_runEventsState == QLatin1String("ready"))) {
        return;
    }

    m_runEventsRunId = runId;
    m_runEventsState = QStringLiteral("loading");
    m_runEventsMessage.clear();
    m_selectedRunEvents.clear();
    const quint64 selectionGeneration = m_selectionGeneration;
    Q_EMIT runEventsChanged();

    BackendReply *eventsReply = m_backend->getRunEvents(runId);
    const QPointer<BackendReply> eventsGuard(eventsReply);
    eventsReply->whenDone(
        this, [this, runId, selectionGeneration, eventsGuard](bool ok, const QVariantMap &payload, const QString &code,
                                         const QString &message) {
            if (m_runEventsRunId != runId || selectionGeneration != m_selectionGeneration)
                return;
            if (!ok) {
                m_selectedRunEvents.clear();
                if (BackendReply::isUnknownMessage(eventsGuard)) {
                    m_runEventsState = QStringLiteral("unsupported");
                    // No machine code: ordinary users never see one, and this
                    // controller does not know whether the maintainer tools are open.
                    m_runEventsMessage = [] {
                        return QCoreApplication::translate("mr::AppController", "当前后台服务不支持查看事件摘要。");
                    };
                } else {
                    m_runEventsState = QStringLiteral("error");
                    m_runEventsMessage = [code, refusal = collector_text::replyErrorText(eventsGuard, message)] {
                        return refusal.isEmpty()
                                   ? QCoreApplication::translate("mr::AppController", "读取事件摘要失败：%1").arg(code)
                                   : refusal.text();
                    };
                }
                Q_EMIT runEventsChanged();
                return;
            }
            m_selectedRunEvents = payload.value(QStringLiteral("events")).toList();
            m_runEventsState = QStringLiteral("ready");
            m_runEventsMessage.clear();
            Q_EMIT runEventsChanged();
        });
}

void HistoryController::setHistoryFilter(const QVariantMap &filter)
{
    QJsonObject next = QJsonObject::fromVariantMap(filter);
    next.insert(QStringLiteral("date_field"), QStringLiteral("matched_at_utc"));
    next.remove(QStringLiteral("history_from_day"));
    next.remove(QStringLiteral("history_to_day"));
    if (next == m_historyFilter)
        return;
    if (m_batchRunning) {
        Q_EMIT toastRequested(tr("批量操作尚未完成，请稍后调整筛选。"));
        Q_EMIT historyFilterChanged();
        return;
    }
    if (!m_checkedRuns.isEmpty()) {
        m_proposedFilter = next;
        m_proposedFromDay = boundDay(next, QStringLiteral("from_utc"), false);
        m_proposedToDay = boundDay(next, QStringLiteral("to_utc"), true);
        m_filterConfirmationPending = true;
        Q_EMIT filterConfirmationChanged();
        return;
    }
    applyHistoryFilter(next);
}

void HistoryController::applyHistoryFilter(const QJsonObject &next)
{
    cancelCheckAll();
    m_historyFilter = next;
    m_filterFromDay = boundDay(next, QStringLiteral("from_utc"), false);
    m_filterToDay = boundDay(next, QStringLiteral("to_utc"), true);
    m_filterFacets->setFilter(next);
    m_runs->setFilter(next.toVariantMap());
    Q_EMIT historyFilterChanged();
}

void HistoryController::rebaseFilterDays()
{
    // The same calendar days, named in the new 显示时区: not a filter the player
    // changed, so neither the selection confirmation nor the batch guard applies.
    // The checked records stay checked; the list is read again with the new bounds
    // (audit 2026-11-26, K3-2 / I2-2).
    if (m_filterConfirmationPending)
        m_proposedFilter = withDayBounds(m_proposedFilter, m_proposedFromDay, m_proposedToDay);
    const QJsonObject next = withDayBounds(m_historyFilter, m_filterFromDay, m_filterToDay);
    if (next == m_historyFilter)
        return;
    // A 勾选全部 still being read was frozen under the old bounds: applying the
    // rebased filter cancels it, so it starts again on the new one rather than
    // stopping without a word (re-review RD-1).
    const bool checkAllWasLoading = m_checkAllLoading;
    applyHistoryFilter(next);
    if (checkAllWasLoading)
        checkAllMatchingRuns();
}

void HistoryController::resetHistoryFilter()
{
    setHistoryFilter({});
}

void HistoryController::confirmHistoryFilterChange(bool apply)
{
    if (!m_filterConfirmationPending)
        return;
    const QJsonObject next = m_proposedFilter;
    m_filterConfirmationPending = false;
    m_proposedFilter = {};
    m_proposedFromDay.clear();
    m_proposedToDay.clear();
    Q_EMIT filterConfirmationChanged();
    if (apply && !m_batchRunning) {
        clearCheckedRuns();
        setHistoryFilter(next.toVariantMap());
    } else {
        // 取消后把还未生效的输入恢复为实际查询条件。
        Q_EMIT historyFilterChanged();
    }
}

int HistoryController::checkedDeletedCount() const
{
    int count = 0;
    for (const QJsonObject &run : m_checkedRuns)
        count += run.value(QStringLiteral("soft_deleted")).toBool() ? 1 : 0;
    return count;
}

bool HistoryController::allCurrentPageChecked() const
{
    if (m_runs->rowCount() == 0 || m_runs->isLoading() || !m_runs->loadError().isEmpty())
        return false;
    for (int row = 0; row < m_runs->rowCount(); ++row) {
        if (!m_checkedRuns.contains(m_runs->runAt(row).value(QStringLiteral("run_id")).toString()))
            return false;
    }
    return true;
}

void HistoryController::setRunChecked(const QVariantMap &run, bool checked)
{
    // A replacement keeps the previous page visible until the reply arrives.
    // Its rows must not enter the selection for the new query.
    if (m_batchRunning || m_runs->isLoading() || !m_runs->loadError().isEmpty())
        return;
    const QString id = run.value(QStringLiteral("run_id")).toString();
    if (id.isEmpty() || run.value(QStringLiteral("revision")).toInt() < 1)
        return;
    if (checked) {
        if (m_checkedRuns.contains(id))
            return;
        m_checkedRuns.insert(id, QJsonObject::fromVariantMap(run));
        m_checkedOrder.append(id);
    } else {
        // A 勾选全部 still being read would check this row again when it lands.
        cancelCheckAll();
        if (!m_checkedRuns.remove(id))
            return;
        m_checkedOrder.removeAll(id);
    }
    clearRegionMigrationPreview();
    Q_EMIT checkedRunsChanged();
}

void HistoryController::setCurrentPageChecked(bool checked)
{
    if (m_runs->isLoading() || !m_runs->loadError().isEmpty())
        return;
    for (int row = 0; row < m_runs->rowCount(); ++row)
        setRunChecked(m_runs->runAt(row), checked);
}

void HistoryController::checkAllMatchingRuns()
{
    if (!m_backend || m_batchRunning || m_checkAllLoading)
        return;
    const quint64 generation = ++m_checkAllGeneration;
    m_checkAllLoading = true;
    const QPointer<HistoryController> guard(this);
    Q_EMIT checkedRunsChanged();
    if (!guard.isNull())
        fetchMatchingPage(generation, 1);
}

void HistoryController::fetchMatchingPage(quint64 generation, int page)
{
    const auto backend = m_backend;
    if (!backend || generation != m_checkAllGeneration)
        return;
    const QString requestSelectionId = m_checkAllSelectionId;
    QJsonObject request{{QStringLiteral("page"), page}};
    if (requestSelectionId.isEmpty())
        request.insert(QStringLiteral("filter"), m_historyFilter);
    else
        request.insert(QStringLiteral("selection_id"), requestSelectionId);

    const QPointer<BackendReply> reply = backend->request(QStringLiteral("QueryHistorySelection"), request);
    reply->whenDone(backend, [guard = QPointer<HistoryController>(this), backend, reply, generation, page,
                              requestSelectionId](bool ok, const QVariantMap &, const QString &, const QString &) {
        const QJsonObject response = reply ? reply->payload() : QJsonObject{};
        const QString selectionId = response.value(QStringLiteral("selection_id")).toString();
        const bool issued = !QUuid::fromString(selectionId).isNull();
        if (!guard || generation != guard->m_checkAllGeneration) {
            // The first reply may arrive after cancellation, when its newly created token
            // was not known yet. Later pages use a token cancellation has already released.
            if (backend && issued && requestSelectionId.isEmpty())
                backend->releaseHistorySelection(selectionId);
            return;
        }
        auto &history = *guard;
        if (!ok || !issued || (!requestSelectionId.isEmpty() && selectionId != requestSelectionId)) {
            // An older Collector refuses the unknown type (audit 2026-11-26, I2-4).
            history.failCheckAll(!ok && BackendReply::isUnknownMessage(reply.data()));
            return;
        }
        history.m_checkAllSelectionId = selectionId;
        const auto info = response.value(QStringLiteral("page_info")).toObject();
        const auto items = response.value(QStringLiteral("items")).toArray();
        const qint64 total = info.value(QStringLiteral("total")).toInteger(-1);
        const qint64 offset = (static_cast<qint64>(page) - 1) * IBackend::kHistorySelectionPageSize;
        if (!response.value(QStringLiteral("items")).isArray() || info.value(QStringLiteral("page")).toInt() != page
            || info.value(QStringLiteral("page_size")).toInt() != IBackend::kHistorySelectionPageSize
            || total < offset || items.size() != qMin<qint64>(IBackend::kHistorySelectionPageSize, total - offset)
            || (page != 1 && history.m_checkAllTotal != total)) {
            history.failCheckAll();
            return;
        }
        history.m_checkAllTotal = total;
        for (const auto &item : items) {
            const auto run = item.toObject();
            const QString id = run.value(QStringLiteral("run_id")).toString();
            if (id.isEmpty() || run.value(QStringLiteral("revision")).toInt() < 1
                || history.m_checkAllIds.contains(id)) {
                history.failCheckAll();
                return;
            }
            history.m_checkAllIds.insert(id);
            history.m_checkAllRows.append(run);
        }
        if (history.m_checkAllRows.size() < total) {
            QTimer::singleShot(0, &history, [guard, generation, page] {
                if (guard)
                    guard->fetchMatchingPage(generation, page + 1);
            });
            return;
        }
        // Earlier individual selections keep their original optimistic revision.
        for (const QJsonObject &run : std::as_const(history.m_checkAllRows)) {
            const QString id = run.value(QStringLiteral("run_id")).toString();
            if (!history.m_checkedRuns.contains(id)) {
                history.m_checkedRuns.insert(id, run);
                history.m_checkedOrder.append(id);
            }
        }
        history.clearRegionMigrationPreview();
        if (guard)
            history.cancelCheckAll();
    });
}

void HistoryController::failCheckAll(bool outdatedCollector)
{
    const QPointer<HistoryController> guard(this);
    cancelCheckAll();
    if (!guard.isNull())
        Q_EMIT toastRequested(outdatedCollector
            ? tr("当前后台服务不支持勾选全部。已保留现有勾选，请更新软件后重试。")
            : tr("暂时读不到全部记录，没有改动勾选，请稍后再试。"));
}

void HistoryController::cancelCheckAll()
{
    ++m_checkAllGeneration;
    if (!m_checkAllLoading)
        return;
    m_checkAllLoading = false;
    const QString selectionId = std::exchange(m_checkAllSelectionId, {});
    m_checkAllTotal = -1;
    m_checkAllRows.clear();
    m_checkAllIds.clear();
    if (m_backend)
        m_backend->releaseHistorySelection(selectionId);
    Q_EMIT checkedRunsChanged();
}

void HistoryController::clearCheckedRuns()
{
    if (!m_batchRunning)
        discardCheckedRuns();
}

void HistoryController::discardCheckedRuns()
{
    cancelCheckAll();
    if (m_checkedRuns.isEmpty())
        return;
    m_checkedRuns.clear();
    m_checkedOrder.clear();
    clearRegionMigrationPreview();
    Q_EMIT checkedRunsChanged();
}

bool HistoryController::acceptBatchInput(bool valid)
{
    if (valid)
        return true;
    m_batchFeedback = [] { return tr("请选择有效操作并填写 1–500 字原因。"); };
    Q_EMIT batchChanged();
    return false;
}

void HistoryController::mutateCheckedRuns(const QString &action, const QString &reason)
{
    if (!m_backend || m_batchRunning || m_checkedRuns.isEmpty())
        return;
    const bool deleting = action == QLatin1String("soft_delete");
    if (!acceptBatchInput((deleting || action == QLatin1String("restore") || action == QLatin1String("purge"))
                          && usableReason(reason)))
        return;
    if ((deleting && checkedDeletedCount() != 0)
        || (!deleting && checkedDeletedCount() != checkedRunCount())) {
        m_batchFeedback = [deleting] {
            return deleting ? tr("请只勾选尚未删除的记录，再点击“删除记录”。")
                            : tr("恢复和永久删除只能用于“已删除”中的记录。");
        };
        Q_EMIT batchChanged();
        return;
    }
    sendCheckedBatch(action, 0, reason);
}

void HistoryController::assignCheckedRunsToProfile(int profileId, const QString &reason)
{
    if (!m_backend || m_batchRunning || m_checkedRuns.isEmpty())
        return;
    if (!acceptBatchInput(profileId >= 0 && usableReason(reason)))
        return;
    // A run keeps its owner in the recycle bin, so live and deleted rows may both move.
    sendCheckedBatch(QStringLiteral("assign_profile"), profileId, reason);
}

QString HistoryController::checkedRegion() const
{
    QString region;
    for (const QJsonObject &run : m_checkedRuns) {
        const QString own = run.value(QStringLiteral("region")).toString(QStringLiteral("UNKNOWN"));
        if (region.isEmpty())
            region = own;
        else if (region != own)
            return QStringLiteral("MIXED");
    }
    return region;
}

QString HistoryController::checkedMigrationSource() const
{
    if (m_checkedRuns.isEmpty())
        return {};
    QString region = m_checkedRuns.cbegin()->value(QStringLiteral("region")).toString(QStringLiteral("UNKNOWN"));
    for (const QJsonObject &run : m_checkedRuns) {
        const QString source = run.value(QStringLiteral("source")).toString();
        if ((source != QLatin1String("MANUAL") && source != QLatin1String("IMPORT"))
            || run.value(QStringLiteral("soft_deleted")).toBool()
            || !run.value(QStringLiteral("capture_session_id")).toString().isEmpty()
            || run.value(QStringLiteral("region")).toString(QStringLiteral("UNKNOWN")) != region)
            return {};
    }
    return region;
}

void HistoryController::clearRegionMigrationPreview()
{
    if (!m_regionPreviewLoading && m_regionPreview.isEmpty() && m_regionPreviewFeedback.isEmpty())
        return;
    ++m_regionPreviewGeneration;
    m_regionPreviewLoading = false;
    m_regionDestination = {};
    m_regionPreview.clear();
    m_regionPreviewFeedback.clear();
    Q_EMIT regionMigrationChanged();
}

void HistoryController::previewRegionMigration(const QString &region, int profileId)
{
    if (!m_backend || m_batchRunning || checkedMigrationSource().isEmpty()
        || region.isEmpty() || profileId <= 0)
        return;
    cancelCheckAll();
    clearRegionMigrationPreview();
    const quint64 generation = m_regionPreviewGeneration;
    m_regionPreviewLoading = true;
    const QJsonObject destination{{QStringLiteral("region"), region}, {QStringLiteral("profile_id"), profileId}};
    const QJsonArray targets = checkedBatchTargets();
    const bool large = targets.size() > IBackend::kInlineHistorySelectionLimit;
    QJsonObject payload = destination;
    if (!large)
        payload.insert(QStringLiteral("runs"), targets);
    Q_EMIT regionMigrationChanged();
    BackendReply *reply = nullptr;
    if (large)
        reply = m_backend->requestWithHistorySelection(QStringLiteral("PreviewRunRegionMigration"),
                                                       IBackend::prepareHistorySelection(std::move(payload), targets));
    else
        reply = m_backend->request(QStringLiteral("PreviewRunRegionMigration"), payload);
    const QPointer<BackendReply> guard(reply);
    // Counted until answered, whichever generation it belongs to: a preview cleared
    // or replaced here still runs to the end on the Collector (audit 2026-12-02, X1).
    ++m_regionPreviewsUnanswered;
    reply->whenDone(this, [this, generation, destination, guard](bool ok, const QVariantMap &answer,
                                                               const QString &code, const QString &message) {
        --m_regionPreviewsUnanswered;
        if (generation != m_regionPreviewGeneration) {
            Q_EMIT regionMigrationChanged();
            return;
        }
        m_regionPreviewLoading = false;
        if (ok && answer.contains(QStringLiteral("target_baseline"))) {
            m_regionDestination = destination;
            m_regionPreview = answer;
        } else {
            m_regionPreviewFeedback = collector_text::replyErrorText(guard, message.isEmpty() ? code : message);
        }
        Q_EMIT regionMigrationChanged();
    });
}

void HistoryController::movePreviewedRuns(int baselineOverlap, const QString &reason)
{
    if (!m_backend || m_batchRunning || m_regionPreview.isEmpty() || checkedMigrationSource().isEmpty())
        return;
    // Said, not silently dropped: the dialog shows batchFeedback() once 确认迁移 is pressed.
    if (!acceptBatchInput(baselineOverlap >= 0 && usableReason(reason)))
        return;
    QJsonObject migration = m_regionDestination;
    migration.insert(QStringLiteral("expected_baseline"), m_regionPreview.value(QStringLiteral("target_baseline")).toInt());
    migration.insert(QStringLiteral("baseline_overlap"), baselineOverlap);
    sendCheckedBatch(QStringLiteral("move_region"), 0, reason, migration);
}

QJsonArray HistoryController::checkedBatchTargets() const
{
    QJsonArray rows;
    for (const QString &id : m_checkedOrder)
        rows.append(QJsonObject{{QStringLiteral("run_id"), id},
                                {QStringLiteral("expected_revision"), m_checkedRuns.value(id).value(QStringLiteral("revision"))}});
    return rows;
}

QJsonArray HistoryController::largeCheckedBatchTargets() const
{
    return m_checkedRuns.size() > IBackend::kInlineHistorySelectionLimit ? checkedBatchTargets() : QJsonArray{};
}

void HistoryController::sendCheckedBatch(const QString &action, int profileId, const QString &reason,
                                         const QJsonObject &migration)
{
    // The batch acts on what is checked now: a 勾选全部 still being read is dropped, or its
    // rows would come back checked with the revisions they had before this batch.
    cancelCheckAll();
    const bool assigning = action == QLatin1String("assign_profile");
    const QStringList ids = m_checkedOrder;
    const QJsonArray targets = checkedBatchTargets();
    const bool large = targets.size() > IBackend::kInlineHistorySelectionLimit;
    QJsonObject payload = IBackend::batchMutationPayload(action, targets, reason, profileId, migration);
    std::optional<IBackend::StagedHistoryRequest> staged;
    if (large)
        staged = IBackend::prepareHistorySelection(std::exchange(payload, QJsonObject{}), targets);
    const auto &actionPayload = staged ? staged->payload : payload;
    const QString requestId = requestIdFor(m_unansweredBatch,
        QJsonDocument(actionPayload).toJson(QJsonDocument::Compact));
    m_batchRunning = true;
    m_batchFeedback.clear();
    Q_EMIT batchChanged();
    const bool movingRegion = action == QLatin1String("move_region");
    // Records filed under another character or region raise a progress that no duty just
    // reached: the statistics must not celebrate the read that follows (audit 2026-11-19, I2-2).
    const bool movingRuns = movingRegion || assigning;
    if (movingRuns)
        Q_EMIT regionMovePendingChanged(true, false);
    BackendReply *batchReply = staged
        ? m_backend->requestWithHistorySelection(QStringLiteral("BatchMutateRuns"), std::move(*staged), requestId)
        : m_backend->requestWithId(QStringLiteral("BatchMutateRuns"), payload, requestId);
    const QPointer<BackendReply> batchGuard(batchReply);
    batchReply->whenDone(this, [this, action, profileId, ids, requestId, batchGuard, movingRuns](bool ok, const QVariantMap &answer,
                                                                       const QString &code, const QString &message) {
            settle(m_unansweredBatch, requestId, ok, code);
            m_batchRunning = false;
            const bool unsent = !ok && batchGuard && batchGuard->neverSent();
            const bool uncertain = outcomeUncertain(batchGuard, ok, code);
            // Only a batch that may have applied is followed by a read (re-review 2026-11-20, R3-1).
            if (movingRuns)
                Q_EMIT regionMovePendingChanged(false, ok || uncertain);
            if (!ok) {
                // ERR_DB_BUSY changed nothing (a run being recorded, or the batch gave way to the
                // recording): the Collector's sentence says so and asks for a later retry, which
                // reuses this request with the ticks kept (audit 2026-11-26 H1b-1). The same holds
                // when the busy answer came while the ticks were being handed over (unsent): it is
                // "try again later", not "after the connection is back" (audit 2026-12-02, F3).
                const bool busy = !uncertain && code == QLatin1String("ERR_DB_BUSY");
                m_batchFeedback = [unsent, uncertain, busy, code,
                                   refusal = collector_text::replyErrorText(batchGuard, message)] {
                    if (busy && !refusal.isEmpty())
                        return refusal.text();
                    // %1 is the Collector's own sentence (or its code).
                    const QString sentence = [unsent, uncertain] {
                        if (unsent)
                            return tr("%1 操作尚未发送。连接恢复后，请保留勾选和原因重试。");
                        if (uncertain)
                            return tr("%1 操作结果尚未确认。请保留勾选和原因后重试，同一请求不会重复修改记录。");
                        return tr("%1 请刷新列表查看当前记录；如需重试，请取消并重新勾选发生变化的记录。");
                    }();
                    return sentence.arg(refusal.isEmpty() ? code : refusal.text());
                };
                Q_EMIT batchChanged();
                return;
            }
            const QSet<QString> appliedIds(ids.cbegin(), ids.cend());
            for (const QString &id : ids)
                m_checkedRuns.remove(id);
            m_checkedOrder.removeIf([&appliedIds](const QString &id) { return appliedIds.contains(id); });
            clearRegionMigrationPreview();
            if (ids.contains(m_selectedRun.value(QStringLiteral("run_id")).toString()))
                clearSelection();
            m_batchFeedback = [action, profileId, count = answer.value(QStringLiteral("changed_count")).toInt()] {
                if (action == QLatin1String("move_region"))
                    return tr("已迁移 %1 条记录的区服。").arg(count);
                if (action == QLatin1String("assign_profile"))
                    return profileId > 0 ? tr("已把 %1 条记录改到所选角色。").arg(count)
                                         : tr("已把 %1 条记录改为不属于任何角色。").arg(count);
                if (action == QLatin1String("restore"))
                    return tr("已恢复 %1 条记录。").arg(count);
                if (action == QLatin1String("purge"))
                    return tr("已永久删除 %1 条记录。 关联图片将随后清理，清理失败时会保留任务并重试。"
                              "已有备份和导出文件会保留。").arg(count);
                return tr("已移到“已删除” %1 条记录。").arg(count);
            };
            Q_EMIT checkedRunsChanged();
            Q_EMIT batchChanged();
            Q_EMIT batchSucceeded(action, ids);
            Q_EMIT refreshRequested();
        });
}

void HistoryController::invalidateRetentionSettings()
{
    // Both a pending read and a pending save belong to the previous connection.
    ++m_retentionGeneration;
    if (!retentionLoaded() && !m_retentionSaving && m_retentionFeedback.isEmpty())
        return;
    m_retentionDays = -1;
    m_retentionSaving = false;
    m_retentionFeedback.clear();
    Q_EMIT retentionChanged();
}

void HistoryController::refreshRetentionSettings()
{
    if (!m_backend || !m_backend->isConnected() || m_retentionSaving)
        return;
    const quint64 generation = ++m_retentionGeneration;
    BackendReply *readReply = m_backend->getHistoryRetentionSettings();
    const QPointer<BackendReply> readGuard(readReply);
    readReply->whenDone(this, [this, generation, readGuard](bool ok, const QVariantMap &payload,
                                                           const QString &, const QString &message) {
            if (generation != m_retentionGeneration)
                return;
            const int days = QJsonValue::fromVariant(payload.value(QStringLiteral("retention_days"))).toInt(-1);
            if (ok && days >= 0 && days <= kMaxRetentionDays) {
                m_retentionDays = days;
                m_retentionFeedback.clear();
            } else {
                m_retentionDays = -1;
                m_retentionFeedback = [refusal = collector_text::replyErrorText(readGuard, message)] {
                    return refusal.isEmpty() ? tr("无法读取已删除记录的保留期，请重试。") : refusal.text();
                };
            }
            Q_EMIT retentionChanged();
        });
}

void HistoryController::updateRetentionSettings(int days)
{
    if (!m_backend || !m_backend->isConnected() || !retentionLoaded() || m_retentionSaving)
        return;
    if (days < 0 || days > kMaxRetentionDays) {
        m_retentionFeedback = [] { return tr("请输入 1–36500 天，或选择永不自动清理。"); };
        Q_EMIT retentionChanged();
        return;
    }
    const quint64 generation = ++m_retentionGeneration;
    m_retentionSaving = true;
    m_retentionFeedback.clear();
    Q_EMIT retentionChanged();
    if (generation != m_retentionGeneration)
        return;
    BackendReply *saveReply = m_backend->updateHistoryRetentionSettings(days);
    const QPointer<BackendReply> saveGuard(saveReply);
    saveReply->whenDone(this, [this, generation, days, saveGuard](bool ok, const QVariantMap &payload,
                                                                 const QString &code, const QString &message) {
            if (generation != m_retentionGeneration)
                return;
            m_retentionSaving = false;
            if (ok) {
                m_retentionDays = payload.value(QStringLiteral("retention_days"), days).toInt();
                m_retentionFeedback = [] { return tr("已保存删除记录的保留期。"); };
            } else {
                m_retentionFeedback = message.isEmpty() ? LiveText::verbatim(code)
                                                        : collector_text::replyErrorText(saveGuard, message);
            }
            Q_EMIT retentionChanged();
        });
}

void HistoryController::sendRunMutation(const QString &kind, const QString &runId,
                                        BackendReply *reply, bool keepSelection)
{
    if (!reply)
        return;
    // whenDone() runs before the reply is deleted, so the guard is still set there.
    const QPointer<BackendReply> sent(reply);
    const quint64 contextGeneration = m_resultRequestContextGeneration;
    reply->whenDone(this, [this, kind, runId, keepSelection, sent, contextGeneration]
                         (bool ok, const QVariantMap &payload,
                                                                   const QString &code,
                                                                   const QString &message) {
        if (contextGeneration != m_resultRequestContextGeneration)
            return;
        if (!ok) {
            reportMutationFailure(code, message, kind, runId, sent && sent->neverSent());
            return;
        }
        adoptRunMutation(kind, payload, keepSelection);
    });
}

void HistoryController::adoptRunMutation(const QString &kind, const QVariantMap &payload,
                                     bool keepSelection)
{
    const bool stillSelected = !m_selectedRun.isEmpty()
        && m_selectedRun.value(QStringLiteral("run_id")).toString()
            == payload.value(QStringLiteral("run_id")).toString();
    if (keepSelection && stillSelected
        && payload.value(QStringLiteral("revision")).toInt()
            >= m_selectedRun.value(QStringLiteral("revision")).toInt()) {
        m_selectedRun = QJsonObject::fromVariantMap(payload.value(QStringLiteral("run")).toMap());
        Q_EMIT selectionChanged();
        loadRevisionsForSelection();
    }

    announceMutation(kind, payload);

    if (!keepSelection && stillSelected)
        clearSelection();
    Q_EMIT refreshRequested();
}

void HistoryController::reportMutationFailure(const QString &code, const QString &message,
                                              const QString &kind, const QString &runId, bool neverSent)
{
    Q_EMIT mutationFailed(code, message, kind, runId, neverSent);
    Q_EMIT toastRequested(message.isEmpty() ? code : message);
}

void HistoryController::announceMutation(const QString &kind, const QVariantMap &payload)
{
    Q_EMIT mutationSucceeded(kind, payload.value(QStringLiteral("run_id")).toString(),
                             payload.value(QStringLiteral("revision")).toInt(),
                             payload.value(QStringLiteral("audit_event_id")).toString());

    if (kind == QLatin1String("create")) {
        Q_EMIT toastRequested(tr("已创建手动记录 %1 · 修订 %2 · 统计已重算")
                      .arg(payload.value(QStringLiteral("run_id")).toString().left(8),
                           QString::number(
                               payload.value(QStringLiteral("revision")).toInt())));
    } else if (kind == QLatin1String("correct")) {
        Q_EMIT toastRequested(tr("已保存 %1 修订 %2 · 统计已重算")
                      .arg(payload.value(QStringLiteral("run_id")).toString().left(8),
                           QString::number(
                               payload.value(QStringLiteral("revision")).toInt())));
    } else if (kind == QLatin1String("undo")) {
        Q_EMIT toastRequested(tr("已撤销上一次修正 · 修订 %1 · "
                                    "这次撤销也会记入“修改记录”")
                      .arg(QString::number(
                               payload.value(QStringLiteral("revision")).toInt())));
    } else if (kind == QLatin1String("delete")) {
        Q_EMIT toastRequested(tr("已移到“已删除” · 统计已重算 · 永久删除前可恢复"));
    } else if (kind == QLatin1String("restore")) {
        Q_EMIT toastRequested(tr("已恢复 · 统计已重算"));
    } else if (kind == QLatin1String("review")) {
        Q_EMIT toastRequested(tr("已确认复核 · 修订 %1")
                      .arg(QString::number(
                               payload.value(QStringLiteral("revision")).toInt())));
    } else if (kind == QLatin1String("supplement_job")) {
        Q_EMIT toastRequested(tr("已补录职业 · 修订 %1")
                      .arg(payload.value(QStringLiteral("revision")).toInt()));
    }
}

void HistoryController::createManualRun(const QVariantMap &fields, const QString &reason)
{
    if (!m_backend)
        return;
    if (reason.trimmed().isEmpty()) {
        // Mirrors ERR_REASON_REQUIRED so the dialog can refuse before sending.
        Q_EMIT mutationFailed(QStringLiteral("ERR_REASON_REQUIRED"),
                              tr("必须填写新增原因。"), QStringLiteral("create"),
                              QString());
        return;
    }

    QJsonObject run = contractRunFields(QJsonObject::fromVariantMap(fields));
    if (fields.contains(QStringLiteral("region")))
        run.insert(QStringLiteral("region"), QJsonValue::fromVariant(fields.value(QStringLiteral("region"))));
    // The character profile the record is filed under; absent is the region's current one.
    // Only a positive id travels: $defs/CreateManualRunRequest.profile_id is never null.
    if (const int profileId = fields.value(QStringLiteral("profile_id")).toInt(); profileId > 0)
        run.insert(QStringLiteral("profile_id"), profileId);
    const QString requestId = requestIdFor(
        m_unansweredCreate,
        QJsonDocument(QJsonObject{{QStringLiteral("run"), run},
                                  {QStringLiteral("reason"), reason}})
            .toJson(QJsonDocument::Compact));
    BackendReply *reply = m_backend->createManualRun(run, reason, requestId);
    // whenDone() runs before the reply is deleted, so the guard is still set there.
    const QPointer<BackendReply> sent(reply);
    reply
        ->whenDone(this, [this, requestId, sent](bool ok, const QVariantMap &payload,
                                                 const QString &code, const QString &message) {
            settle(m_unansweredCreate, requestId, ok, code);
            if (!ok) {
                reportMutationFailure(code, message, QStringLiteral("create"), QString(),
                                      sent && sent->neverSent());
                return;
            }
            announceMutation(QStringLiteral("create"), payload);
            Q_EMIT refreshRequested();
        });
}

void HistoryController::correctSelectedRun(const QVariantMap &changes, const QString &reason,
                                           const QString &runId, int expectedRevision)
{
    if (!m_backend)
        return;
    const QString targetRunId = m_selectedRun.value(QStringLiteral("run_id")).toString();
    // The form names the record it edits; its refusal goes back to that form.
    const QString formRunId = runId.isEmpty() ? targetRunId : runId;
    if (m_selectedRun.isEmpty()
        || (!runId.isEmpty() && runId != targetRunId)) {
        Q_EMIT mutationFailed(QStringLiteral("ERR_SELECTION_CHANGED"),
                              tr("选中的记录已经变了，未保存任何修改。请关闭后重新打开要修正的记录。"),
                              QStringLiteral("correct"), formRunId);
        return;
    }
    if (reason.trimmed().isEmpty()) {
        Q_EMIT mutationFailed(QStringLiteral("ERR_REASON_REQUIRED"),
                              tr("必须填写修正原因。"), QStringLiteral("correct"),
                              formRunId);
        return;
    }

    const int revision = expectedRevision >= 0
                             ? expectedRevision
                             : m_selectedRun.value(QStringLiteral("revision")).toInt();
    const auto requestedChanges = QJsonObject::fromVariantMap(changes);
    QJsonObject contractChanges = contractRunFields(requestedChanges);
    if (requestedChanges.contains(QStringLiteral("region_assignment")))
        contractChanges.insert(QStringLiteral("region_assignment"),
                               requestedChanges.value(QStringLiteral("region_assignment")));
    const QString requestId = requestIdFor(
        m_unansweredCorrection,
        QJsonDocument(QJsonObject{{QStringLiteral("run_id"), targetRunId},
                                  {QStringLiteral("expected_revision"), revision},
                                  {QStringLiteral("changes"), contractChanges},
                                  {QStringLiteral("reason"), reason}})
            .toJson(QJsonDocument::Compact));
    // Moving the record to another region and character raises that character's progress by a
    // completion no duty just reached: bracketed like a batch move_region, so the statistics read
    // that follows only primes the milestone (audit 2026-12-06, I2-1). The closing half comes
    // before sendRunMutation's handler, which asks for that read.
    const bool movingRegion = contractChanges.contains(QStringLiteral("region_assignment"));
    if (movingRegion)
        Q_EMIT regionMovePendingChanged(true, false);
    BackendReply *reply =
        m_backend->correctRun(targetRunId, revision, contractChanges, reason, requestId);
    if (reply) {
        const QPointer<BackendReply> guard(reply);
        reply->whenDone(this, [this, requestId, guard, movingRegion](bool ok, const QVariantMap &,
                                                                     const QString &code, const QString &) {
            settle(m_unansweredCorrection, requestId, ok, code);
            // Only a correction that may have applied is followed by a read (re-review 2026-11-20, R3-1).
            if (movingRegion)
                Q_EMIT regionMovePendingChanged(false, ok || outcomeUncertain(guard, ok, code));
        });
    } else if (movingRegion) {
        Q_EMIT regionMovePendingChanged(false, false);
    }
    sendRunMutation(QStringLiteral("correct"), targetRunId, reply, true);
}

QString HistoryController::requestIdFor(UnansweredMutation &slot, const QByteArray &content)
{
    if (slot.requestId.isEmpty() || slot.inFlight || slot.content != content) {
        slot.requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        slot.content = content;
    }
    slot.inFlight = true;
    return slot.requestId;
}

void HistoryController::settle(UnansweredMutation &slot, const QString &requestId, bool ok,
                               const QString &code)
{
    if (slot.requestId != requestId)
        return;
    slot.inFlight = false;
    if (ok || code == QLatin1String("ERR_IDEMPOTENCY_CONFLICT"))
        slot = UnansweredMutation();
}

void HistoryController::resolveRunResult(const QString &runId, int revision,
                                    const QString &result, const QString &reason, int jobId)
{
    if (!m_backend || runId.isEmpty() || result.isEmpty())
        return;
    if (reason.trimmed().isEmpty()) {
        Q_EMIT mutationFailed(QStringLiteral("ERR_REASON_REQUIRED"),
                              tr("必须填写确认原因。"), QStringLiteral("review"),
                              runId);
        return;
    }

    // The revision the caller saw. -1 means "the one carried by the selected
    // record"; a mismatch is refused by the Collector rather than overwriting
    // another correction.
    int expected = revision;
    if (expected < 0 && m_selectedRun.value(QStringLiteral("run_id")).toString() == runId)
        expected = m_selectedRun.value(QStringLiteral("revision")).toInt();
    if (expected < 0) {
        Q_EMIT mutationFailed(
            QStringLiteral("ERR_BAD_REQUEST"),
            tr("无法确认这条记录是否有更新，请在历史记录中重新打开后修正。"),
            QStringLiteral("review"), runId);
        return;
    }

    // The same append-only path as every other correction: the result and the
    // acknowledgement are one audited revision, never a silent flag flip.
    //
    // Supplying `result` acknowledges review even when its value is unchanged.
    // The separate "确认已复核" action sends pending_review:false; ordinary
    // note/job/time corrections deliberately keep an unresolved review flag.
    sendResultCorrection(runId, expected, result, reason, jobId, /*allowRetry=*/true);
}

void HistoryController::supplementRunJob(const QString &runId, int revision, int jobId,
                                         const QString &reason)
{
    if (!m_backend)
        return;
    if (runId.isEmpty() || revision < 1 || jobId <= 0 || reason.trimmed().isEmpty()) {
        Q_EMIT mutationFailed(QStringLiteral("ERR_BAD_REQUEST"),
                              tr("记录或职业信息不完整，请重新打开记录后补录。"),
                              QStringLiteral("supplement_job"), runId);
        return;
    }
    // No result field: supplying even its unchanged value would acknowledge
    // the pending outcome review, which choosing a job does not do.
    sendResultCorrection(runId, revision, {}, reason, jobId, /*allowRetry=*/true);
}

void HistoryController::sendResultCorrection(const QString &runId, int expectedRevision,
                                         const QString &result, const QString &reason,
                                         int jobId, bool allowRetry)
{
    if (!m_backend)
        return;
    QJsonObject changes;
    if (!result.isEmpty())
        changes.insert(QStringLiteral("result"), result);
    if (jobId > 0)
        changes.insert(QStringLiteral("job_id"), jobId);
    const bool keepSelection =
        m_selectedRun.value(QStringLiteral("run_id")).toString() == runId;
    const QString kind = result.isEmpty() ? QStringLiteral("supplement_job") : QStringLiteral("review");
    const quint64 contextGeneration = m_resultRequestContextGeneration;
    BackendReply *reply = m_backend->correctRun(runId, expectedRevision, changes, reason);
    if (!reply)
        return;

    const QPointer<BackendReply> sent(reply);
    reply->whenDone(this, [this, runId, expectedRevision, result, reason, jobId, keepSelection, kind,
                          allowRetry, contextGeneration, sent](
                              bool ok, const QVariantMap &payload, const QString &code,
                              const QString &message) {
        if (contextGeneration != m_resultRequestContextGeneration)
            return;
        if (ok) {
            adoptRunMutation(kind, payload, keepSelection);
            return;
        }
        // The revision the dialog was handed by run_finished is stale because
        // something else corrected the run first. When that correction touched
        // unrelated fields (a note, the times), the answer the user gave is
        // still the answer, so the current revision is read back and the same
        // correction is sent once more with it. When it touched the very fields
        // this dialog is about to write, retrying would overwrite a decision
        // someone already made; the contract leaves that to the user.
        if (allowRetry && code == QLatin1String("ERR_REVISION_CONFLICT")) {
            retryResultCorrectionWithFreshRevision(runId, expectedRevision, result, reason,
                                                   jobId);
            return;
        }
        reportMutationFailure(code, message, kind, runId, sent && sent->neverSent());
    });
}

void HistoryController::retryResultCorrectionWithFreshRevision(const QString &runId,
                                                           int staleRevision,
                                                           const QString &result,
                                                           const QString &reason, int jobId)
{
    if (!m_backend)
        return;
    // The chain is append-only, ascending, one row per revision, and the
    // Collector pages it oldest-first (50 rows unless told otherwise). Ask for
    // the largest page that starts at or before the revision this dialog saw,
    // so the rows it never saw are the ones that come back.
    const int page = (qMax(0, staleRevision) / kRevisionPageSize) + 1;
    const QString kind = result.isEmpty() ? QStringLiteral("supplement_job") : QStringLiteral("review");
    const quint64 contextGeneration = m_resultRequestContextGeneration;
    m_backend->getRunRevisions(runId, page, kRevisionPageSize)->whenDone(
        this, [this, runId, staleRevision, result, reason, jobId, page, kind, contextGeneration](
                  bool ok, const QVariantMap &payload, const QString &code,
                  const QString &message) {
            if (contextGeneration != m_resultRequestContextGeneration)
                return;
            if (!ok) {
                reportMutationFailure(code, message, kind, runId);
                return;
            }
            const QString reopen =
                tr("这条记录刚刚被改动过，请重新打开后再确认。");
            // The newest revision in the chain is the run's current revision;
            // page_info.total names it even when it lies beyond this page.
            // Along the way, look at what the revisions this dialog never saw
            // actually changed.
            int newest = payload.value(QStringLiteral("page_info")).toMap()
                             .value(QStringLiteral("total")).toInt();
            bool overlaps = false;
            const QVariantList items = payload.value(QStringLiteral("items")).toList();
            for (const QVariant &value : items) {
                const QVariantMap revision = value.toMap();
                const int number = revision.value(QStringLiteral("revision")).toInt();
                newest = qMax(newest, number);
                if (number > staleRevision && revisionTouchesResult(revision, jobId > 0, !result.isEmpty()))
                    overlaps = true;
            }
            if (newest <= 0) {
                Q_EMIT mutationFailed(QStringLiteral("ERR_REVISION_CONFLICT"), reopen, kind, runId);
                return;
            }
            if (newest > page * kRevisionPageSize) {
                // More than a page of revisions landed since the dialog opened.
                // What they changed is unknown here, so nothing is retried.
                Q_EMIT runRevisionChanged(runId, newest);
                if (contextGeneration != m_resultRequestContextGeneration)
                    return;
                reportMutationFailure(QStringLiteral("ERR_REVISION_CONFLICT"), reopen, kind, runId);
                return;
            }
            // Publish the observed revision for read-only projections. Forms
            // keep their baseline; only the checked retry below advances it.
            Q_EMIT runRevisionChanged(runId, newest);
            if (contextGeneration != m_resultRequestContextGeneration)
                return;
            if (overlaps) {
                // Another place has already answered for this run. Whoever
                // wrote first wins (docs/manual-correction.md section 3); the
                // user sees the record as it is now and decides again.
                const QString text = result.isEmpty()
                    ? tr("这条记录的职业刚刚已在别处修改过，本次没有改动。请重新打开记录后再决定。")
                    : tr("这条记录的结果刚刚已在别处确认过，本次没有改动。请查看当前记录后再决定。");
                reportMutationFailure(QStringLiteral("ERR_REVISION_CONFLICT"), text, kind, runId);
                return;
            }
            sendResultCorrection(runId, newest, result, reason, jobId, /*allowRetry=*/false);
        });
}

bool HistoryController::revisionTouchesResult(const QVariantMap &revision, bool withJob, bool withResult)
{
    // A result correction writes `result`, implicitly clears `pending_review`
    // and may set `job_id`; a revision that changed any of those already made
    // the decision this dialog is about to make.
    const QVariantList changes = revision.value(QStringLiteral("changes")).toList();
    return std::ranges::any_of(changes, [withJob, withResult](const QVariant &value) {
        const QString field = value.toMap().value(QStringLiteral("field")).toString();
        if (withResult && (field == QLatin1String("result") || field == QLatin1String("pending_review")))
            return true;
        return withJob && field == QLatin1String("job_id");
    });
}

bool HistoryController::reasonTargetStillSelected(const QString &kind, const QString &runId)
{
    const QString selected = m_selectedRun.value(QStringLiteral("run_id")).toString();
    if (runId.isEmpty())
        return !m_selectedRun.isEmpty();
    if (!m_selectedRun.isEmpty() && runId == selected)
        return true;
    Q_EMIT mutationFailed(QStringLiteral("ERR_SELECTION_CHANGED"),
                          tr("选中的记录已经变了，未做任何改动。请关闭后重新选择要操作的记录。"),
                          kind, runId);
    return false;
}

int HistoryController::reasonRevision(int expectedRevision) const
{
    return expectedRevision >= 0 ? expectedRevision
                                 : m_selectedRun.value(QStringLiteral("revision")).toInt();
}

void HistoryController::confirmSelectedRunReview(const QString &reason, const QString &dialogRunId,
                                                 int expectedRevision)
{
    if (!m_backend || !reasonTargetStillSelected(QStringLiteral("review"), dialogRunId))
        return;
    const QString runId = m_selectedRun.value(QStringLiteral("run_id")).toString();
    if (reason.trimmed().isEmpty()) {
        Q_EMIT mutationFailed(QStringLiteral("ERR_REASON_REQUIRED"),
                              tr("必须填写确认原因。"), QStringLiteral("review"),
                              runId);
        return;
    }
    if (!m_selectedRun.value(QStringLiteral("pending_review")).toBool(false)) {
        Q_EMIT mutationFailed(QStringLiteral("ERR_BAD_REQUEST"),
                              tr("该记录不在待复核状态。"), QStringLiteral("review"),
                              runId);
        return;
    }

    // Cleared through CorrectRun rather than a dedicated message: the
    // acknowledgement is a human decision about a run whose end was inferred,
    // and it belongs in the same append-only audit trail as every other
    // correction.
    QJsonObject changes;
    changes.insert(QStringLiteral("pending_review"), false);
    sendRunMutation(QStringLiteral("review"), runId,
                    m_backend->correctRun(runId, reasonRevision(expectedRevision), changes, reason),
                    true);
}

void HistoryController::undoSelectedRunRevision(const QString &reason, const QString &dialogRunId,
                                                int expectedRevision)
{
    if (!m_backend || !reasonTargetStillSelected(QStringLiteral("undo"), dialogRunId))
        return;
    const QString runId = m_selectedRun.value(QStringLiteral("run_id")).toString();
    if (reason.trimmed().isEmpty()) {
        Q_EMIT mutationFailed(QStringLiteral("ERR_REASON_REQUIRED"),
                              tr("必须填写撤销原因。"), QStringLiteral("undo"),
                              runId);
        return;
    }
    if (!selectedRunCanUndo()) {
        Q_EMIT mutationFailed(QStringLiteral("ERR_UNDO_NOT_ALLOWED"),
                              tr("只能撤销最近一次修改，"
                                 "创建记录这一步无法撤销。"),
                              QStringLiteral("undo"), runId);
        return;
    }

    sendRunMutation(QStringLiteral("undo"), runId,
                    m_backend->undoRevision(runId, reasonRevision(expectedRevision), reason),
                    true);
}

void HistoryController::softDeleteSelectedRun(const QString &reason, const QString &dialogRunId,
                                              int expectedRevision)
{
    if (!m_backend || !reasonTargetStillSelected(QStringLiteral("delete"), dialogRunId))
        return;
    const QString runId = m_selectedRun.value(QStringLiteral("run_id")).toString();
    sendRunMutation(QStringLiteral("delete"), runId,
                    m_backend->softDeleteRun(runId, reasonRevision(expectedRevision), reason),
                    false);
}

void HistoryController::restoreSelectedRun(const QString &reason, const QString &dialogRunId,
                                           int expectedRevision)
{
    if (!m_backend || !reasonTargetStillSelected(QStringLiteral("restore"), dialogRunId))
        return;
    const QString runId = m_selectedRun.value(QStringLiteral("run_id")).toString();
    sendRunMutation(QStringLiteral("restore"), runId,
                    m_backend->restoreRun(runId, reasonRevision(expectedRevision), reason),
                    false);
}

void HistoryController::openRun(const QVariantMap &run)
{
    const QJsonObject next = QJsonObject::fromVariantMap(run);
    if (next.value(QStringLiteral("run_id")).toString().isEmpty())
        return;
    m_selectedRun = next;
    resetSelectedDetails(/*clearErrorMessage=*/false);
    loadRevisionsForSelection();
}

void HistoryController::adoptReflection(const QString &runId, const QJsonValue &reflection)
{
    if (m_selectedRun.value(QStringLiteral("run_id")).toString() != runId)
        return;
    m_selectedRun.insert(QStringLiteral("reflection"), reflection);
    Q_EMIT selectionChanged();
}


} // namespace mr
