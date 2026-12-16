#pragma once

#include "CollectorRefusalTestSupport.h"
#include "IBackend.h"

#include <QPointer>
#include <QUuid>
#include <ranges>

namespace mrtest {

// An explicitly completed backend: these tests prove ownership and ordering,
// independent of the application shell, a QML engine, and process supervision.
class ControlledBackend final : public mr::IBackend
{
public:
    struct Call {
        QString type;
        QJsonObject payload;
        QPointer<mr::BackendReply> reply;
        /// The request_id the envelope would carry: the caller's, or a fresh
        /// one when it named none, as IpcBackend does.
        QString requestId;
    };
    QList<Call> calls;
    bool synchronous = false;
    bool reject = false;
    QJsonObject answer;

    QString backendName() const override { return QStringLiteral("controlled"); }
    bool isConnected() const override { return true; }
    mr::BackendReply *request(const QString &type, const QJsonObject &payload) override
    {
        auto *reply = new mr::BackendReply(QString::number(calls.size()), type, this);
        calls.append({.type=type, .payload=payload, .reply=reply, .requestId=QUuid::createUuid().toString(QUuid::WithoutBraces)});
        if (synchronous) {
            if (reject)
                reply->fail(QStringLiteral("ERR_TEST"), QStringLiteral("refused"));
            else
                answerUnmodelled(reply, type, answer);
        }
        return reply;
    }
    mr::BackendReply *requestWithId(const QString &type, const QJsonObject &payload,
                                    const QString &requestId) override
    {
        auto *reply = request(type, payload);
        if (!requestId.isEmpty())
            calls.last().requestId = requestId;
        return reply;
    }
    Call last(const QString &type) const
    {
        for (const auto & call : std::ranges::reverse_view(calls))
            if (call.type == type)
                return call;
        return {};
    }
    int count(const QString &type) const
    {
        int result = 0;
        for (const auto &call : calls)
            result += call.type == type;
        return result;
    }
};

} // namespace mrtest
