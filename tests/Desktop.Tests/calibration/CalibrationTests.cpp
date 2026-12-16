// ---------------------------------------------------------------------------
// tst_calibration - 本机校准, desktop half.
//
// What it pins:
//   * the four projections a player reads out of $defs/CalibrationStatus, in
//     their own words - and that none of them uses maintainer vocabulary;
//   * the dialog's rule that every event needing a verdict has to have one
//     before 核对并启用 can be pressed;
//   * that an all-CORRECT confirmation sends exactly the payload shape of
//     tests/Fixtures/ipc-requests/ConfirmCalibration.json;
//   * that one WRONG shows the "再打一把" sentence instead of an error code;
//   * that a calibration_changed live event costs exactly one GetCaptureStatus
//     and never a run query, a statistics refresh or an announcement;
//   * that the 自动校准 and 共享校准 switches reach the Collector.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "PlayerVocabulary.h"
#include "TestFonts.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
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
#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <QTimer>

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

/// Keeps \a frame as \a name in MR_CALIBRATION_EVIDENCE_DIR when that is set, like the other
/// calibration suites' screenshots; without it nothing is written.
void saveEvidence(const QImage &frame, const QString &name)
{
    const QString directory = qEnvironmentVariable("MR_CALIBRATION_EVIDENCE_DIR");
    if (directory.isEmpty())
        return;
    QVERIFY(QDir().mkpath(directory));
    const QString path = QDir(directory).filePath(name);
    QVERIFY2(frame.save(path), qPrintable(path));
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

namespace {
class CalibrationTests : public QObject
{
    Q_OBJECT

private:
    static void chooseRouletteWithMouse(QQuickWindow *window, QQuickItem *choice, QObject *dialog, QQuickItem *right, QQuickItem *wrong)
    {
        // The same with the mouse, through the open list: a pick there must not leave the box
        // showing it once the answer has moved on.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          choice->mapToScene(QPointF(choice->width() / 2, choice->height() / 2)).toPoint());
        auto *popup = choice->property("popup").value<QObject *>();
        QVERIFY(popup);
        QTRY_VERIFY(popup->property("opened").toBool());
        auto *list = qobject_cast<QQuickItem *>(popup->property("contentItem").value<QObject *>());
        QVERIFY(list);
        QQuickItem *row = nullptr;
        QTRY_VERIFY(QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row),
                                              Q_ARG(int, 1)) && row);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          row->mapToScene(QPointF(row->width() / 2, row->height() / 2)).toPoint());
        QTRY_COMPARE(choice->property("currentIndex").toInt(), 1);
        QTRY_COMPARE(dialog->property("verdicts").toMap().value(QStringLiteral("pop-120000")).toMap()
                         .value(QStringLiteral("roulette_name")).toString(), QString::fromUtf8("满级迷宫"));
        QVERIFY(QMetaObject::invokeMethod(right, "clicked"));
        QTRY_VERIFY(!choice->isVisible());
        QVERIFY(QMetaObject::invokeMethod(wrong, "clicked"));
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQmlComponents());
    }

    // -- projections --------------------------------------------------------

    void observingExplainsWhatToPlayAndShowsProgress()
    {
        CalibrationBackend backend;
        backend.capture.insert(QStringLiteral("calibration"), observingCalibration());
        mr::AutomaticRecordingController recording(&backend);
        QSignalSpy alerts(&recording, &mr::AutomaticRecordingController::incidentRaised);
        recording.refresh();

        QCOMPARE(recording.state(), QStringLiteral("calibrating"));
        QVERIFY(recording.attention());
        // Calibration is not an incident: no modal, nothing to acknowledge.
        QVERIFY(!recording.blocked());
        QVERIFY(!recording.pendingAlert());
        QCOMPARE(alerts.count(), 0);
        QVERIFY(recording.message().contains(QString::fromUtf8("正在校准当前游戏版本")));
        QVERIFY(recording.message().contains(QString::fromUtf8("照常完成随机任务")));
        QVERIFY(recording.message().contains(QString::fromUtf8("完成前暂时不能自动记录")));
        // Progress ticks belong to the calibration card, not to a sentence that is
        // also squeezed into the dashboard's fixed-height card.
        QVERIFY(!recording.message().contains(QString::fromUtf8("已识别")));
        verifyPlayerCopy(recording.message());
    }

    void readyAsksForTheNumberOfEventsThatNeedAVerdict()
    {
        CalibrationBackend backend;
        backend.capture.insert(QStringLiteral("calibration"), readyTimeline());
        mr::AutomaticRecordingController recording(&backend);
        recording.refresh();

        QCOMPARE(recording.state(), QStringLiteral("calibration_ready"));
        QVERIFY(recording.attention());
        QVERIFY(!recording.blocked());
        QCOMPARE(recording.message(),
                 QString::fromUtf8("还差最后一步：核对 4 件事，就能开始自动记录。"));
        verifyPlayerCopy(recording.message());
    }

    void blockedRepeatsTheCollectorsOwnSentence()
    {
        const QString blocker = QString::fromUtf8(
            "这次游戏更新暂时无法自动校准。请等待软件更新，期间可以先手动记录。");
        CalibrationBackend backend;
        QJsonObject calibration = readyTimeline();
        calibration.insert(QStringLiteral("state"), QStringLiteral("BLOCKED"));
        calibration.insert(QStringLiteral("blockers"), QJsonArray{blocker,
            QString::fromUtf8("打完这把副本，离开后再回来。")});
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        mr::AutomaticRecordingController recording(&backend);
        recording.refresh();

        QCOMPARE(recording.state(), QStringLiteral("calibration_blocked"));
        QVERIFY(recording.message().startsWith(blocker));
        QVERIFY(recording.message().contains(QString::fromUtf8("捕获诊断")));
        // Only the first blocker; the rest belong on the card.
        QVERIFY(!recording.message().contains(QString::fromUtf8("打完这把副本")));
        verifyPlayerCopy(recording.message());
    }

    void doneListensAndSaysTheProfileWasCalibratedHere()
    {
        CalibrationBackend backend;
        QJsonObject calibration = readyTimeline(false);
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        backend.capture.insert(QStringLiteral("profile_status"), QStringLiteral("VERIFIED"));
        backend.capture.insert(QStringLiteral("profile_origin"), QStringLiteral("LOCAL_CALIBRATION"));
        mr::AutomaticRecordingController recording(&backend);
        recording.refresh();

        QCOMPARE(recording.state(), QStringLiteral("listening"));
        QVERIFY(!recording.attention());
        QVERIFY(recording.message().contains(QString::fromUtf8("自动记录已开启")));
        QVERIFY(recording.message().contains(QString::fromUtf8("本机校准")));
        verifyPlayerCopy(recording.message());
    }

    void anUnreadableInstallPathStillWinsOverCalibration()
    {
        CalibrationBackend backend;
        backend.capture.insert(QStringLiteral("calibration"), observingCalibration());
        backend.capture.insert(QStringLiteral("install_path_readable"), false);
        mr::AutomaticRecordingController recording(&backend);
        recording.refresh();

        QVERIFY(recording.blocked());
        QVERIFY(recording.message().contains(QString::fromUtf8("找不到游戏的安装位置")));
    }

    void aMissingNpcapStillWinsOverCalibration()
    {
        CalibrationBackend backend;
        backend.capture.insert(QStringLiteral("calibration"), observingCalibration());
        backend.capture.insert(QStringLiteral("npcap_installed"), false);
        mr::AutomaticRecordingController recording(&backend);
        recording.refresh();

        // Whatever the block says (the profile mismatch outranks Npcap in the
        // existing precedence), it must be a block, never the calibration copy.
        QVERIFY(recording.blocked());
        QVERIFY(!recording.calibrating());
        QVERIFY(!recording.message().contains(QString::fromUtf8("校准")));
    }

    void theRecordingPollHandsEveryCaptureSnapshotToTheCard()
    {
        // A progress tick does not change calibration.state, and nothing else refreshes
        // the capture status between events, so the two-second poll must feed the card
        // itself; otherwise a roulette that was seen still shows as a dash.
        CalibrationBackend backend;
        backend.capture.insert(QStringLiteral("calibration"), observingCalibration());
        mr::AutomaticRecordingController recording(&backend);
        mr::CalibrationController calibration;
        calibration.setBackend(&backend);
        QObject::connect(&recording, &mr::AutomaticRecordingController::captureObserved,
                         &calibration, [&calibration](const QVariantMap &capture) {
            calibration.refreshFromCaptureStatus(capture);
        });

        QCOMPARE(calibration.state(), QStringLiteral("IDLE"));
        recording.refresh();

        QCOMPARE(calibration.state(), QStringLiteral("OBSERVING"));
        QVERIFY(calibration.progress().value(QStringLiteral("finder_request_seen")).toBool());
    }

    // -- controller ---------------------------------------------------------

    void controllerProjectsTheTimelineInTimeOrderWithLocalClock()
    {
        CalibrationBackend backend;
        mr::CalibrationController controller;
        controller.setBackend(&backend);
        QJsonObject calibration = readyTimeline();
        // Deliberately out of order on the wire.
        QJsonArray shuffled{calibration.value(QStringLiteral("events")).toArray().at(3),
                            calibration.value(QStringLiteral("events")).toArray().at(0),
                            calibration.value(QStringLiteral("events")).toArray().at(4),
                            calibration.value(QStringLiteral("events")).toArray().at(1),
                            calibration.value(QStringLiteral("events")).toArray().at(2)};
        calibration.insert(QStringLiteral("events"), shuffled);
        controller.refreshFromCaptureStatus(captureWith(calibration));

        QCOMPARE(controller.state(), QStringLiteral("READY"));
        QCOMPARE(controller.confirmCount(), 4);
        QCOMPARE(controller.events().size(), 5);
        QStringList ids;
        const QVariantList events = controller.events();
        for (const auto &value : events) {
            ids.append(value.toMap().value(QStringLiteral("event_id")).toString());
            QVERIFY(!value.toMap().value(QStringLiteral("time_text")).toString().isEmpty());
        }
        QCOMPARE(ids, (QStringList{QStringLiteral("login-0"), QStringLiteral("finder_request-60000"),
                                   QStringLiteral("pop-120000"), QStringLiteral("duty_enter-124000"),
                                   QStringLiteral("duty_exit-214000")}));

        // A capture status with no calibration object is IDLE, not stale.
        controller.refreshFromCaptureStatus(QVariantMap{});
        QCOMPARE(controller.state(), QStringLiteral("IDLE"));
        QCOMPARE(controller.confirmCount(), 0);
        QVERIFY(controller.events().isEmpty());
    }

    // The latest queue request before a pop or a duty entry may be from an earlier local
    // day: such a line carries its date (「11-02 23:48」); today's lines keep the time alone.
    void aTimelineLineFromAnotherDayCarriesItsDate()
    {
        mr::CalibrationController controller;
        // Local noon today and 23:48 the evening before: neither is near midnight.
        const QDateTime noon(QDate::currentDate(), QTime(12, 0));
        const QDateTime lastEvening(QDate::currentDate().addDays(-1), QTime(23, 48));
        const QJsonArray wire = readyTimeline().value(QStringLiteral("events")).toArray();
        QJsonObject queued = wire.at(1).toObject();
        queued.insert(QStringLiteral("at_utc"), lastEvening.toUTC().toString(Qt::ISODateWithMs));
        QJsonObject pop = wire.at(2).toObject();
        pop.insert(QStringLiteral("at_utc"), noon.toUTC().toString(Qt::ISODateWithMs));
        QJsonObject calibration = readyTimeline();
        calibration.insert(QStringLiteral("events"), QJsonArray{pop, queued});
        controller.refreshFromCaptureStatus(captureWith(calibration));

        QCOMPARE(controller.events().size(), 2);
        const QVariantMap first = controller.events().at(0).toMap();
        const QVariantMap second = controller.events().at(1).toMap();
        QCOMPARE(first.value(QStringLiteral("event_id")).toString(), queued.value(QStringLiteral("event_id")).toString());
        QCOMPARE(first.value(QStringLiteral("time_text")).toString(), lastEvening.toString(QStringLiteral("MM-dd HH:mm")));
        QVERIFY(first.value(QStringLiteral("time_text")).toString().endsWith(QStringLiteral(" 23:48")));
        QCOMPARE(second.value(QStringLiteral("time_text")).toString(), QStringLiteral("12:00"));
    }

    void allCorrectSendsTheCommittedPayloadShape()
    {
        CalibrationBackend backend;
        mr::CalibrationController controller;
        controller.setBackend(&backend);
        controller.refreshFromCaptureStatus(captureWith(readyTimeline()));

        QSignalSpy confirmed(&controller, &mr::CalibrationController::confirmed);
        QVariantMap verdicts;
        const QVariantList events = controller.events();
        for (const auto &value : events) {
            const auto entry = value.toMap();
            if (entry.value(QStringLiteral("requires_confirmation")).toBool())
                verdicts.insert(entry.value(QStringLiteral("event_id")).toString(),
                                QStringLiteral("CORRECT"));
        }
        controller.confirm(verdicts);
        QCOMPARE(confirmed.size(), 1);
        QCOMPARE(confirmed.first().at(0).toString(), QStringLiteral("cn.2026.09.01.local"));
        QVERIFY(confirmed.first().at(1).toBool());
        QVERIFY(controller.error().isEmpty());

        QCOMPARE(backend.count("ConfirmCalibration"), 1);
        const QJsonObject sent = backend.payloads.last();
        QCOMPARE(sent.keys(), QStringList{QStringLiteral("verdicts")});
        const QJsonArray rows = sent.value(QStringLiteral("verdicts")).toArray();
        QCOMPARE(rows.size(), 4);
        const QStringList expected{QStringLiteral("finder_request-60000"), QStringLiteral("pop-120000"),
                                   QStringLiteral("duty_enter-124000"), QStringLiteral("duty_exit-214000")};
        for (int index = 0; index < rows.size(); ++index) {
            const QJsonObject row = rows.at(index).toObject();
            QCOMPARE(row.keys(), (QStringList{QStringLiteral("event_id"), QStringLiteral("verdict")}));
            QCOMPARE(row.value(QStringLiteral("event_id")).toString(), expected.at(index));
            QCOMPARE(row.value(QStringLiteral("verdict")).toString(), QStringLiteral("CORRECT"));
        }
    }

    void anIncompleteVerdictSetIsNeverSent()
    {
        CalibrationBackend backend;
        mr::CalibrationController controller;
        controller.setBackend(&backend);
        controller.refreshFromCaptureStatus(captureWith(readyTimeline()));

        controller.confirm({{QStringLiteral("pop-120000"), QStringLiteral("CORRECT")}});
        QCOMPARE(backend.count("ConfirmCalibration"), 0);
        QVERIFY(!controller.error().isEmpty());
        verifyPlayerCopy(controller.error());
    }

    void aRejectedDraftIsExplainedInPlainWords()
    {
        CalibrationBackend backend;
        backend.confirmErrorCode = QStringLiteral("ERR_CALIBRATION_REJECTED");
        mr::CalibrationController controller;
        controller.setBackend(&backend);
        controller.refreshFromCaptureStatus(captureWith(readyTimeline()));

        QSignalSpy rejected(&controller, &mr::CalibrationController::rejected);
        QVariantMap verdicts{{QStringLiteral("finder_request-60000"), QStringLiteral("CORRECT")},
                             {QStringLiteral("pop-120000"), QStringLiteral("WRONG")},
                             {QStringLiteral("duty_enter-124000"), QStringLiteral("CORRECT")},
                             {QStringLiteral("duty_exit-214000"), QStringLiteral("CORRECT")}};
        controller.confirm(verdicts);
        QCOMPARE(rejected.size(), 1);
        QCOMPARE(controller.error(),
                 QString::fromUtf8("有内容与你的实际游戏情况不符，本次校准需要重来。请照常完成随机任务，之后会再次提醒你核对。"));
        verifyPlayerCopy(controller.error());
        QVERIFY(!controller.busy());
        // The WRONG verdict travelled verbatim.
        const QJsonArray rows = backend.payloads.last().value(QStringLiteral("verdicts")).toArray();
        QCOMPARE(rows.at(1).toObject().value(QStringLiteral("verdict")).toString(),
                 QStringLiteral("WRONG"));
    }

    // Review I4-2: a refusal or a failed request speaks of the state it happened in. It used to
    // stay on the card - and in a freshly opened 核对 dialog - through the next draft, a finished
    // calibration and another game build.
    void aRefusalDoesNotOutliveItsState()
    {
        CalibrationBackend backend;
        backend.confirmErrorCode = QStringLiteral("ERR_INTERNAL");
        mr::CalibrationController controller;
        controller.setBackend(&backend);
        controller.refreshFromCaptureStatus(captureWith(readyTimeline()));
        controller.confirm(allCorrectVerdicts());
        QCOMPARE(backend.count("ConfirmCalibration"), 1);
        QVERIFY(!controller.error().isEmpty());

        // The same draft read again: the failure still applies to it, and a retry is up to the player.
        controller.refreshFromCaptureStatus(captureWith(readyTimeline()));
        QVERIFY(!controller.error().isEmpty());

        // Finished after all: there is nothing left to retry.
        controller.refreshFromCaptureStatus(captureWith(readyTimeline(false)));
        QCOMPARE(controller.state(), QStringLiteral("DONE"));
        QVERIFY2(controller.error().isEmpty(), qPrintable(controller.error()));
    }

    void aRejectedDraftKeepsItsSentenceOnlyUntilTheNextDraft()
    {
        CalibrationBackend backend;
        backend.confirmErrorCode = QStringLiteral("ERR_CALIBRATION_REJECTED");
        mr::CalibrationController controller;
        controller.setBackend(&backend);
        controller.refreshFromCaptureStatus(captureWith(readyTimeline()));
        controller.confirm(allCorrectVerdicts());
        const QString rejected = mr::CalibrationController::rejectedMessage();
        QCOMPARE(controller.error(), rejected);

        // Observing again is what the rejection leads to, and the sentence says why.
        controller.refreshFromCaptureStatus(captureWith(observingCalibration()));
        QCOMPARE(controller.state(), QStringLiteral("OBSERVING"));
        QCOMPARE(controller.error(), rejected);
        QJsonObject waiting = observingCalibration();
        waiting.insert(QStringLiteral("state"), QStringLiteral("WAITING"));
        controller.refreshFromCaptureStatus(captureWith(waiting));
        QCOMPARE(controller.state(), QStringLiteral("WAITING"));
        QCOMPARE(controller.error(), rejected);

        // The next draft is a new question: the old answer must not greet it.
        controller.refreshFromCaptureStatus(captureWith(readyTimeline()));
        QCOMPARE(controller.state(), QStringLiteral("READY"));
        QVERIFY2(controller.error().isEmpty(), qPrintable(controller.error()));
    }

    void anotherGameBuildDropsTheRefusal()
    {
        CalibrationBackend backend;
        backend.confirmErrorCode = QStringLiteral("ERR_INTERNAL");
        mr::CalibrationController controller;
        controller.setBackend(&backend);
        controller.refreshFromCaptureStatus(captureWith(readyTimeline()));
        controller.confirm(allCorrectVerdicts());
        QVERIFY(!controller.error().isEmpty());

        QJsonObject patched = readyTimeline();
        patched.insert(QStringLiteral("game_build"), QStringLiteral("2026.10.01.0000.0000"));
        controller.refreshFromCaptureStatus(captureWith(patched));
        QCOMPARE(controller.state(), QStringLiteral("READY"));
        QVERIFY2(controller.error().isEmpty(), qPrintable(controller.error()));
    }

    void discardAsksToObserveAgain()
    {
        CalibrationBackend backend;
        mr::CalibrationController controller;
        controller.setBackend(&backend);
        controller.refreshFromCaptureStatus(captureWith(readyTimeline()));
        QVERIFY(controller.confirmCount() > 0);
        controller.discard();
        QCOMPARE(backend.count("DiscardCalibration"), 1);
        QCOMPARE(backend.payloads.last(), QJsonObject{});
        QCOMPARE(controller.state(), QStringLiteral("OBSERVING"));
        // Nothing of the discarded draft may linger on the card.
        QVERIFY(controller.events().isEmpty());
        QVERIFY(controller.blockers().isEmpty());
        QVERIFY(controller.progress().isEmpty());
        QCOMPARE(controller.confirmCount(), 0);
    }

    // -- live event ---------------------------------------------------------

    void calibrationChangedCostsExactlyOneCaptureStatusRead()
    {
        CalibrationBackend backend;
        backend.capture.insert(QStringLiteral("calibration"), observingCalibration());
        mr::AppController app(&backend, nullptr);
        // Let the constructor's own refreshAll and the automatic-recording
        // controller's first observation drain before anything is counted.
        QTest::qWait(80);
        backend.calls.clear();
        backend.payloads.clear();
        backend.capture.insert(QStringLiteral("calibration"), readyTimeline());

        backend.emitCalibrationChanged();
        QTRY_COMPARE(backend.count("GetCaptureStatus"), 1);
        QCoreApplication::processEvents();

        QCOMPARE(backend.count("GetCaptureStatus"), 1);
        QCOMPARE(backend.count("QueryRuns"), 0);
        QCOMPARE(backend.count("GetDashboardStats"), 0);
        QCOMPARE(backend.count("GetCurrentRun"), 0);
        QCOMPARE(backend.count("GetStatus"), 0);
        QCOMPARE(app.calibration()->state(), QStringLiteral("READY"));
        QCOMPARE(app.calibration()->confirmCount(), 4);
    }

    // -- QML ----------------------------------------------------------------

    void aLongTimelineScrollsAndKeepsTheConfirmButtonInsideTheWindow()
    {
        // Real machine, 1.2.3: a morning of logins, zone changes and five queues made a timeline
        // taller than the window, and the dialog grew with it - 以后再说 / 核对并启用 ended up
        // below the bottom edge, so the calibration could be neither confirmed nor postponed.
        CalibrationBackend backend;
        QJsonObject calibration = readyTimeline();
        QJsonArray events = calibration.value(QStringLiteral("events")).toArray();
        for (int i = 0; i < 40; ++i)
            events.append(::event(QStringLiteral("zone"), 300000 + (i * 1000), QString::fromUtf8("换区"), false));
        calibration.insert(QStringLiteral("events"), events);
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("READY"));

        CalibrationView view;
        QVERIFY2(view.openDialog(app, "CalibrationDialog { id: inner; anchors.centerIn: parent }"),
                 qPrintable(view.errors));
        auto *dialog = view.dialog;

        auto *confirm = dialog->findChild<QQuickItem *>(QStringLiteral("calibrationDialogConfirm"));
        QVERIFY(confirm);
        QTRY_VERIFY(confirm->height() > 0);
        // The popup lays its content out after it opens, so the position is waited for.
        QTRY_VERIFY2(confirm->mapToScene(QPointF(0, confirm->height())).y() <= 640.0,
                     qPrintable(QStringLiteral("confirm button bottom at %1, dialog height %2")
                                    .arg(confirm->mapToScene(QPointF(0, confirm->height())).y())
                                    .arg(dialog->property("height").toReal())));
        QVERIFY(dialog->property("height").toReal() <= 640.0);

        auto *timeline = dialog->findChild<QQuickItem *>(QStringLiteral("calibrationDialogTimelineView"));
        QVERIFY(timeline);
        QVERIFY(timeline->property("contentHeight").toReal() > timeline->height());
    }

    void dialogEnablesConfirmOnlyAfterEveryVerdictAndSendsThemAll()
    {
        mr::MockBackend backend;
        backend.setCalibrationFixture(QStringLiteral("ready"));
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->confirmCount(), 4);

        CalibrationView view;
        QVERIFY2(view.openDialog(app), qPrintable(view.errors));
        auto *dialog = view.dialog;

        auto *confirm = dialog->findChild<QObject *>(QStringLiteral("calibrationDialogConfirm"));
        QVERIFY(confirm);
        QVERIFY(!confirm->property("enabled").toBool());

        // The login row is a time reference only: no buttons, and no verdict.
        auto *content = view.dialogContent();
        QVERIFY(content);
        QVERIFY(findVisualItem(content, QStringLiteral("calibrationEvent_login-0")));
        QVERIFY(!findVisualItem(content, QStringLiteral("calibrationVerdict_login-0")));

        const QStringList required{QStringLiteral("finder_request-60000"), QStringLiteral("pop-120000"),
                                   QStringLiteral("duty_enter-124000"), QStringLiteral("duty_exit-214000")};
        for (int index = 0; index < required.size(); ++index) {
            QVERIFY2(findVisualItem(content, QStringLiteral("calibrationVerdict_") + required.at(index)),
                     qPrintable(required.at(index)));
            QVERIFY(setVerdict(dialog, required.at(index), QStringLiteral("CORRECT")));
            // Enabled only once the last one is answered.
            QCOMPARE(confirm->property("enabled").toBool(), index == required.size() - 1);
        }

        QSignalSpy confirmedSpy(app.calibration(), &mr::CalibrationController::confirmed);
        QVERIFY(QMetaObject::invokeMethod(dialog, "submit"));
        QTRY_COMPARE(confirmedSpy.size(), 1);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(backend.calibrationFixture(), QStringLiteral("done"));
        QTRY_COMPARE(app.captureStatus().value(QStringLiteral("profile_status")).toString(),
                     QStringLiteral("VERIFIED"));
    }

    // Review K2-3: 错 on a row that carries a roulette id records RELABEL with no name yet. The
    // 你当时排的是 box used to show the first roulette as if it had been chosen, 核对并启用 stayed
    // disabled with no word why, and picking the roulette on show changed nothing.
    void aWrongRouletteNameAsksForTheRightOneInsteadOfShowingTheFirst()
    {
        CalibrationBackend backend;
        QJsonObject calibration = readyTimeline();
        QJsonArray events = calibration.value(QStringLiteral("events")).toArray();
        QJsonObject pop = events.at(2).toObject();
        QCOMPARE(pop.value(QStringLiteral("event_id")).toString(), QStringLiteral("pop-120000"));
        pop.insert(QStringLiteral("roulette_id"), 2);
        events.replace(2, pop);
        calibration.insert(QStringLiteral("events"), events);
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("READY"));

        // The open list draws its rows with StyledComboBox's delegate, which reads these two.
        mr::JobCatalog jobs;
        mr::RoleCatalog roles;
        CalibrationView view;
        view.engine.rootContext()->setContextProperty(QStringLiteral("Jobs"), &jobs);
        view.engine.rootContext()->setContextProperty(QStringLiteral("Roles"), &roles);
        QVERIFY2(view.openDialog(app), qPrintable(view.errors));
        auto *window = view.window();
        QVERIFY(window);
        auto *dialog = view.dialog;
        auto *content = view.dialogContent();
        QVERIFY(content);

        for (const QString &id : {QStringLiteral("finder_request-60000"), QStringLiteral("duty_enter-124000"),
                                  QStringLiteral("duty_exit-214000")}) {
            QVERIFY(setVerdict(dialog, id, QStringLiteral("CORRECT")));
        }
        auto *confirm = findVisualItem(content, QStringLiteral("calibrationDialogConfirm"));
        auto *right = findVisualItem(content, QStringLiteral("calibrationVerdictCorrect_pop-120000"));
        auto *wrong = findVisualItem(content, QStringLiteral("calibrationVerdictWrong_pop-120000"));
        auto *choice = findVisualItem(content, QStringLiteral("calibrationRelabelChoice_pop-120000"));
        auto *hint = findVisualItem(content, QStringLiteral("calibrationDialogNameHint"));
        QVERIFY(confirm && right && wrong && choice);
        QVERIFY(hint);
        QVERIFY(!hint->isVisible());

        const QString placeholder = QString::fromUtf8("请选择…");
        const auto expectNameAsked = [&] {
            QTRY_VERIFY(choice->isVisible());
            QCOMPARE(choice->property("currentIndex").toInt(), -1);
            QCOMPARE(choice->property("displayText").toString(), placeholder);
            QVERIFY(!confirm->property("enabled").toBool());
            QTRY_VERIFY(hint->isVisible());
            QVERIFY(hint->property("text").toString().contains(QString::fromUtf8("你当时排的是")));
        };

        QVERIFY(QMetaObject::invokeMethod(wrong, "clicked"));
        expectNameAsked();
        if (QTest::currentTestFailed())
            return;

        // A player picks the first roulette - the very one the box used to show - with the keyboard.
        choice->forceActiveFocus();
        QTRY_VERIFY(choice->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_COMPARE(choice->property("currentIndex").toInt(), 0);
        const QVariantMap verdicts = dialog->property("verdicts").toMap();
        const QVariantMap answer = verdicts.value(QStringLiteral("pop-120000")).toMap();
        QCOMPARE(answer.value(QStringLiteral("verdict")).toString(), QStringLiteral("RELABEL"));
        QCOMPARE(answer.value(QStringLiteral("roulette_name")).toString(), QString::fromUtf8("顶级迷宫"));
        QTRY_VERIFY(confirm->property("enabled").toBool());
        QVERIFY(!hint->isVisible());

        // 对 and then 错 again asks again, rather than showing the earlier choice as made.
        QVERIFY(QMetaObject::invokeMethod(right, "clicked"));
        QTRY_VERIFY(!choice->isVisible());
        QVERIFY(QMetaObject::invokeMethod(wrong, "clicked"));
        expectNameAsked();
        if (QTest::currentTestFailed())
            return;

        chooseRouletteWithMouse(window, choice, dialog, right, wrong);
        QVERIFY(!QTest::currentTestFailed());
        expectNameAsked();
    }

    // Review 2026-12-16: the 核对 window opened with the line a failed 清空校准进度 had left on
    // the card. It says what its own answer brought, and nothing from before it opened.
    void theDialogLeavesTheCardsFailureOnTheCard()
    {
        CalibrationBackend backend;
        backend.capture.insert(QStringLiteral("calibration"), readyTimeline());
        backend.discardError = QString::fromUtf8("清空失败的测试原因");
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("READY"));
        app.calibration()->discard();
        QTRY_VERIFY(!app.calibration()->busy());
        QVERIFY(!app.calibration()->error().isEmpty());

        CalibrationView view;
        QVERIFY2(view.openDialog(app), qPrintable(view.errors));
        auto *notice = findVisualItem(view.dialogContent(), QStringLiteral("calibrationDialogNotice"));
        QVERIFY(notice);
        QVERIFY2(!notice->isVisible(), qPrintable(notice->property("text").toString()));

        // A failure of the answer sent from this window is said here.
        backend.confirmErrorCode = QStringLiteral("ERR_INTERNAL");
        const QVariantMap verdicts = allCorrectVerdicts();
        for (auto it = verdicts.cbegin(); it != verdicts.cend(); ++it)
            QVERIFY(setVerdict(view.dialog, it.key(), it.value().toString()));
        QVERIFY(QMetaObject::invokeMethod(view.dialog, "submit"));
        QTRY_VERIFY(notice->isVisible());
        QCOMPARE(notice->property("text").toString(), app.calibration()->error());
        QVERIFY(view.dialog->property("visible").toBool());
    }

    void dialogShowsThePlainRejectionSentenceAndCloses()
    {
        mr::MockBackend backend;
        backend.setCalibrationFixture(QStringLiteral("ready"));
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->confirmCount(), 4);

        CalibrationView view;
        QVERIFY2(view.openDialog(app), qPrintable(view.errors));
        auto *dialog = view.dialog;

        for (const QString &id : {QStringLiteral("finder_request-60000"), QStringLiteral("pop-120000"),
                                  QStringLiteral("duty_enter-124000"), QStringLiteral("duty_exit-214000")}) {
            QVERIFY(setVerdict(dialog, id, id == QLatin1String("duty_enter-124000")
                                               ? QStringLiteral("WRONG") : QStringLiteral("CORRECT")));
        }
        QSignalSpy rejected(app.calibration(), &mr::CalibrationController::rejected);
        QVERIFY(QMetaObject::invokeMethod(dialog, "submit"));
        QTRY_COMPARE(rejected.size(), 1);

        const QString expected = QString::fromUtf8(
            "有内容与你的实际游戏情况不符，本次校准需要重来。请照常完成随机任务，之后会再次提醒你核对。");
        QCOMPARE(dialog->property("noticeText").toString(), expected);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        // Voided draft: the Collector observes again, so the user can play on.
        QCOMPARE(backend.calibrationFixture(), QStringLiteral("observing"));
    }

    // CS3b-X2: ConfirmCalibration answers bound_in_session false when the new
    // profile cannot take over right away - a run is in flight - and the dialog
    // closed as if it had. The player is told when it does take over.
    void aProfileThatTakesOverAfterTheCurrentRunSaysSo()
    {
        for (const bool bound : {false, true}) {
            CalibrationBackend backend;
            backend.capture.insert(QStringLiteral("calibration"), readyTimeline());
            backend.confirmResult.insert(QStringLiteral("bound_in_session"), bound);
            mr::AppController app(&backend, nullptr);
            QTRY_COMPARE(app.calibration()->state(), QStringLiteral("READY"));

            CalibrationView view;
            QVERIFY2(view.openDialog(app), qPrintable(view.errors));
            auto *dialog = view.dialog;
            for (const QString &id : {QStringLiteral("finder_request-60000"), QStringLiteral("pop-120000"),
                                      QStringLiteral("duty_enter-124000"), QStringLiteral("duty_exit-214000")}) {
                QVERIFY(setVerdict(dialog, id, QStringLiteral("CORRECT")));
            }
            QVERIFY(QMetaObject::invokeMethod(dialog, "submit"));
            QTRY_VERIFY(!dialog->property("visible").toBool());

            const QString later = QString::fromUtf8("从下一次副本开始使用");
            if (bound) {
                QVERIFY2(!app.toastMessage().contains(later), qPrintable(app.toastMessage()));
            } else {
                QVERIFY2(app.toastMessage().contains(later), qPrintable(app.toastMessage()));
                verifyPlayerCopy(app.toastMessage());
            }
        }
    }

    // CS3b-X1: a READY draft beside a profile that is already recording - a
    // queue-inferred one gaining the popup, a finished one gaining the job - is
    // an offer to improve the records, and recording does not wait for it. The
    // headline said 「…就能开始自动记录」 all the same.
    void aReadyOfferBesideARecordingProfileSaysRecordingIsRunning()
    {
        CalibrationBackend backend;
        QJsonObject calibration = readyTimeline();
        calibration.insert(QStringLiteral("local_profile_id"), QStringLiteral("cn.2026.09.01.0000.0000.local"));
        calibration.insert(QStringLiteral("blockers"), QJsonArray{QString::fromUtf8(
            "这份校准可以补上职业了：核对下面的时间线后，之后的记录会自动带上职业；核对之前记录照常进行。")});
        backend.capture.insert(QStringLiteral("profile_status"), QStringLiteral("VERIFIED"));
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("READY"));

        CalibrationView view;
        QVERIFY2(view.openCard(app, 720), qPrintable(view.errors));
        auto *headline = view.card->findChild<QObject *>(QStringLiteral("calibrationHeadline"));
        QVERIFY(headline);
        QTRY_VERIFY(headline->property("text").toString().contains(QString::fromUtf8("记录照常进行")));
        const QString offer = headline->property("text").toString();
        QVERIFY2(!offer.contains(QString::fromUtf8("就能开始自动记录")), qPrintable(offer));
        QVERIFY2(offer.contains(QStringLiteral("4")), qPrintable(offer));
        verifyPlayerCopy(offer);
        auto *confirm = view.item(QStringLiteral("calibrationConfirmButton"));
        QVERIFY(confirm && confirm->isVisible());

        // A first calibration, nothing in force: recording really starts on confirmation.
        calibration.remove(QStringLiteral("local_profile_id"));
        backend.capture.insert(QStringLiteral("profile_status"), QStringLiteral("UNSUPPORTED_BUILD"));
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        app.refreshStatus();
        QTRY_COMPARE(headline->property("text").toString(),
                     QString::fromUtf8("还差最后一步：核对 4 件事，就能开始自动记录。"));
    }

    void cardShowsProgressBlockersAndPlayerWording()
    {
        mr::MockBackend backend;
        backend.setCalibrationFixture(QStringLiteral("observing"));
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("OBSERVING"));

        CalibrationView view;
        QVERIFY2(view.openCard(app, 720), qPrintable(view.errors));
        auto *headline = view.card->findChild<QObject *>(QStringLiteral("calibrationHeadline"));
        QVERIFY(headline);
        verifyPlayerCopy(headline->property("text").toString());
        QCOMPARE(headline->property("text").toString(), QString::fromUtf8("正在校准当前游戏版本"));

        for (const QString &key : {QStringLiteral("finder_request_seen"), QStringLiteral("pop_seen"),
                                   QStringLiteral("duty_entry_seen"), QStringLiteral("duty_exit_seen")}) {
            QVERIFY2(view.item(QStringLiteral("calibrationProgress_") + key), qPrintable(key));
        }
        // 核对并启用 only exists once the draft is ready.
        auto *confirm = view.item(QStringLiteral("calibrationConfirmButton"));
        QVERIFY(confirm);
        QVERIFY(!confirm->isVisible());
        auto *discard = view.item(QStringLiteral("calibrationDiscardButton"));
        QVERIFY(discard);
        QVERIFY(discard->isVisible());

        backend.setCalibrationFixture(QStringLiteral("blocked"));
        app.refreshStatus();
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("BLOCKED"));
        QCOMPARE(app.calibration()->blockers().size(), 1);
        verifyPlayerCopy(app.calibration()->blockers().constFirst());
        QTRY_VERIFY(view.item(QStringLiteral("calibrationBlockers")));
    }

    // Audit 2026-12-06, K4-3: calibration armed while the game runs and no capture feeds it yet
    // (WAITING, or OBSERVING beside a capture still starting) is not "calibrating now"; the card
    // says what it waits for. K4-2: a DEGRADED capture runs and keeps recording, so it calibrates,
    // and the recording sentence gives the instruction instead of 正在连接游戏.
    void aCalibrationWithoutCaptureInputSaysItIsWaiting()
    {
        CalibrationBackend backend;
        QJsonObject calibration = observingCalibration();
        calibration.insert(QStringLiteral("state"), QStringLiteral("WAITING"));
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("WAITING"));

        CalibrationView view;
        QVERIFY2(view.openCard(app, 720), qPrintable(view.errors));
        auto *headline = view.item(QStringLiteral("calibrationHeadline"));
        auto *explanation = view.item(QStringLiteral("calibrationExplanation"));
        QVERIFY(headline && explanation);
        const QString waiting = QString::fromUtf8("等待游戏数据以开始校准");
        QTRY_COMPARE(headline->property("text").toString(), waiting);
        QCOMPARE(explanation->property("text").toString(),
                 QString::fromUtf8("正在等待接收游戏数据。开始校准后会显示下一步，校准完成前暂时不能自动记录。"));

        // OBSERVING beside a capture that is still starting waits the same way.
        calibration.insert(QStringLiteral("state"), QStringLiteral("OBSERVING"));
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        backend.capture.insert(QStringLiteral("state"), QStringLiteral("STARTING"));
        app.refreshStatus();
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("OBSERVING"));
        QTRY_COMPARE(app.captureStatus().value(QStringLiteral("state")).toString(), QStringLiteral("STARTING"));
        QCOMPARE(headline->property("text").toString(), waiting);

        backend.capture.insert(QStringLiteral("state"), QStringLiteral("DEGRADED"));
        app.refreshStatus();
        QTRY_COMPARE(headline->property("text").toString(), QString::fromUtf8("正在校准当前游戏版本"));
        QVERIFY(explanation->property("text").toString().contains(QString::fromUtf8("请照常完成一次随机任务")));
        app.recording()->refresh();
        QTRY_VERIFY2(app.recording()->message().contains(QString::fromUtf8("照常完成随机任务")),
                     qPrintable(app.recording()->message()));
        QVERIFY(!app.recording()->message().contains(QString::fromUtf8("正在连接游戏")));
        verifyPlayerCopy(headline->property("text").toString());
    }

    void retainedProgressDisplaysZoneLoadsWithoutInferringRelogin()
    {
        CalibrationBackend backend;
        QJsonObject calibration = observingWithProgress({"pop_seen", "duty_entry_seen"});
        const QString legacyBlocker = QString::fromUtf8("打完这把副本，离开后再回来。");
        calibration.insert(QStringLiteral("blockers"), QJsonArray{legacyBlocker});

        auto entry = ::event(QStringLiteral("duty_enter"), 5574991, QString::fromUtf8("进入副本"), true);
        entry.insert(QStringLiteral("at_utc"), QStringLiteral("2026-09-13T12:53:59.449Z"));
        auto login = ::event(QStringLiteral("login"), 1831870, QString::fromUtf8("登录进入游戏"), false);
        login.insert(QStringLiteral("at_utc"), QStringLiteral("2026-09-14T00:17:28.451Z"));
        auto olderLogin = ::event(QStringLiteral("login"), 5449216, QString::fromUtf8("登录进入游戏"), false);
        olderLogin.insert(QStringLiteral("at_utc"), QStringLiteral("2026-09-13T12:51:53.674Z"));
        auto invalidLogin = ::event(QStringLiteral("login"), 9999999, QString::fromUtf8("登录进入游戏"), false);
        invalidLogin.insert(QStringLiteral("at_utc"), QStringLiteral("invalid"));
        // Deliberately unordered, across midnight, with the session clock reset.
        calibration.insert(QStringLiteral("events"), QJsonArray{login, invalidLogin, entry, olderLogin});
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("OBSERVING"));

        CalibrationView view;
        QVERIFY2(view.openCard(app, 720), qPrintable(view.errors));
        auto *card = view.card;
        auto *context = view.item(QStringLiteral("calibrationProgressContext"));
        auto *times = view.item(QStringLiteral("calibrationEvidenceTimes"));
        auto *blocker = view.item(QStringLiteral("calibrationBlockerText"));
        QVERIFY(context);
        QVERIFY(times);
        QVERIFY(blocker);
        QVERIFY(context->property("text").toString().contains(QString::fromUtf8("已识别")));
        QVERIFY(context->property("text").toString().contains(QString::fromUtf8("不是当前游戏状态")));
        auto localStamp = [](const QJsonObject &value) {
            return QDateTime::fromString(value.value(QStringLiteral("at_utc")).toString(), Qt::ISODateWithMs)
                .toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        };
        QCOMPARE(times->property("text").toString(),
            QString::fromUtf8("最近检测到区域加载：%1\n最近检测到进本：%2").arg(localStamp(login), localStamp(entry)));
        QVERIFY(!blocker->property("text").toString().contains(QString::fromUtf8("重新登录")));
        QVERIFY(!blocker->property("text").toString().contains(QString::fromUtf8("打完这把副本")));
        verifyPlayerCopy(blocker->property("text").toString());
        for (const QString &key : {QStringLiteral("finder_request_seen"), QStringLiteral("pop_seen"),
                                  QStringLiteral("duty_entry_seen")}) {
            auto *row = view.item(QStringLiteral("calibrationProgressText_") + key);
            QVERIFY(row);
            QCOMPARE(row->property("text").toString(), QString::fromUtf8("已识别"));
        }
        const auto finishDuty = mrtest::textRef("calibration.blocker.finish_duty");
        QCOMPARE(app.calibration()->blockers(), QStringList{mr::collector_text::chinese(finishDuty)});
        QCOMPARE(app.calibration()->events().constFirst().toMap().value(QStringLiteral("label")).toString(),
                 QString::fromUtf8("检测到区域加载"));
        QCOMPARE(backend.count("DiscardCalibration"), 0);

        auto *window = view.window();
        QVERIFY(window);
        QTest::qWait(100);
        const QImage frame = window->grabWindow();
        QVERIFY(!frame.isNull());
        saveEvidence(frame, QStringLiteral("calibration-retained-progress.png"));

        // A newer entry updates the displayed time without changing the missing-exit guidance.
        // Entering and leaving a duty are zone loads too: after a duty, the most recent zone
        // load is the exit, not the load before the entry (audit 2026-12-06, K4-4).
        entry.insert(QStringLiteral("at_utc"), QStringLiteral("2026-09-14T00:30:00.000Z"));
        calibration.insert(QStringLiteral("events"), QJsonArray{entry, login});
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        app.refreshStatus();
        QTRY_COMPARE(times->property("text").toString(),
            QString::fromUtf8("最近检测到区域加载：%1\n最近检测到进本：%1").arg(localStamp(entry)));
        QVERIFY(view.item(QStringLiteral("calibrationBlockerText"))
            ->property("text").toString().contains(QString::fromUtf8("如果你已经出本")));
        auto leave = ::event(QStringLiteral("duty_exit"), 6574991, QString::fromUtf8("离开副本"), true);
        leave.insert(QStringLiteral("at_utc"), QStringLiteral("2026-09-14T00:45:00.000Z"));
        calibration.insert(QStringLiteral("events"), QJsonArray{entry, login, leave});
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        app.refreshStatus();
        QTRY_COMPARE(times->property("text").toString(),
            QString::fromUtf8("最近检测到区域加载：%1\n最近检测到进本：%2").arg(localStamp(leave), localStamp(entry)));

        // Older or empty snapshots do not leave the previous session's times on screen.
        calibration.insert(QStringLiteral("events"), QJsonArray{});
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        app.refreshStatus();
        QTRY_VERIFY(times->property("text").toString().isEmpty());
        QVERIFY(!times->isVisible());

        // Do not reinterpret an unrelated Collector failure as a missing exit.
        const QString otherBlocker = QString::fromUtf8("先登录进入游戏。");
        calibration.insert(QStringLiteral("blockers"), QJsonArray{otherBlocker});
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        app.refreshStatus();
        QTRY_COMPARE(view.item(QStringLiteral("calibrationBlockerText"))
            ->property("text").toString(), otherBlocker);

        // Capture faults still take precedence over instructions to play another duty.
        // A provisional profile can capture while calibration continues in the background.
        backend.capture.insert(QStringLiteral("profile_status"), QStringLiteral("VERIFIED"));
        backend.capture.insert(QStringLiteral("silent_reason"), QStringLiteral("MIDSTREAM"));
        backend.capture.insert(QStringLiteral("midstream_suspected"), true);
        app.refreshStatus();
        app.recording()->refresh();
        QTRY_VERIFY(card->property("captureSilent").toBool());
        QVERIFY(view.item(QStringLiteral("calibrationBlockerText"))
            ->property("text").toString().contains(QString::fromUtf8("暂时读不到游戏数据")));
        QCOMPARE(backend.count("DiscardCalibration"), 0);
    }

    void theMissingExitSentenceFollowsTheInterfaceLanguage()
    {
        const mrtest::MarkedLanguage language;
        const QVariantMap finishDuty = mrtest::textRef("calibration.blocker.finish_duty");
        const QVariantMap noLogin = mrtest::textRef("calibration.blocker.no_login");
        CalibrationBackend backend;
        QJsonObject calibration = observingWithProgress({"pop_seen", "duty_entry_seen"});
        calibration.insert(QStringLiteral("blockers"),
                           QJsonArray{mr::collector_text::chinese(finishDuty), mr::collector_text::chinese(noLogin)});
        calibration.insert(QStringLiteral("blocker_refs"),
                           QJsonArray{QJsonObject::fromVariantMap(finishDuty), QJsonObject::fromVariantMap(noLogin)});
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("OBSERVING"));
        QVERIFY(app.calibration()->blockers().constFirst().startsWith(QStringLiteral("[calibration.blocker.finish_duty]")));

        CalibrationView view;
        QVERIFY2(view.openCard(app, 720), qPrintable(view.errors));
        QStringList lines;
        QTRY_VERIFY(view.item(QStringLiteral("calibrationBlockerText")));
        const std::function<void(QQuickItem *)> collect = [&lines, &collect](QQuickItem *item) {
            if (item->objectName() == QLatin1String("calibrationBlockerText"))
                lines.append(item->property("text").toString());
            const QList<QQuickItem *> children = item->childItems();
            for (auto *child : children)
                collect(child);
        };
        QTRY_VERIFY((lines.clear(), collect(view.card), lines.size() == 2));
        QCOMPARE(lines.at(0), mrtest::marked("calibration.blocker.finish_duty", mr::collector_text::chinese(finishDuty)));
        QCOMPARE(lines.at(1), mrtest::marked("calibration.blocker.no_login", mr::collector_text::chinese(noLogin)));
    }

    void aRecordingProfileReadsAsProvisionalWhileTheGameIsClosed()
    {
        // Real machine, 1.2.1: after 清空校准进度 with the game closed the card said
        // "正在重新校准…完成前暂时不能自动记录" above a line saying recording works. WAITING is the
        // same calibration with no capture session under it; a named profile is still in force.
        CalibrationBackend backend;
        QJsonObject calibration = observingCalibration();
        calibration.insert(QStringLiteral("state"), QStringLiteral("WAITING"));
        calibration.insert(QStringLiteral("local_profile_id"), QStringLiteral("cn.2026.09.15.0000.0000.local"));
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("WAITING"));
        QVERIFY(app.calibration()->provisional());

        calibration.remove(QStringLiteral("local_profile_id"));
        backend.capture.insert(QStringLiteral("calibration"), calibration);
        app.refreshStatus();
        QTRY_VERIFY(!app.calibration()->provisional());
    }

    void aPopShapeStaysUnconfirmedUntilDutyEntryAndWrapsAtNarrowWidth()
    {
        // A shape match is only diagnostic evidence. Until a duty entry supports
        // it, the card must neither claim a pop nor hide what verification remains.
        mr::MockBackend backend;
        backend.setCalibrationFixture(QStringLiteral("observing"));
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("OBSERVING"));
        QVERIFY(!app.calibration()->progress().value(QStringLiteral("pop_seen")).toBool());
        QVERIFY(app.calibration()->progress().value(QStringLiteral("pop_shape_seen")).toBool());
        QVERIFY(!app.calibration()->progress().value(QStringLiteral("duty_entry_seen")).toBool());

        CalibrationView view;
        QVERIFY2(view.openCard(app, 320), qPrintable(view.errors));
        auto *visualCard = view.card;
        auto *label = view.item(QStringLiteral("calibrationProgressText_pop_seen"));
        QVERIFY(label);
        const QString expected = QString::fromUtf8("等待进本后确认");
        QCOMPARE(label->property("text").toString(), expected);
        verifyPlayerCopy(expected);
        // The step keeps its name beside the state it is in.
        auto *stepLabel = view.item(QStringLiteral("calibrationProgressLabel_pop_seen"));
        QVERIFY(stepLabel);
        QCOMPARE(stepLabel->property("text").toString(), QString::fromUtf8("匹配弹窗"));

        auto *window = view.window();
        QVERIFY(window);
        QTRY_VERIFY(window->isVisible());
        auto *discard = view.item(QStringLiteral("calibrationDiscardButton"));
        QVERIFY(discard);
        for (const int width : {320, 240}) {
            window->setWidth(width);
            QTRY_COMPARE(visualCard->width(), qreal(width - 32));
            QTest::qWait(100); // Let the resized layout polish before capturing failure evidence.
            const QImage frame = window->grabWindow();
            QVERIFY2(!frame.isNull(), "narrow calibration card screenshot is null");
            saveEvidence(frame, width == 320 ? QStringLiteral("calibration-pop-shape-narrow.png")
                                             : QStringLiteral("calibration-pop-shape-wrapped.png"));
            QCOMPARE(frame.width(), qRound(width * window->devicePixelRatio()));

            // Too narrow for the five steps in a line, the card stacks them; the
            // state text must still sit inside its own box at both widths.
            QTRY_VERIFY(label->property("width").toReal() > 0.0);
            QVERIFY(label->property("contentWidth").toReal()
                    <= label->property("width").toReal() + 0.5);
            QVERIFY(label->property("height").toReal()
                    >= label->property("contentHeight").toReal() - 0.5);
            QVERIFY(discard->isEnabled());
            QVERIFY(discard->isVisible());
            const QRectF discardInCard = discard->mapRectToItem(visualCard, discard->boundingRect());
            QVERIFY2(visualCard->boundingRect().contains(discardInCard),
                     "calibration discard button exceeds the card bounds");
            const QRectF discardInWindow = discard->mapRectToItem(
                window->contentItem(), discard->boundingRect());
            const QRectF windowBounds(0.0, 0.0, window->contentItem()->width(),
                                      window->contentItem()->height());
            QVERIFY2(windowBounds.contains(discardInWindow),
                     "calibration discard button exceeds the narrow window bounds");
        }
    }

    void aMissingPopShapeFieldKeepsTheOldCollectorFallback()
    {
        CalibrationBackend backend;
        // observingCalibration deliberately omits the optional pop_shape_seen
        // field, matching a Collector from before the diagnostic was added.
        backend.capture.insert(QStringLiteral("calibration"), observingCalibration());
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("OBSERVING"));
        QVERIFY(!app.calibration()->progress().contains(QStringLiteral("pop_shape_seen")));

        CalibrationView view;
        QVERIFY2(view.openCard(app, 320), qPrintable(view.errors));
        auto *label = view.item(QStringLiteral("calibrationProgressText_pop_seen"));
        QVERIFY(label);
        QCOMPARE(label->property("text").toString(),
                 QString::fromUtf8("等待识别"));
    }

    void theJobRowSaysRecognisedOrNotRatherThanSeen()
    {
        // A job message that never meets the calibration rule writes every record as
        // 职业未知, so the card must say so. "等待识别" is wrong here: the message was
        // on the wire, it just was not recognised.
        CalibrationBackend backend;
        backend.capture.insert(QStringLiteral("calibration"), observingCalibration());
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("OBSERVING"));
        QVERIFY(!app.calibration()->progress().contains(QStringLiteral("job_seen")));

        CalibrationView view;
        QVERIFY2(view.openCard(app, 320), qPrintable(view.errors));
        auto *job = view.item(QStringLiteral("calibrationProgressText_job_seen"));
        QVERIFY(job);
        const QString unseen = QString::fromUtf8("暂未识别，职业先记为未知");
        QCOMPARE(job->property("text").toString(), unseen);
        verifyPlayerCopy(unseen);

        // The other rows keep their wording.
        auto *exit = view.item(QStringLiteral("calibrationProgressText_duty_exit_seen"));
        QVERIFY(exit);
        QCOMPARE(exit->property("text").toString(), QString::fromUtf8("等待识别"));

        // Once the Collector reports it, the row says so in the same words the rule uses.
        CalibrationBackend recognised;
        recognised.capture.insert(QStringLiteral("calibration"), observingWithProgress({"job_seen"}));
        mr::AppController seen(&recognised, nullptr);
        QTRY_VERIFY(seen.calibration()->progress().value(QStringLiteral("job_seen")).toBool());

        CalibrationView seenView;
        QVERIFY2(seenView.openCard(seen, 320), qPrintable(seenView.errors));
        auto *seenJob = seenView.item(QStringLiteral("calibrationProgressText_job_seen"));
        QVERIFY(seenJob);
        QCOMPARE(seenJob->property("text").toString(), QString::fromUtf8("已识别"));
    }

    void aPlayedDutyReadsAsSeenEvenBeforeItSupportsTheMatch()
    {
        // After a finished roulette every row saying 等待识别 reads as software that
        // noticed nothing. duty_entry_seen is the stricter claim; duty_zone_seen is
        // what the player actually did.
        CalibrationBackend backend;
        backend.capture.insert(QStringLiteral("calibration"), observingWithProgress({"duty_zone_seen"}));
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("OBSERVING"));
        QVERIFY(!app.calibration()->progress().value(QStringLiteral("duty_entry_seen")).toBool());

        CalibrationView view;
        QVERIFY2(view.openCard(app, 320), qPrintable(view.errors));
        auto *entry = view.item(QStringLiteral("calibrationProgressText_duty_entry_seen"));
        QVERIFY(entry);
        const QString expected = QString::fromUtf8("已检测到进本，还没对上排队记录");
        QCOMPARE(entry->property("text").toString(), expected);
        verifyPlayerCopy(expected);

        // 出本 has no near evidence of its own, so it must keep the plain wording.
        auto *exit = view.item(QStringLiteral("calibrationProgressText_duty_exit_seen"));
        QVERIFY(exit);
        QCOMPARE(exit->property("text").toString(), QString::fromUtf8("等待识别"));
    }

    void aMissingDutyZoneFieldKeepsTheOldCollectorFallback()
    {
        CalibrationBackend backend;
        // observingCalibration omits duty_zone_seen, matching a Collector from
        // before the field existed.
        backend.capture.insert(QStringLiteral("calibration"), observingCalibration());
        mr::AppController app(&backend, nullptr);
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("OBSERVING"));
        QVERIFY(!app.calibration()->progress().contains(QStringLiteral("duty_zone_seen")));

        CalibrationView view;
        QVERIFY2(view.openCard(app, 320), qPrintable(view.errors));
        auto *entry = view.item(QStringLiteral("calibrationProgressText_duty_entry_seen"));
        QVERIFY(entry);
        QCOMPARE(entry->property("text").toString(), QString::fromUtf8("等待识别"));
    }

    // 自动校准 and 共享校准 are switches the Collector owns: each goes through AppController's
    // settings whitelist and the debounce, and the Collector's answer agrees.
    void captureSettingSwitchesReachTheCollector_data()
    {
        QTest::addColumn<QString>("key");
        QTest::newRow("auto-calibration") << QStringLiteral("auto_calibration_enabled");
        QTest::newRow("shared-calibration") << QStringLiteral("shared_calibration_enabled");
    }

    void captureSettingSwitchesReachTheCollector()
    {
        QFETCH(QString, key);
        mr::MockBackend backend;
        mr::AppController app(&backend, nullptr);
        QTRY_VERIFY(app.captureSettingsLoaded());
        // What the Collector holds, asked of it directly: the local copy is optimistic.
        const auto stored = [&backend, &key] {
            return mrtest::ask(backend, QStringLiteral("GetCaptureSettings")).payload.value(key);
        };
        // Default on: off means fail-closed silence on every patch day.
        QVERIFY(app.captureSettings().value(key).toBool());
        QCOMPARE(stored(), QJsonValue(true));

        // The whitelist in AppController has to know the key, or the write is
        // dropped before it reaches the debounce.
        app.updateCaptureSetting(key, false);
        QVERIFY(!app.captureSettings().value(key).toBool());
        // The write has to reach the Collector once the debounce has flushed, and its
        // confirmed answer has to agree - not just the optimistic local copy (review R5 H2).
        QTRY_COMPARE(stored(), QJsonValue(false));
        QTRY_VERIFY(!app.captureSettingsPending());
        QVERIFY(!app.captureSettings().value(key).toBool());
        QVERIFY(app.captureSettingsError().isEmpty());

        app.updateCaptureSetting(key, true);
        QTRY_COMPARE(stored(), QJsonValue(true));
        QTRY_VERIFY(!app.captureSettingsPending());
        QVERIFY(app.captureSettings().value(key).toBool());
        QVERIFY(app.captureSettingsError().isEmpty());
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(Calibration)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
#ifdef Q_OS_WIN
    const QStringList cjkFamilies = mrtest::useWindowsFonts({"Fonts/msyh.ttc", "Fonts/simhei.ttf"});
    if (cjkFamilies.isEmpty()) {
        qCritical("CalibrationTests requires a loadable Windows CJK font (msyh.ttc or simhei.ttf).");
        return 6;
    }
    qInfo() << "calibration CJK families" << cjkFamilies;
#endif
    CalibrationTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "CalibrationTests.moc"
