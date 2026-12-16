// The backend the AppController capture and records suites share: it answers each request on the next
// turn of the event loop, or holds the replies until a test completes them, and records what it was
// asked; and the capture-validation snapshots it answers with. Everything is in an anonymous
// namespace: each suite gets its own copy inside its test executable.
#pragma once

#include "CollectorRefusalTestSupport.h"
#include "IBackend.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QTimer>

namespace {

QJsonObject validationSnapshot(const QString &state, const QString &reason = {});

class DeferredBackend final : public mr::IBackend
{
public:
    QString backendName() const override { return QStringLiteral("ipc"); }
    bool isConnected() const override { return m_connected; }
    QString connectionDetail() const override
    {
        return m_connected ? QStringLiteral("connected")
                           : QStringLiteral("后台服务尚未连接。");
    }

    mr::BackendReply *request(const QString &messageType,
                              const QJsonObject &payload = {}) override
    {
        auto *reply =
            new mr::BackendReply(QStringLiteral("test-request"), messageType, this);
        m_seenMessages.append(messageType);
        m_seenPayloads.append(payload);
        if (messageType == QLatin1String("SubscribeLiveEvents"))
            ++m_subscribeCalls;

        if (messageType == m_syncFailureType) {
            reply->fail(m_syncFailureCode, m_syncFailureMessage, {}, m_syncFailureRef);
            return reply;
        }

        // The recorded-region probe: a one-row QueryRuns filtered by region only.
        const QJsonObject filter = payload.value(QStringLiteral("filter")).toObject();
        if (answerRegionProbes && messageType == QLatin1String("QueryRuns")
            && filter.keys() == QStringList{QStringLiteral("region")}) {
            const QString region = filter.value(QStringLiteral("region")).toString();
            if (region == failRegionOnce) {
                failRegionOnce.clear();
                QTimer::singleShot(0, reply, [reply] {
                    reply->fail(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timeout"));
                });
                return reply;
            }
            const QJsonObject result{{QStringLiteral("items"), QJsonArray{}},
                                     {QStringLiteral("page_info"),
                                      QJsonObject{{QStringLiteral("page"), 1},
                                                  {QStringLiteral("total"), recordedRuns.value(region)}}}};
            QTimer::singleShot(0, reply, [reply, result] { reply->succeed(result); });
            return reply;
        }

        if (!m_autoRespond) {
            m_pending.append(reply);
            return reply;
        }

        const bool connected = m_connected;
        const QJsonObject response = payloadFor(messageType);
        QPointer<mr::BackendReply> guard(reply);
        QTimer::singleShot(0, this, [guard, connected, response, messageType] {
            if (!guard)
                return;
            if (!connected) {
                guard->fail(QStringLiteral("ERR_INTERNAL"),
                            QString::fromUtf8("后台服务尚未连接。"));
                return;
            }
            mrtest::answerUnmodelled(guard, messageType, response);
        });
        return reply;
    }

    void setConnected(bool connected)
    {
        if (m_connected == connected)
            return;
        m_connected = connected;
        Q_EMIT connectionChanged();
    }

    int subscribeCalls() const { return m_subscribeCalls; }
    const QStringList &seenMessages() const { return m_seenMessages; }
    const QList<QJsonObject> &seenPayloads() const { return m_seenPayloads; }
    qsizetype count(const QString &messageType) const { return m_seenMessages.count(messageType); }
    void setAutoRespond(bool value) { m_autoRespond = value; }
    void setSyncFailureType(const QString &value) { m_syncFailureType = value; }
    void setSyncFailure(const QString &type, const QString &code,
                        const QString &message, const QJsonObject &messageRef = {})
    {
        m_syncFailureType = type;
        m_syncFailureCode = code;
        m_syncFailureMessage = message;
        m_syncFailureRef = messageRef;
    }
    void setProfileStatus(const QString &value) { m_profileStatus = value; }
    void setCaptureState(const QString &value) { m_captureState = value; }

    /// Answer the recorded-region probe from recordedRuns (live records per region),
    /// failing failRegionOnce's first read.
    bool answerRegionProbes = false;
    QHash<QString, int> recordedRuns;
    QString failRegionOnce;

    void completeNext(const QString &messageType, const QJsonObject &payload,
                      bool ok = true, const QString &code = {}, const QString &message = {})
    {
        for (qsizetype i = 0; i < m_pending.size(); ++i) {
            mr::BackendReply *reply = m_pending.at(i);
            if (reply && reply->messageType() == messageType) {
                m_pending.removeAt(i);
                if (ok)
                    reply->succeed(payload);
                else
                    reply->fail(code, message);
                return;
            }
        }
        QFAIL(qPrintable(QStringLiteral("no pending reply for ") + messageType));
    }

    /// Answers every pending \a messageType with \a payload; returns how many.
    int completeEvery(const QString &messageType, const QJsonObject &payload)
    {
        // Taken out first: an answer may send the next request synchronously.
        QList<QPointer<mr::BackendReply>> due;
        for (qsizetype i = 0; i < m_pending.size();) {
            if (m_pending.at(i) && m_pending.at(i)->messageType() == messageType)
                due.append(m_pending.takeAt(i));
            else
                ++i;
        }
        for (const auto &reply : due) {
            if (reply)
                reply->succeed(payload);
        }
        return static_cast<int>(due.size());
    }

private:
    QJsonObject payloadFor(const QString &messageType) const
    {
        if (messageType == QLatin1String("GetStatus")) {
            // profile_status_label is not a contract field: protocolProfileStatus must
            // ignore it (audit 2026-12-02, X2-1).
            return QJsonObject{
                {QStringLiteral("capture"),
                 QJsonObject{{QStringLiteral("state"), m_captureState},
                             {QStringLiteral("npcap_installed"), true},
                             {QStringLiteral("ffxiv_running"), false},
                             {QStringLiteral("profile_status_label"), QStringLiteral("SYNTHETIC_ONLY")}}}};
        }
        if (messageType == QLatin1String("GetCurrentRun"))
            return QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
        if (messageType == QLatin1String("GetProtocolProfileStatus")) {
            return QJsonObject{{QStringLiteral("status"), m_profileStatus},
                               {QStringLiteral("status_label"), m_profileStatus}};
        }
        if (messageType == QLatin1String("GetCaptureValidationStatus"))
            return validationSnapshot(QStringLiteral("IDLE"));
        if (messageType == QLatin1String("GetDashboardStats")) {
            return QJsonObject{
                {QStringLiteral("attempt_count"), 0},
                {QStringLiteral("completed_count"), 0},
                {QStringLiteral("completion_rate"), QJsonValue::Null},
                {QStringLiteral("leave_rate"), QJsonValue::Null},
                {QStringLiteral("cancelled_count"), 0},
                {QStringLiteral("completed_last_7_days"), 0},
                {QStringLiteral("completed_last_30_days"), 0}};
        }
        if (messageType == QLatin1String("QueryRuns")) {
            return QJsonObject{
                {QStringLiteral("items"), QJsonArray{}},
                {QStringLiteral("page"), 1},
                {QStringLiteral("page_size"), 10},
                {QStringLiteral("total"), 0},
                {QStringLiteral("total_pages"), 0}};
        }
        if (messageType == QLatin1String("GetDungeonStats")
            || messageType == QLatin1String("GetJobStats")) {
            return QJsonObject{
                {QStringLiteral("items"), QJsonArray{}},
                {QStringLiteral("page"), 1},
                {QStringLiteral("page_size"), 200},
                {QStringLiteral("total"), 0},
                {QStringLiteral("total_pages"), 0}};
        }
        return QJsonObject{};
    }

    bool m_connected = false;
    bool m_autoRespond = true;
    int m_subscribeCalls = 0;
    QStringList m_seenMessages;
    QList<QJsonObject> m_seenPayloads;
    QList<QPointer<mr::BackendReply>> m_pending;
    QString m_syncFailureType;
    QString m_syncFailureCode = QStringLiteral("ERR_SYNC_TEST");
    QString m_syncFailureMessage = QString::fromUtf8("同步拒绝测试");
    QJsonObject m_syncFailureRef;
    QString m_profileStatus = QStringLiteral("UNVERIFIED");
    QString m_captureState = QStringLiteral("STOPPED");
};

QJsonObject validationSnapshot(const QString &state, const QString &reason)
{
    const bool active = state == QLatin1String("WAITING")
                        || state == QLatin1String("RECORDING")
                        || state == QLatin1String("STOPPING");
    const bool recording = state == QLatin1String("RECORDING")
                           || state == QLatin1String("STOPPING")
                           || state == QLatin1String("COMPLETED");
    QJsonObject status{
        {QStringLiteral("state"), state},
        {QStringLiteral("active"), active},
        {QStringLiteral("reason"), reason.isEmpty() ? state : reason},
        {QStringLiteral("message"), QString::fromUtf8("测试验证状态")},
        {QStringLiteral("session_id"), active || recording
                                          ? QJsonValue(QStringLiteral("validation-test"))
                                          : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("started_at_utc"), recording
                                              ? QJsonValue(QStringLiteral("2026-09-05T00:00:00.000Z"))
                                              : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("ended_at_utc"), state == QLatin1String("COMPLETED")
                                            ? QJsonValue(QStringLiteral("2026-09-05T00:05:00.000Z"))
                                            : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("message_count"), recording ? QJsonValue(12) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("marker_count"), recording ? QJsonValue(1) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("decode_error_count"), recording ? QJsonValue(0) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("queue_dropped"), recording ? QJsonValue(0) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("truncated"), false},
        {QStringLiteral("trace_path"), state == QLatin1String("COMPLETED")
                                          ? QJsonValue(QStringLiteral("D:/trace/session/trace.jsonl"))
                                          : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("sha256_path"), state == QLatin1String("COMPLETED")
                                           ? QJsonValue(QStringLiteral("D:/trace/session/trace.jsonl.sha256"))
                                           : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("sha256"), state == QLatin1String("COMPLETED")
                                      ? QJsonValue(QString(64, QLatin1Char('a')))
                                      : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("error_code"), QJsonValue(QJsonValue::Null)},
    };
    return status;
}

} // namespace
