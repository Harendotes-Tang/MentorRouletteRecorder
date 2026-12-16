// The 捕获诊断 page's test doubles and probes: the Collector stand-ins (CaptureBackend, UnreadableBackend)
// and the readers of the 链路 columns. Shared by CapturePageTests.cpp, CapturePathRecoveryTests.cpp,
// CaptureChainTests.cpp, CaptureParsePanelTests.cpp, CaptureHeroVerdictTests.cpp and
// CaptureAdapterCardsTests.cpp. Everything is in an anonymous namespace: each suite gets its own copy.
#pragma once

#include "CapturePageScene.h"
#include "CollectorRefusalTestSupport.h"
#include "QmlComponentTestSupport.h"
#include "IBackend.h"
#include "MockBackend.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QTest>

namespace {

using mrtest::findVisualItem;


using PageScene = CapturePageScene;


/// Answers GetStatus / GetCaptureStatus with one hand-written capture status;
/// everything else succeeds empty.
class CaptureBackend final : public mr::IBackend
{
public:
    QJsonObject capture;
    /// GetCaptureValidationStatus; no session by default.
    QJsonObject validation{{QStringLiteral("active"), false}};
    QJsonObject settings{{QStringLiteral("follow_game"), true}};
    /// ListCaptureAdapters when set.
    QJsonObject adapters;
    /// Further GetStatus members beside capture (warnings, warning_refs).
    QJsonObject extras;
    /// GetProtocolProfileStatus when set.
    QJsonObject profile;
    QHash<QString, int> counts;
    /// Every UpdateCaptureSettings payload, in order.
    QList<QJsonObject> writes;
    /// True: a write is merged into settings and answered with them, as the Collector
    /// answers. False (the default): answered with an empty object, a Collector that does
    /// not take the change, which aBlockedVerifiedBuildIsNotStartingToListen relies on.
    bool acceptWrites = false;
    bool refuseWrites = false;
    bool holdWrite = false;
    QPointer<mr::BackendReply> heldWrite;
    QJsonObject startPayload;

    QString backendName() const override { return QStringLiteral("mock"); }
    bool isConnected() const override { return true; }

    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        ++counts[type];
        if (type == QLatin1String("StartCapture"))
            startPayload = payload;
        auto *reply = new mr::BackendReply(type, type, this);
        if (type == QLatin1String("GetStatus")) {
            QJsonObject status = extras;
            status.insert(QStringLiteral("capture"), capture);
            reply->succeed(status);
        }
        else if (type == QLatin1String("GetCaptureStatus")) {
            reply->succeed(capture);
        }
        else if (type == QLatin1String("UpdateCaptureSettings")) {
            writes.append(payload);
            if (refuseWrites) {
                reply->fail(QStringLiteral("ERR_DB_BUSY"), QStringLiteral("settings busy"));
            } else if (!acceptWrites) {
                reply->succeed({});
            } else {
                for (auto it = payload.begin(); it != payload.end(); ++it)
                    settings.insert(it.key(), it.value());
                if (holdWrite)
                    heldWrite = reply;
                else
                    reply->succeed(settings);
            }
        }
        // Follow-the-game on and no validation session: the recording controller
        // can then reach its capture verdicts instead of waiting for a setting.
        else if (type == QLatin1String("GetCaptureSettings")) {
            reply->succeed(settings);
        } else if (type == QLatin1String("GetCaptureValidationStatus")) {
            reply->succeed(validation);
        } else if (type == QLatin1String("ListCaptureAdapters") && !adapters.isEmpty()) {
            reply->succeed(adapters);
        } else if (type == QLatin1String("GetProtocolProfileStatus") && !profile.isEmpty()) {
            reply->succeed(profile);
        } else {
            mrtest::answerUnmodelled(reply, type);
        }
        return reply;
    }
};

/// A Collector the Desktop cannot read (review K2-1): no pipe at all - not started yet,
/// refused to start, exited - or a pipe on which GetStatus fails. Either way nothing is
/// known about Npcap, and the page must not say it is missing.
class UnreadableBackend final : public mr::IBackend
{
public:
    bool connected = false;
    bool statusReadable = false;
    QJsonObject capture;

    QString backendName() const override { return QStringLiteral("ipc"); }
    bool isConnected() const override { return connected; }

    void setConnected(bool value)
    {
        connected = value;
        Q_EMIT connectionChanged();
    }

    mr::BackendReply *request(const QString &type, const QJsonObject & = {}) override
    {
        auto *reply = new mr::BackendReply(type, type, this);
        if (!connected) {
            reply->failUnsent(QStringLiteral("ERR_INTERNAL"), QStringLiteral("not connected"));
        } else if (type == QLatin1String("GetStatus") || type == QLatin1String("GetCaptureStatus")) {
            if (!statusReadable)
                reply->failTransport(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timed out"));
            else if (type == QLatin1String("GetStatus"))
                reply->succeed({{QStringLiteral("capture"), capture}});
            else
                reply->succeed(capture);
        } else if (type == QLatin1String("GetCaptureSettings")) {
            reply->succeed({{QStringLiteral("follow_game"), true}});
        } else if (type == QLatin1String("GetCaptureValidationStatus")) {
            reply->succeed({{QStringLiteral("active"), false}});
        } else {
            mrtest::answerUnmodelled(reply, type);
        }
        return reply;
    }
};


QString chainValue(const PageScene &scene, const char *key)
{
    return scene.text(QStringLiteral("captureChainValue_") + QLatin1String(key));
}

QString chainSub(const PageScene &scene, const char *key)
{
    return scene.text(QStringLiteral("captureChainSub_") + QLatin1String(key));
}

/// The 链路 summary is drawn in Theme.textSecondary while it is only waiting and
/// in Theme.orangeText when something is wrong. The sub lines of the four
/// columns are always Theme.textSecondary, so one of them names the wait tone
/// without this test having to reach into Theme.
bool summaryReadsAsWaiting(const PageScene &scene)
{
    auto *summary = scene.item(QStringLiteral("captureChainSummary"));
    auto *sub = scene.item(QStringLiteral("captureChainSub_game"));
    return summary && sub && summary->property("color") == sub->property("color");
}

} // namespace
