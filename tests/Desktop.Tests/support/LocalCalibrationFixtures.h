// The 本机校准 tests' fixtures: synthetic timelines and capture snapshots, the Collector stand-in
// (CalibrationBackend), the card / dialog scene (CalibrationView) and the player-copy guard. Shared by
// CalibrationTests.cpp and CalibrationCardTests.cpp. Everything is in an anonymous namespace: each suite
// gets its own copy.
#pragma once

#include "PlayerVocabulary.h"
#include "QmlComponentTestSupport.h"
#include "AppController.h"
#include "AutomaticRecordingController.h"
#include "CalibrationController.h"
#include "CollectorRefusalTestSupport.h"
#include "CollectorText.h"
#include "CollectorTextTestSupport.h"
#include "IBackend.h"
#include "JobCatalog.h"
#include "MockBackend.h"
#include "MockBackendTestSupport.h"
#include "RoleCatalog.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>

#include <algorithm>
#include <functional>
#include <memory>

namespace {

/// One synthetic timeline event.
QJsonObject event(const QString &kind, qint64 tMs, const QString &label, bool asks)
{
    return {{QStringLiteral("event_id"), kind + QLatin1Char('-') + QString::number(tMs)},
            {QStringLiteral("kind"), kind},
            {QStringLiteral("at_utc"), QStringLiteral("2026-09-10T12:00:00.000Z")},
            {QStringLiteral("t_ms"), static_cast<double>(tMs)},
            {QStringLiteral("label"), label},
            {QStringLiteral("requires_confirmation"), asks}};
}

QJsonObject readyTimeline(bool asks = true)
{
    return {{QStringLiteral("state"), asks ? QStringLiteral("READY") : QStringLiteral("DONE")},
            {QStringLiteral("game_build"), QStringLiteral("2026.09.01.0000.0000")},
            {QStringLiteral("blockers"), QJsonArray{}},
            {QStringLiteral("progress"),
             QJsonObject{{QStringLiteral("finder_request_seen"), true},
                         {QStringLiteral("pop_seen"), true},
                         {QStringLiteral("zone_clusters"), 3},
                         {QStringLiteral("duty_entry_seen"), true},
                         {QStringLiteral("duty_exit_seen"), true}}},
            {QStringLiteral("events"),
             QJsonArray{event(QStringLiteral("login"), 0, QString::fromUtf8("登录进入游戏"), false),
                        event(QStringLiteral("finder_request"), 60000,
                              QString::fromUtf8("排本：练级迷宫"), asks),
                        event(QStringLiteral("pop"), 120000,
                              QString::fromUtf8("匹配弹窗：练级迷宫"), asks),
                        event(QStringLiteral("duty_enter"), 124000,
                              QString::fromUtf8("进入副本：沙斯塔夏溶洞"), asks),
                        event(QStringLiteral("duty_exit"), 214000,
                              QString::fromUtf8("离开副本"), asks)}}};
}

QJsonObject observingCalibration()
{
    return {{QStringLiteral("state"), QStringLiteral("OBSERVING")},
            {QStringLiteral("game_build"), QStringLiteral("2026.09.01.0000.0000")},
            {QStringLiteral("blockers"), QJsonArray{}},
            {QStringLiteral("progress"),
             QJsonObject{{QStringLiteral("finder_request_seen"), true},
                         {QStringLiteral("pop_seen"), false},
                         {QStringLiteral("zone_clusters"), 1},
                         {QStringLiteral("duty_entry_seen"), false},
                         {QStringLiteral("duty_exit_seen"), false}}},
            {QStringLiteral("events"), QJsonArray{}}};
}

/// observingCalibration() with these progress flags seen as well.
QJsonObject observingWithProgress(std::initializer_list<const char *> seen)
{
    QJsonObject calibration = observingCalibration();
    QJsonObject progress = calibration.value(QStringLiteral("progress")).toObject();
    for (const char *key : seen)
        progress.insert(QLatin1String(key), true);
    calibration.insert(QStringLiteral("progress"), progress);
    return calibration;
}

/// A capture status that carries \a calibration and nothing else.
QVariantMap captureWith(const QJsonObject &calibration)
{
    return QJsonObject{{QStringLiteral("calibration"), calibration}}.toVariantMap();
}

/// 对 for every row of readyTimeline() that asks.
QVariantMap allCorrectVerdicts()
{
    return {{QStringLiteral("finder_request-60000"), QStringLiteral("CORRECT")},
            {QStringLiteral("pop-120000"), QStringLiteral("CORRECT")},
            {QStringLiteral("duty_enter-124000"), QStringLiteral("CORRECT")},
            {QStringLiteral("duty_exit-214000"), QStringLiteral("CORRECT")}};
}

/// A backend that answers every message synchronously and records the order.
class CalibrationBackend final : public mr::IBackend
{
public:
    QStringList calls;
    QList<QJsonObject> payloads;
    QJsonObject capture{{QStringLiteral("ffxiv_running"), true},
                        {QStringLiteral("ffxiv_process_id"), 4242},
                        {QStringLiteral("profile_status"), QStringLiteral("UNSUPPORTED_BUILD")},
                        {QStringLiteral("state"), QStringLiteral("RUNNING")},
                        {QStringLiteral("npcap_installed"), true},
                        {QStringLiteral("silent_reason"), QStringLiteral("NONE")}};
    QString confirmErrorCode;
    /// DiscardCalibration is refused with this sentence when it is not empty.
    QString discardError;
    QJsonObject confirmResult{{QStringLiteral("profile_id"), QStringLiteral("cn.2026.09.01.local")},
                              {QStringLiteral("profile_path"), QStringLiteral("D:/x.json")},
                              {QStringLiteral("bound_in_session"), true}};

    QString backendName() const override { return QStringLiteral("mock"); }
    bool isConnected() const override { return true; }

    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        calls.append(type);
        payloads.append(payload);
        auto *reply = new mr::BackendReply(QString::number(calls.size()), type, this);
        if (type == QLatin1String("GetStatus")) {
            reply->succeed({{QStringLiteral("capture"), capture}});
        } else if (type == QLatin1String("GetCaptureStatus")) {
            reply->succeed(capture);
        } else if (type == QLatin1String("GetCaptureSettings")) {
            reply->succeed({{QStringLiteral("follow_game"), true},
                            {QStringLiteral("auto_calibration_enabled"), true}});
        } else if (type == QLatin1String("GetCaptureValidationStatus")) {
            reply->succeed({{QStringLiteral("active"), false}, {QStringLiteral("state"), QStringLiteral("IDLE")}});
        } else if (type == QLatin1String("ConfirmCalibration")) {
            if (confirmErrorCode.isEmpty())
                reply->succeed(confirmResult);
            else
                reply->fail(confirmErrorCode, QStringLiteral("draft voided"));
        } else if (type == QLatin1String("DiscardCalibration")) {
            if (discardError.isEmpty())
                reply->succeed({{QStringLiteral("state"), QStringLiteral("OBSERVING")}});
            else
                reply->fail(QStringLiteral("ERR_TEST"), discardError);
        } else {
            mrtest::answerUnmodelled(reply, type);
        }
        return reply;
    }

    int count(const char *type) const
    {
        return static_cast<int>(std::count(calls.begin(), calls.end(), QLatin1String(type)));
    }
    void emitCalibrationChanged()
    {
        Q_EMIT liveEvent({{QStringLiteral("kind"), QStringLiteral("calibration_changed")},
                          {QStringLiteral("event_type"), QStringLiteral("CalibrationChanged")},
                          {QStringLiteral("event_id"), QStringLiteral("calib-1")},
                          {QStringLiteral("sequence"), 1},
                          {QStringLiteral("calibration_state"), QStringLiteral("READY")},
                          {QStringLiteral("ready"), true}});
    }
};


using mrtest::findVisualItem;


/// The words the screenshot guard in main.cpp forbids on a player page, plus
/// the raw contract tokens no player-facing string may leak.
const QStringList &maintainerVocabulary()
{
    static const QStringList words = mrtest::maintainerWords() + QStringList{
        QStringLiteral("UNSUPPORTED_BUILD"), QStringLiteral("OBSERVING"), QStringLiteral("BLOCKED")};
    return words;
}

/// App's calibration card in a window \a width wide that grows with it, or App's calibration
/// dialog in a 720 x 640 window, opened. Context beyond App and ReduceMotion goes on engine first.
struct CalibrationView
{
    QQmlEngine engine; // before root: the window goes first
    std::unique_ptr<QObject> root;
    QQuickItem *card = nullptr;
    QObject *dialog = nullptr;
    QString errors;

    bool openCard(mr::AppController &app, int width)
    {
        if (!load(app, QStringLiteral(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: %1; height: card.implicitHeight + 32; visible: true
    color: Theme.surface
    CalibrationCard { id: card; x: 16; y: 16; width: parent.width - 32; height: implicitHeight }
})").arg(width).toUtf8()))
            return false;
        card = qobject_cast<QQuickItem *>(root->findChild<QObject *>(QStringLiteral("calibrationCard")));
        return card != nullptr;
    }

    bool openDialog(mr::AppController &app, const QByteArray &dialogItem = "CalibrationDialog { id: inner }")
    {
        if (!load(app, QByteArray(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 720; height: 640; visible: true
    )") + dialogItem + "\n}"))
            return false;
        dialog = root->findChild<QObject *>(QStringLiteral("calibrationDialog"));
        return dialog && QMetaObject::invokeMethod(dialog, "openDialog")
               && QTest::qWaitFor([this] { return dialog->property("visible").toBool(); });
    }

    QQuickItem *item(const QString &name) const { return findVisualItem(card, name); }
    QQuickItem *dialogContent() const
    {
        return qobject_cast<QQuickItem *>(dialog->property("contentItem").value<QObject *>());
    }
    QQuickWindow *window() const { return qobject_cast<QQuickWindow *>(root.get()); }

private:
    bool load(mr::AppController &app, const QByteArray &qml)
    {
        engine.rootContext()->setContextProperty(QStringLiteral("App"), &app);
        engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QQmlComponent component(&engine);
        component.setData(qml, QUrl());
        root.reset(component.create());
        errors = component.errorString();
        return root != nullptr;
    }
};

/// The dialog's verdict for one event. The third argument is the name a relabel carries;
/// CORRECT and WRONG never have one.
bool setVerdict(QObject *dialog, const QString &eventId, const QString &verdict)
{
    return QMetaObject::invokeMethod(dialog, "setVerdict", Q_ARG(QVariant, QVariant(eventId)),
                                     Q_ARG(QVariant, QVariant(verdict)), Q_ARG(QVariant, QVariant(QString())));
}


void verifyPlayerCopy(const QString &text)
{
    QVERIFY2(!text.isEmpty(), "projection produced no sentence at all");
    for (const QString &word : maintainerVocabulary()) {
        QVERIFY2(!text.contains(word, Qt::CaseInsensitive),
                 qPrintable(QStringLiteral("player copy leaks \"") + word
                            + QStringLiteral("\": ") + text));
    }
}

} // namespace
