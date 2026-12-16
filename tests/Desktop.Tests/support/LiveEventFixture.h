// The live-event fixture the TtsService, run announcement and AppController suites share: a backend
// that answers nothing and only emits the LiveEvent shapes the Collector sends, the events and runs
// a test hands it, and Qt's silent speech engine every TtsService and AppController there is given.
// Everything is in an anonymous namespace: each suite gets its own copy inside its test executable.
#pragma once

#include "CollectorRefusalTestSupport.h"
#include "IBackend.h"
#include "SilentSpeechSupport.h"
#include "TtsService.h"

#include <QDateTime>
#include <QDir>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QTimer>
#include <QUuid>
#include <QVariantMap>

namespace {

/// The database the fixture Collector reports. Nothing opens it; its absolute
/// path is the identity the recovery journal is keyed by, as the real
/// Collector's GetStatus.database_path always is.
QString fixtureDatabasePath()
{
    return QDir(QDir::tempPath())
        .absoluteFilePath(QStringLiteral("MentorRecorder-tts-tests/mentor_recorder.db"));
}

/// A backend that answers nothing and only emits the LiveEvent shapes the
/// Collector really sends ($defs/LiveEvent), so the shell's event routing can
/// be pinned on a machine that can never run a live capture.
class EventOnlyBackend final : public mr::IBackend
{
public:
    QString backendName() const override { return QStringLiteral("ipc"); }
    bool isConnected() const override { return m_connected; }

    /// Drop or restore the pipe, exactly as IpcClient does. Used to replay the
    /// bus's reconnect behaviour: the same events, with the same event_ids,
    /// delivered a second time.
    void setConnected(bool connected)
    {
        if (m_connected == connected)
            return;
        m_connected = connected;
        Q_EMIT connectionChanged();
    }

    /// One failed connect attempt, the way IpcClient reports one: the pipe is
    /// still down, and connectionChanged fires again.
    void reportConnectFailure() { Q_EMIT connectionChanged(); }

    /// GetDashboardStats refuses. The terminal announcement must then not
    /// invent a progress number, and the cards must keep what they had.
    bool failDashboard = false;
    /// Exercise completion coordination when a backend has already completed
    /// the reply, or retains it past a connection change.
    bool synchronousDashboard = false;
    bool holdDashboard = false;
    QList<QPointer<mr::BackendReply>> heldDashboardReplies;
    /// GetStatus times out while the pipe stays up - a read queued behind a
    /// long BackupDatabase, say.
    bool failStatus = false;
    /// How many further CorrectRun calls answer ERR_REVISION_CONFLICT.
    int correctRunConflicts = 0;
    /// What GetRunRevisions answers with.
    QJsonObject revisions;
    /// What GetStatus answers with. By default only what every real answer
    /// carries: the database_path that verifies the recovery journal's
    /// database. Automatic result questions and note prompts wait for it.
    QJsonObject status{{QStringLiteral("database_path"), fixtureDatabasePath()}};
    /// What GetCurrentRun answers with.
    QJsonObject currentRun;
    /// When set, SelectGameProcess behaves as the Collector does when the
    /// chosen client exits during the switch: the old capture is already
    /// stopped, this capture status is published as a collector_status event,
    /// and the request is refused with ERR_FFXIV_NOT_RUNNING.
    QJsonObject selectionExitedCapture;
    /// Whether that event reaches the pipe after the refusal rather than
    /// before it. Both happen: the bus writes events from a task of its own.
    bool selectionEventAfterAnswer = false;

    mr::BackendReply *request(const QString &messageType,
                              const QJsonObject &payload = {}) override
    {
        ++m_requestsByType[messageType];
        m_lastPayloadByType.insert(messageType, payload);
        auto *reply = new mr::BackendReply(QStringLiteral("test"), messageType, this);
        if (messageType == QLatin1String("GetDashboardStats") && holdDashboard) {
            heldDashboardReplies.append(reply);
            return reply;
        }
        if (messageType == QLatin1String("GetDashboardStats") && synchronousDashboard) {
            if (failDashboard)
                reply->fail(QStringLiteral("ERR_INTERNAL"), QStringLiteral("统计读取失败。"));
            else
                reply->succeed(m_dashboard);
            return reply;
        }
        if (messageType == QLatin1String("GetDashboardStats") && failDashboard) {
            QTimer::singleShot(0, reply, [reply] {
                reply->fail(QStringLiteral("ERR_INTERNAL"),
                            QString::fromUtf8("统计读取失败。"));
            });
            return reply;
        }
        if (messageType == QLatin1String("GetStatus") && failStatus) {
            QTimer::singleShot(0, reply, [reply] {
                reply->fail(QStringLiteral("ERR_TIMEOUT"),
                            QString::fromUtf8("读取状态超时。"));
            });
            return reply;
        }
        if (messageType == QLatin1String("SelectGameProcess") && !selectionExitedCapture.isEmpty()) {
            QVariantMap event;
            event.insert(QStringLiteral("event_id"), QUuid::createUuid().toString(QUuid::WithoutBraces));
            event.insert(QStringLiteral("event_type"), QStringLiteral("CaptureStatusChanged"));
            event.insert(QStringLiteral("kind"), QStringLiteral("collector_status"));
            event.insert(QStringLiteral("emitted_at_utc"),
                         QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
            event.insert(QStringLiteral("capture"), selectionExitedCapture.toVariantMap());
            const auto publish = [this, event] { Q_EMIT liveEvent(event); };
            const auto refuse = [reply] {
                reply->fail(QStringLiteral("ERR_FFXIV_NOT_RUNNING"),
                            QString::fromUtf8("所选游戏已退出或重新启动，请重新选择游戏窗口。"));
            };
            if (selectionEventAfterAnswer) {
                QTimer::singleShot(0, reply, refuse);
                QTimer::singleShot(0, this, publish);
            } else {
                QTimer::singleShot(0, this, publish);
                QTimer::singleShot(0, reply, refuse);
            }
            return reply;
        }
        if (messageType == QLatin1String("CorrectRun") && correctRunConflicts > 0) {
            --correctRunConflicts;
            QTimer::singleShot(0, reply, [reply] {
                reply->fail(QStringLiteral("ERR_REVISION_CONFLICT"),
                            QString::fromUtf8("记录已被修改。"));
            });
            return reply;
        }
        // GetDashboardStats answers with the numbers the fixture was told to
        // report, so a test can prove the terminal announcement waited for the
        // refreshed count instead of speaking the previous one.
        QJsonObject answer;
        if (messageType == QLatin1String("GetDashboardStats"))
            answer = m_dashboard;
        else if (messageType == QLatin1String("GetRunRevisions"))
            answer = revisions;
        else if (messageType == QLatin1String("GetStatus"))
            answer = status;
        else if (messageType == QLatin1String("GetCurrentRun"))
            answer = currentRun;
        else if (messageType == QLatin1String("CorrectRun"))
            answer = m_correctRunAnswer;
        else if (messageType == QLatin1String("BackupDatabase"))
            answer = QJsonObject{{QStringLiteral("integrity_check_passed"), true},
                                 {QStringLiteral("target_path"), QStringLiteral("backup.db")}};
        // An empty record list, as the contract shapes it. Without page_info the
        // recorded-region probe counts the read as failed, switches the default to
        // every region (a statistics refresh nobody asked for) and retries 3 s later.
        else if (messageType == QLatin1String("QueryRuns"))
            answer = QJsonObject{{QStringLiteral("items"), QJsonArray{}},
                                 {QStringLiteral("page_info"),
                                  QJsonObject{{QStringLiteral("total"), 0}}}};
        QTimer::singleShot(0, reply, [reply, answer, messageType] { mrtest::answerUnmodelled(reply, messageType, answer); });
        return reply;
    }

    void setCorrectRunAnswer(const QString &runId, int revision)
    {
        m_correctRunAnswer = QJsonObject{
            {QStringLiteral("run_id"), runId},
            {QStringLiteral("revision"), revision},
            {QStringLiteral("audit_event_id"), QStringLiteral("audit")}};
    }

    int countOf(const QString &messageType) const
    {
        return m_requestsByType.value(messageType, 0);
    }
    QJsonObject lastPayloadOf(const QString &messageType) const
    {
        return m_lastPayloadByType.value(messageType);
    }
    void resetCounts()
    {
        m_requestsByType.clear();
        m_lastPayloadByType.clear();
    }

    /// The $defs/DashboardStats every GetDashboardStats answers with.
    /// achievement_progress and remaining are the Collector's own figures and
    /// are required by the contract. They are not baseline + completed_count:
    /// a COMPLETED run that does not count towards the goal is in completed_count
    /// only (docs/statistics-definitions.md). \a progress < 0 means every
    /// completed run counts.
    void setDashboard(int completedCount, int baselineCount, int goalCount,
                      int pendingReview = 0, int progress = -1)
    {
        const int achievement = progress < 0 ? baselineCount + completedCount : progress;
        m_dashboard.insert(QStringLiteral("completed_count"), completedCount);
        m_dashboard.insert(QStringLiteral("baseline_completed_count"), baselineCount);
        m_dashboard.insert(QStringLiteral("achievement_progress"), achievement);
        m_dashboard.insert(QStringLiteral("goal_count"), goalCount);
        m_dashboard.insert(QStringLiteral("remaining"), qMax(0, goalCount - achievement));
        m_dashboard.insert(QStringLiteral("unfinished_pending_review"), pendingReview);
    }

    void emitEvent(const QVariantMap &event) { Q_EMIT liveEvent(event); }

private:
    QHash<QString, int> m_requestsByType;
    QHash<QString, QJsonObject> m_lastPayloadByType;
    QJsonObject m_dashboard;
    QJsonObject m_correctRunAnswer;
    bool m_connected = true;
};

/// $defs/LiveEvent.sequence is monotonic per subscription, and the shell drops
/// anything at or below the sequence it has already adopted. Reusing one number
/// for every fixture event would therefore mean only the first one is seen, so
/// the helper counts the way the bus does.
qint64 g_sequence = 0;

QVariantMap liveEvent(const QString &eventType, const QString &kind)
{
    QVariantMap event;
    // Every event on the wire carries its own event_id, and that id - not the
    // sequence - is what the shell de-duplicates a reconnect replay by. A
    // fixture that reused one id for every event would have every event after
    // the first silently dropped, which is not what the bus does.
    event.insert(QStringLiteral("event_id"),
                 QStringLiteral("11111111-2222-4333-8444-%1")
                     .arg(g_sequence + 1, 12, 10, QLatin1Char('0')));
    event.insert(QStringLiteral("event_type"), eventType);
    event.insert(QStringLiteral("kind"), kind);
    // Published now, as a live event is: one emitted before the controller
    // existed is a replay, and the shell treats it as one.
    event.insert(QStringLiteral("emitted_at_utc"),
                 QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    event.insert(QStringLiteral("sequence"), ++g_sequence);
    return event;
}

/// A run that ended just now, so the "ended before this session" guard the
/// announcements and the result question share lets it through.
QVariantMap freshRun(const QString &runId, bool pendingReview = false)
{
    QVariantMap run;
    run.insert(QStringLiteral("run_id"), runId);
    run.insert(QStringLiteral("revision"), 3);
    run.insert(QStringLiteral("duty_name"), QString::fromUtf8("天狼星灯塔"));
    run.insert(QStringLiteral("result"),
               pendingReview ? QStringLiteral("UNKNOWN") : QStringLiteral("COMPLETED"));
    run.insert(QStringLiteral("pending_review"), pendingReview);
    run.insert(QStringLiteral("ended_at_utc"),
               QDateTime::currentDateTimeUtc().addSecs(1).toString(Qt::ISODateWithMs));
    return run;
}

QVariantMap runFinishedEvent(const QString &state, const QVariantMap &run)
{
    QVariantMap event = liveEvent(QStringLiteral("RunFinished"),
                                  QStringLiteral("run_finished"));
    event.insert(QStringLiteral("state"), state);
    event.insert(QStringLiteral("run"), run);
    return event;
}

/// Every TtsService and AppController here speaks through Qt's "mock" engine, which
/// plays no sound: a test run must not talk through the machine's own voice (review
/// S33-10). What a test asserts is the spoke() signal, which does not depend on it.
constexpr auto kSilentSpeech = mr::TtsService::EngineMode::Mock;

} // namespace

/// A test that makes \a tts speak runs on the silent engine, and fails where Qt's mock
/// engine plugin is missing - never run on the machine's own voice (SilentSpeechSupport.h).
#define REQUIRE_SILENT_SPEECH(tts) MR_REQUIRE_SILENT_SPEECH(tts)
