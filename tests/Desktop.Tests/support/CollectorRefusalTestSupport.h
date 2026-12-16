#pragma once

// ---------------------------------------------------------------------------
// How the real Collector answers a message type it does not know, for the fake
// backends of the Desktop suites.
//
// MessageDispatcher.UnknownMessageType (src/Collector/Ipc/MessageDispatcher.cs)
// refuses it with ERR_BAD_REQUEST, details {message_type}, field "message_type"
// and message_ref ipc.unknown_message_type - never with ERR_UNKNOWN_MESSAGE,
// which no Collector has sent. A fake that models an older Collector refuses
// that way (refuseUnknownMessageType). A fake that answers whatever it does not
// model answers only the contract's own request types, as before, and refuses
// any other one the way the Collector would (answerUnmodelled): a controller that
// sends a misspelled, renamed or removed type then fails in every suite instead
// of being answered with success (review R5, M6).
// ---------------------------------------------------------------------------

#include "CollectorText.h"
#include "IBackend.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QString>

namespace mrtest {

inline constexpr char kUnknownMessageTypeKey[] = "ipc.unknown_message_type";

/// Fails \a reply as the Collector refuses the message type \a type it does not know.
inline void refuseUnknownMessageType(mr::BackendReply *reply, const QString &type)
{
    if (!reply)
        return;
    const QJsonObject ref{{QStringLiteral("key"), QString::fromLatin1(kUnknownMessageTypeKey)}};
    reply->fail(QStringLiteral("ERR_BAD_REQUEST"),
                mr::collector_text::chinese(mr::collector_text::textRef(kUnknownMessageTypeKey)),
                QJsonObject{{QStringLiteral("message_type"), type}}, ref);
}

/// The request types of contracts/ipc-v1.schema.json ($defs/MessageType without the
/// Collector's own Event and Error). Read once; empty when the schema cannot be read,
/// which isContractRequestType() reports as a failure of every type.
inline const QSet<QString> &contractRequestTypes()
{
    static const QSet<QString> types = [] {
        QSet<QString> out;
        QFile schema(QStringLiteral(MR_SOURCE_DIR "/contracts/ipc-v1.schema.json"));
        if (!schema.open(QIODevice::ReadOnly))
            return out;
        const QJsonArray values = QJsonDocument::fromJson(schema.readAll()).object()
                                      .value(QStringLiteral("$defs")).toObject()
                                      .value(QStringLiteral("MessageType")).toObject()
                                      .value(QStringLiteral("enum")).toArray();
        for (const auto &value : values)
            out.insert(value.toString());
        out.remove(QStringLiteral("Event"));
        out.remove(QStringLiteral("Error"));
        return out;
    }();
    return types;
}

/// True when \a type is a request the contract declares.
inline bool isContractRequestType(const QString &type)
{
    return contractRequestTypes().contains(type);
}

/// What a fake answers for a request it does not model: \a answer for a contract
/// request type, the Collector's refusal for any other.
inline void answerUnmodelled(mr::BackendReply *reply, const QString &type, const QJsonObject &answer = {})
{
    if (!reply)
        return;
    if (isContractRequestType(type))
        reply->succeed(answer);
    else
        refuseUnknownMessageType(reply, type);
}

} // namespace mrtest
