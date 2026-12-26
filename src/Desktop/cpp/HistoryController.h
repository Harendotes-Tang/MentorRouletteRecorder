#pragma once

#include <functional>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QVariantList>
#include <QVariantMap>
#include <QMap>
#include <QSet>
#include <QStringList>
#include "LiveText.h"
#include "RunListModel.h"
#include "HistoryFilterFacets.h"

namespace mr {
class IBackend;
class BackendReply;

/// Owns the history model, the selected record and revision/event request handling.
/// The backend and its reply objects are borrowed; this QObject supplies the callback
/// context, while QPointer and backend-destruction handlers guard the borrowed backend.
class HistoryController : public QObject
{
    Q_OBJECT
public:
    explicit HistoryController(IBackend *backend, QObject *parent = nullptr);
    RunListModel *runs() const { return m_runs; }
    HistoryFilterFacets *filterFacets() const { return m_filterFacets; }
    QVariantMap historyFilter() const { return m_historyFilter.toVariantMap(); }
    bool hasSelection() const { return !m_selectedRun.isEmpty(); }
    QVariantList selectedRunRevisions() const { return m_selectedRunRevisions; }
    /// What selectedRunRevisions() is, announced with selectionChanged(): "idle" with nothing
    /// selected, "loading" while the chain is read (the previous chain stays meanwhile),
    /// "ready" once it was read - only then does an empty list mean no revisions - and "error"
    /// when the read failed and is not asked again by itself (audit 2026-12-06, I2-2).
    QString revisionsState() const { return m_revisionsState; }
    /// Reads the selected record's revisions again (the detail panel's 重试).
    void reloadRevisions() { loadRevisionsForSelection(); }
    QVariantList selectedRunEvents() const { return m_selectedRunEvents; }
    QString runEventsState() const { return m_runEventsState; }
    QString runEventsMessage() const { return m_runEventsMessage.text(); }
    void openRun(const QVariantMap &run);
    void adoptReflection(const QString &runId, const QJsonValue &reflection);
    /// Discard callbacks and automatic result retries issued before a database
    /// or connection change. Already sent mutations cannot be cancelled; the
    /// caller closes old forms and later opens a fresh record explicitly.
    void invalidateResultRequests();
    void invalidateDatabaseScope();

    void adoptRunRevisionFromEvent(const QJsonObject &run);
    QVariantMap selectedRun() const;
    bool selectedRunCanUndo() const;
    void selectRun(const QVariantMap &run);
    void clearSelection();
    void refreshRunEvents();
    void setHistoryFilter(const QVariantMap &filter);
    void resetHistoryFilter();
    void createManualRun(const QVariantMap &fields, const QString &reason);
    /// The dialog supplies both the run id and the revision it actually displayed.
    /// A live update must not silently advance that form's conflict-check baseline.
    void correctSelectedRun(const QVariantMap &changes, const QString &reason,
                            const QString &runId = QString(), int expectedRevision = -1);
    void resolveRunResult(const QString &runId, int revision,
                                    const QString &result, const QString &reason, int jobId = 0);
    void supplementRunJob(const QString &runId, int revision, int jobId, const QString &reason);
    /// The 原因 dialog's four actions. Like correctSelectedRun they take the run
    /// and the revision the dialog was opened for: another selected record is
    /// refused (ERR_SELECTION_CHANGED), and the revision is what is sent, so a
    /// live revision meanwhile is refused by the Collector instead of becoming
    /// the target (review L1-3). An empty run id / -1 use the selection.
    void confirmSelectedRunReview(const QString &reason, const QString &runId = QString(),
                                  int expectedRevision = -1);
    void undoSelectedRunRevision(const QString &reason, const QString &runId = QString(),
                                 int expectedRevision = -1);
    void softDeleteSelectedRun(const QString &reason, const QString &runId = QString(),
                               int expectedRevision = -1);
    void restoreSelectedRun(const QString &reason, const QString &runId = QString(),
                            int expectedRevision = -1);
    /// 勾选保存当时的修订，不随翻页或后台刷新偷偷推进冲突基线。
    QStringList checkedRunIds() const { return m_checkedOrder; }
    int checkedRunCount() const { return static_cast<int>(m_checkedOrder.size()); }
    bool isRunChecked(const QString &runId) const { return m_checkedRuns.contains(runId); }
    QJsonArray largeCheckedBatchTargets() const;
    int checkedDeletedCount() const;
    bool allCurrentPageChecked() const;
    bool batchRunning() const { return m_batchRunning; }
    QString batchFeedback() const { return m_batchFeedback.text(); }
    void setRunChecked(const QVariantMap &run, bool checked);
    void setCurrentPageChecked(bool checked);
    /// Checks every record in the Collector's frozen reading of the current filter.
    /// Failed, abandoned and superseded reads leave the previous selection intact.
    void checkAllMatchingRuns();
    bool checkAllLoading() const { return m_checkAllLoading; }
    /// Drops a 勾选全部 read that is still on its way: its answer is for another filter,
    /// for a selection the player has since cleared, or would grow the selection under a
    /// dialog that is asking about it (audit 2026-11-20, K3-1).
    void cancelCheckAll();
    void clearCheckedRuns();
    void mutateCheckedRuns(const QString &action, const QString &reason);
    /// BatchMutateRuns assign_profile over the checked rows, live and deleted alike:
    /// files them under \a profileId, or under no character profile for 0. Same
    /// confirmation, feedback, refresh and batchSucceeded("assign_profile", ids) path
    /// as mutateCheckedRuns().
    void assignCheckedRunsToProfile(int profileId, const QString &reason);
    QString checkedMigrationSource() const;
    /// The region every checked row is recorded in, "MIXED" when they span several, and ""
    /// with nothing checked. 改角色 lists that region's characters only.
    QString checkedRegion() const;
    QVariantMap regionMigrationPreview() const { return m_regionPreview; }
    bool regionMigrationLoading() const { return m_regionPreviewLoading; }
    /// True while a preview this controller has since cleared or replaced is still
    /// unanswered. The Collector computes it to the end all the same, and refuses
    /// another preview until then (ipc.same_kind_busy), so 预览 waits for it.
    bool supersededRegionPreviewPending() const
    {
        return m_regionPreviewsUnanswered > (m_regionPreviewLoading ? 1 : 0);
    }
    QString regionMigrationFeedback() const { return m_regionPreviewFeedback.text(); }
    void clearRegionMigrationPreview();
    void previewRegionMigration(const QString &region, int profileId);
    void movePreviewedRuns(int baselineOverlap, const QString &reason);
    bool filterConfirmationPending() const { return m_filterConfirmationPending; }
    void confirmHistoryFilterChange(bool apply);
    int retentionDays() const { return m_retentionDays; }
    bool retentionLoaded() const { return m_retentionDays >= 0; }
    bool retentionSaving() const { return m_retentionSaving; }
    QString retentionFeedback() const { return m_retentionFeedback.text(); }
    void refreshRetentionSettings();
    void updateRetentionSettings(int days);

Q_SIGNALS:
    void selectionChanged();
    void runEventsChanged();
    void historyFilterChanged();
    void runRevisionChanged(const QString &runId, int revision);
    /// \a kind and \a runId name the request that was refused, as
    /// mutationSucceeded names the one that was accepted; \a runId is empty for
    /// a creation, whose record does not exist yet. \a neverSent is
    /// BackendReply::neverSent(): the request never reached the Collector.
    /// \a uncertain means a sent request was left without a usable reply.
    void mutationFailed(const QString &code, const QString &message, const QString &kind,
                        const QString &runId, bool neverSent = false, bool uncertain = false);
    void mutationSucceeded(const QString &kind, const QString &runId, int revision,
                           const QString &auditEventId);
    void toastRequested(const QString &message);
    /// Accepted mutations invalidate other views as well as the history list.
    void refreshRequested();
    void checkedRunsChanged();
    void batchChanged();
    void batchSucceeded(const QString &action, const QStringList &runIds);
    void regionMigrationChanged();
    /// A request that files records under another region or character (the batch move_region
    /// and assign_profile, a single CorrectRun with region_assignment) is on its way, or has been
    /// answered; \a mayHaveApplied on an answer that applied it or whose outcome is unknown (a
    /// timeout, a closed pipe), false otherwise.
    void regionMovePendingChanged(bool pending, bool mayHaveApplied);
    void filterConfirmationChanged();
    void retentionChanged();

private:
    // 保留入口差异：openRun 不清消息，选择/取消选择会清消息；通知顺序一致。
    void resetSelectedDetails(bool clearErrorMessage);
    /// Makes \a next the filter in force and reads the list with it.
    void applyHistoryFilter(const QJsonObject &next);
    /// 显示时区 changed: the applied (and a proposed) date range keeps its days,
    /// whose UTC bounds are recomputed for the new zone.
    void rebaseFilterDays();
    /// Sends one batch over the checked rows; \a profileId is used by assign_profile only.
    void sendCheckedBatch(const QString &action, int profileId, const QString &reason,
                          const QJsonObject &migration = {});
    QJsonArray checkedBatchTargets() const;
    void discardCheckedRuns();
    void invalidateRetentionSettings();
    void fetchMatchingPage(quint64 generation, int page);
    void failCheckAll(bool outdatedCollector = false);
    /// \a attempt counts the reads of this chain already put off (see kRevisionReadAttempts).
    void loadRevisionsForSelection(int attempt = 0);
    void loadRevisionPage(const QString &runId, quint64 generation, int page,
                          QVariantList collected, int attempt);
    /// Sets revisionsState(); selectionChanged() when it changed.
    void setRevisionsState(const QString &state);
    void sendRunMutation(const QString &kind, const QString &runId, BackendReply *reply,
                                    bool keepSelection);
    void adoptRunMutation(const QString &kind, const QVariantMap &payload,
                                     bool keepSelection);
    /// A mutation that was refused or got no answer: the form that sent it hears why
    /// (mutationFailed), and the window shows the sentence, or the code without one.
    void reportMutationFailure(const QString &code, const QString &message, const QString &kind,
                               const QString &runId, const BackendReply *reply = nullptr);
    /// An accepted mutation: mutationSucceeded and the toast that names what it did.
    void announceMutation(const QString &kind, const QVariantMap &payload);
    void sendResultCorrection(const QString &runId, int expectedRevision,
                                         const QString &result, const QString &reason,
                                         int jobId, bool allowRetry);
    void retryResultCorrectionWithFreshRevision(const QString &runId, int staleRevision,
                                                           const QString &result,
                                                           const QString &reason, int jobId);
    static bool revisionTouchesResult(const QVariantMap &revision, bool withJob, bool withResult);
    /// False, after refusing \a kind with ERR_SELECTION_CHANGED, when the dialog's
    /// \a runId is no longer the selected record.
    bool reasonTargetStillSelected(const QString &kind, const QString &runId);
    /// The revision a 原因 action sends: the dialog's own, else the selection's.
    int reasonRevision(int expectedRevision) const;
    /// False, after saying why in batchFeedback(), unless \a valid: a batch action was asked
    /// for without a usable choice or a reason of 1 to RunFormValidator::kMaxReasonLength
    /// characters (trimmed). The dialogs keep the button off until then; this is the backstop.
    bool acceptBatchInput(bool valid);

    /// The request_id of a create or a correction whose fate is unknown - the
    /// client stopped waiting, or the pipe dropped - and what it carried. The
    /// Collector may have applied it all the same, so pressing 提交 again with
    /// the same content resends it under the same id and its idempotency
    /// answers with the first result rather than writing a second record
    /// (review OH-2). Other content gets an id of its own: reusing this one
    /// would be refused as ERR_IDEMPOTENCY_CONFLICT.
    struct UnansweredMutation {
        QString requestId;
        QByteArray content;
        bool inFlight = false;
    };
    /// The id to send \a content under, reusing \a slot's when it carried the
    /// same content and is no longer on the wire.
    static QString requestIdFor(UnansweredMutation &slot, const QByteArray &content);
    /// Forget \a slot once the Collector has answered the request \a requestId:
    /// accepted, or refused as an idempotency conflict.
    static void settle(UnansweredMutation &slot, const QString &requestId, bool ok,
                       const QString &code);
    UnansweredMutation m_unansweredCreate;
    UnansweredMutation m_unansweredCorrection;
    UnansweredMutation m_unansweredBatch;
    QMap<QString, QJsonObject> m_checkedRuns;
    QStringList m_checkedOrder;
    QJsonObject m_proposedFilter;
    /// The 显示时区 days (yyyy-MM-dd) the applied and the proposed filter's
    /// from_utc / to_utc name, taken in the zone they were computed in; "" for
    /// no bound or one that is not a whole day's edge.
    QString m_filterFromDay;
    QString m_filterToDay;
    QString m_proposedFromDay;
    QString m_proposedToDay;
    bool m_filterConfirmationPending = false;
    bool m_batchRunning = false;
    quint64 m_checkAllGeneration = 0;
    bool m_checkAllLoading = false;
    QString m_checkAllSelectionId;
    qint64 m_checkAllTotal = -1;
    QList<QJsonObject> m_checkAllRows;
    QSet<QString> m_checkAllIds;
    quint64 m_regionPreviewGeneration = 0;
    bool m_regionPreviewLoading = false;
    /// PreviewRunRegionMigration requests sent and not answered yet, of any generation.
    int m_regionPreviewsUnanswered = 0;
    QJsonObject m_regionDestination;
    QVariantMap m_regionPreview;
    LiveText m_regionPreviewFeedback;
    // The three feedback lines are recipes, so a language switch re-renders them (LiveText.h).
    LiveText m_batchFeedback;
    int m_retentionDays = -1;
    bool m_retentionSaving = false;
    quint64 m_retentionGeneration = 0;
    LiveText m_retentionFeedback;
    /// Contract cap for GetRunRevisions page_size (contracts/ipc-protocol: 200).
    static constexpr int kRevisionPageSize = 200;
    /// Upper bound on pages read for one chain (10 000 revisions); a guard
    /// against a Collector whose total never stops growing, not a real limit.
    static constexpr int kMaxRevisionPages = 50;
    /// Reads of one chain before a put-off answer (ERR_DB_BUSY behind a purge or a backup,
    /// a timeout, a request that could not leave) stands as "error"; the Collector answers a
    /// read it could not start within 1 s that way and expects to be asked again.
    static constexpr int kRevisionReadAttempts = 4;
    static constexpr int kRevisionRetryMs = 1000;
    QPointer<IBackend> m_backend;
    /// Bumped by every revision-list load; replies of an older load are dropped.
    quint64 m_revisionLoadGeneration = 0;
    QString m_revisionsState = QStringLiteral("idle");
    /// Shared by result retries and audited run-mutation adoption so a late
    /// reply cannot update a newly opened form in another backend context.
    quint64 m_resultRequestContextGeneration = 0;
    RunListModel *m_runs;
    HistoryFilterFacets *m_filterFacets;
    QJsonObject m_selectedRun;
    QJsonObject m_historyFilter;
    QVariantList m_selectedRunRevisions;
    QVariantList m_selectedRunEvents;
    QString m_runEventsState = QStringLiteral("idle");
    LiveText m_runEventsMessage;
    QString m_runEventsRunId;
    quint64 m_selectionGeneration = 0;
};

} // namespace mr
