// 核对校准 (CalibrationDialog) and 导入校准码 (ImportCalibrationCodeDialog) over the overview on
// source QML: neither closes while its request is out, and the reply to an earlier round never lands
// in a reopened window. Split from HistoryPageTests.cpp.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "TestFonts.h"
#include "WorkflowSceneFixture.h"
#include "AppController.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QQuickItem>
#include <QQuickStyle>
#include <QStandardPaths>
#include <QTest>

namespace {

/// A calibration ready for review: one 匹配弹窗 the player has to confirm.
QJsonObject calibrationTimeline()
{
    return {{QStringLiteral("state"), QStringLiteral("READY")},
            {QStringLiteral("game_build"), QStringLiteral("2026.09.01.0000.0000")},
            {QStringLiteral("events"),
             QJsonArray{QJsonObject{{QStringLiteral("event_id"), QStringLiteral("pop-1")},
                                    {QStringLiteral("kind"), QStringLiteral("pop")},
                                    {QStringLiteral("roulette_id"), 1},
                                    {QStringLiteral("at_utc"), QStringLiteral("2026-09-10T12:00:00.000Z")},
                                    {QStringLiteral("t_ms"), 120000.0},
                                    {QStringLiteral("label"), QString::fromUtf8("匹配弹窗：练级迷宫")},
                                    {QStringLiteral("requires_confirmation"), true}}}}};
}

} // namespace

namespace {
class CalibrationDialogsTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void calibrationDialogsLockWhileBusyAndDropAnEarlierReply();
    void calibrationDialogsCannotBeCancelledWhileBusy();
};
} // namespace

void CalibrationDialogsTests::initTestCase()
{
    // charts/ is registered too: DashboardPage draws its trend with TrendChart, which lives
    // there. TrendChart only instantiates the QtGraphs variant when the GraphsAvailable
    // context property says so, and no scene here sets it, so the hand-drawn fallback is what
    // these tests render.
    QVERIFY(mrtest::registerShippingQml());
}

// 审查第 9 条：核对与导入校准码两个对话框与第 4 条同源——确认按钮用 busy 禁用
// 了，Esc 没有；回调又只问「窗口开着吗」，重开之后这一问照样成立，于是上一次
// 提交的回应会落在新一次的窗口上。
void CalibrationDialogsTests::calibrationDialogsLockWhileBusyAndDropAnEarlierReply()
{
    ShellScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    // 两条请求的回应时机由测试拿住，"迟到"才是可重现的。
    scene.backend.holdTypes << QStringLiteral("ConfirmCalibration")
                            << QStringLiteral("ImportCalibrationCode");
    auto *calibration = scene.controller.calibration();
    QVERIFY(calibration);

    auto *dialog = scene.named(QStringLiteral("calibrationDialog"));
    QVERIFY(dialog);
    QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog"));
    QTRY_VERIFY(dialog->property("visible").toBool());
    // 时间线在窗口已经打开之后才喂进去：启动时的一次状态读取会把校准重置回
    // 「没在校准」，等窗口稳定再喂，事件才不会在提交前被清空。
    calibration->refreshFromCaptureStatus(
        QJsonObject{{QStringLiteral("calibration"), calibrationTimeline()}}.toVariantMap());
    QCOMPARE(calibration->confirmCount(), 1);
    const int closeOnEscape = dialog->property("closePolicy").toInt();
    QVERIFY(QMetaObject::invokeMethod(dialog, "setVerdict",
                                      Q_ARG(QVariant, QVariant(QStringLiteral("pop-1"))),
                                      Q_ARG(QVariant, QVariant(QStringLiteral("CORRECT"))),
                                      Q_ARG(QVariant, QVariant(QString()))));
    QVERIFY(QMetaObject::invokeMethod(dialog, "submit"));
    QVERIFY(calibration->busy());

    // 请求在途：Esc 关不掉。
    QVERIFY(dialog->property("closePolicy").toInt() != closeOnEscape);
    QTest::keyClick(scene.window(), Qt::Key_Escape);
    QVERIFY(dialog->property("visible").toBool());

    // 窗口仍被关掉并重新打开，这是另一轮核对；上一轮的回应此刻才到。
    QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog"));
    QTRY_VERIFY(dialog->property("visible").toBool());
    QVERIFY(scene.backend.release(QStringLiteral("ConfirmCalibration"), QJsonObject()));
    QVERIFY(dialog->property("visible").toBool());

    // 导入校准码同理：迟到的说明不能写进重开后的窗口。
    QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    auto *importDialog = scene.named(QStringLiteral("sharedImportDialog"));
    QVERIFY(importDialog);
    QVERIFY(QMetaObject::invokeMethod(importDialog, "openDialog"));
    QTRY_VERIFY(importDialog->property("visible").toBool());
    const int importCloseOnEscape = importDialog->property("closePolicy").toInt();
    importDialog->setProperty("code", QStringLiteral("fixture-code"));
    QVERIFY(QMetaObject::invokeMethod(importDialog, "submit"));
    QVERIFY(calibration->shared()->busy());
    QVERIFY(importDialog->property("closePolicy").toInt() != importCloseOnEscape);
    QTest::keyClick(scene.window(), Qt::Key_Escape);
    QVERIFY(importDialog->property("visible").toBool());

    QVERIFY(QMetaObject::invokeMethod(importDialog, "close"));
    QVERIFY(QMetaObject::invokeMethod(importDialog, "openDialog"));
    QTRY_VERIFY(importDialog->property("visible").toBool());
    QVERIFY(scene.backend.release(QStringLiteral("ImportCalibrationCode"), QJsonObject()));
    QVERIFY(importDialog->property("messageText").toString().isEmpty());
}

// 审查 OL-10：Esc 锁住了，「取消」「以后再说」却没有：请求在途时一点就关窗，导入被拒
// 的原因只经 importFinished 送到这个窗口，随之丢失。
void CalibrationDialogsTests::calibrationDialogsCannotBeCancelledWhileBusy()
{
    ShellScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    scene.backend.holdTypes << QStringLiteral("ConfirmCalibration")
                            << QStringLiteral("ImportCalibrationCode");
    auto *calibration = scene.controller.calibration();
    QVERIFY(calibration);
    const auto clickItem = [&scene](QQuickItem *target) {
        QTest::qWait(50);
        const QPointF centre = target->mapToScene(QPointF(target->width() / 2, target->height() / 2));
        QTest::mouseClick(scene.window(), Qt::LeftButton, Qt::NoModifier, centre.toPoint());
    };

    auto *importDialog = scene.named(QStringLiteral("sharedImportDialog"));
    QVERIFY(importDialog);
    QVERIFY(QMetaObject::invokeMethod(importDialog, "openDialog"));
    QTRY_VERIFY(importDialog->property("visible").toBool());
    importDialog->setProperty("code", QStringLiteral("fixture-code"));
    QVERIFY(QMetaObject::invokeMethod(importDialog, "submit"));
    QVERIFY(calibration->shared()->busy());
    auto *code = scene.item(QStringLiteral("sharedImportCodeField"));
    QVERIFY(code && code->property("readOnly").toBool());
    auto *cancel = scene.item(QStringLiteral("sharedImportCancel"));
    QVERIFY(cancel);
    QVERIFY(!cancel->isEnabled());
    clickItem(cancel);
    QVERIFY(importDialog->property("visible").toBool());
    // The refusal reaches the window that asked.
    QVERIFY(scene.backend.release(QStringLiteral("ImportCalibrationCode"),
                                  QJsonObject{{QStringLiteral("outcome"), QStringLiteral("REJECTED")},
                                              {QStringLiteral("message"), QString::fromUtf8("这份校准码属于另一个游戏版本。")}}));
    QTRY_COMPARE(importDialog->property("messageText").toString(),
                 QString::fromUtf8("这份校准码属于另一个游戏版本。"));
    QTRY_VERIFY(cancel->isEnabled());
    QVERIFY(!code->property("readOnly").toBool());
    QCOMPARE(code->property("text").toString(), QStringLiteral("fixture-code"));
    QVERIFY(QMetaObject::invokeMethod(importDialog, "close"));
    QTRY_VERIFY(!importDialog->property("visible").toBool());

    auto *dialog = scene.named(QStringLiteral("calibrationDialog"));
    QVERIFY(dialog);
    QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog"));
    QTRY_VERIFY(dialog->property("visible").toBool());
    calibration->refreshFromCaptureStatus(
        QJsonObject{{QStringLiteral("calibration"), calibrationTimeline()}}.toVariantMap());
    QVERIFY(QMetaObject::invokeMethod(dialog, "setVerdict",
                                      Q_ARG(QVariant, QVariant(QStringLiteral("pop-1"))),
                                      Q_ARG(QVariant, QVariant(QStringLiteral("RELABEL"))),
                                      Q_ARG(QVariant, QVariant(QStringLiteral("练级迷宫")))));
    QVERIFY(QMetaObject::invokeMethod(dialog, "submit"));
    QVERIFY(calibration->busy());
    for (const auto &name : {QStringLiteral("calibrationVerdictCorrect_pop-1"),
                             QStringLiteral("calibrationVerdictWrong_pop-1"),
                             QStringLiteral("calibrationRelabelChoice_pop-1")}) {
        auto *control = scene.item(name);
        QVERIFY2(control && control->isVisible() && !control->isEnabled(), qPrintable(name));
    }
    auto *later = scene.item(QStringLiteral("calibrationDialogLater"));
    QVERIFY(later);
    QVERIFY(!later->isEnabled());
    clickItem(later);
    QVERIFY(dialog->property("visible").toBool());
}

MR_DESKTOP_TEST_SUITE(CalibrationDialogs)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR", "C:/Windows/Fonts");
    QGuiApplication app(argc, argv);
    mrtest::useScreenshotFontStack();
    CalibrationDialogsTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "CalibrationDialogsTests.moc"
