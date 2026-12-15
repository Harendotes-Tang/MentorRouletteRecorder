// 捕获诊断's evidence tools in shipping QML: the 工具 rows that open the 采证 page for one purpose
// or the other while a finished round may still be on it, and the maintainer's 桌面验证取证 card
// with the adapter it will start on. The scene is support/CapturePageScene.h on the MockBackend,
// as CapturePage's (which holds the rest of the page and is past its size).
#include "DesktopTestRunner.h"
#include "CapturePageScene.h"
#include "TestCollectorGuard.h"

#include <QGuiApplication>
#include <QQuickItem>
#include <QQuickStyle>
#include <QStandardPaths>
#include <QTest>

namespace {

class CaptureEvidenceToolsTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerShippingQml());
    }

    // The other kind asked for while a finished round is still on the 采证 page opens the page on
    // that round, with what was filled in for its hand-over, and the row asked for and the page
    // both say that round comes next; 开始下一轮 starts it. Putting the round away here lost the
    // 加速器, 副本, 职业, 标签 and file ticks without asking (review 2026-12-14, #35).
    void anotherPurposeWaitsForTheFinishedRoundToBePutAway()
    {
        CapturePageScene scene;
        scene.mock->setValidationIdentityFixture(true);
        scene.mock->setValidationFixture(QStringLiteral("COMPLETED"));
        QVERIFY(scene.open());
        auto *guide = scene.item(QStringLiteral("templateObservationGuideCard"));
        QVERIFY(guide);
        auto *session = guide->property("session").value<QObject *>();
        QVERIFY(session);
        QTRY_VERIFY(session->property("ended").toBool());
        QVERIFY(session->property("identity").toBool());
        auto *regionRow = scene.item(QStringLiteral("templateObservationGuideRow"));
        QVERIFY(regionRow);
        const QString standing = regionRow->property("description").toString();
        QVERIFY(session->setProperty("vpn", QStringLiteral("other")));
        QVERIFY(session->setProperty("vpnName", QStringLiteral("某加速器")));

        // The round's own row asks for nothing new.
        QVERIFY(QMetaObject::invokeMethod(scene.item(QStringLiteral("identityEvidenceButton")), "clicked"));
        QTRY_VERIFY(scene.page->property("observationGuideExpanded").toBool());
        QCOMPARE(session->property("nextPurpose").toString(), QString());
        QVERIFY(!scene.shows(QStringLiteral("evidenceNextPurposeNotice")));
        scene.page->setProperty("observationGuideExpanded", false);

        // The other kind: the round stays as it was, and both places say what comes next.
        QVERIFY(QMetaObject::invokeMethod(scene.item(QStringLiteral("templateObservationGuideButton")), "clicked"));
        QTRY_VERIFY(scene.page->property("observationGuideExpanded").toBool());
        QCOMPARE(session->property("nextPurpose").toString(), QStringLiteral("region"));
        QVERIFY(session->property("identity").toBool());
        QCOMPARE(session->property("vpnName").toString(), QString::fromUtf8("某加速器"));
        QCOMPARE(regionRow->property("description").toString(),
                 QString::fromUtf8("排在下一轮：上一轮回传后，点「开始下一轮」开始"));
        QTRY_VERIFY(scene.shows(QStringLiteral("evidenceNextPurposeNotice")));
        QCOMPARE(scene.text(QStringLiteral("evidenceNextPurposeNotice")),
                 QString::fromUtf8("下一轮是「新区服适配」：这一轮回传后，点「开始下一轮」开始。"));

        // Put away: the round asked for, with nothing of the last one.
        QVERIFY(QMetaObject::invokeMethod(session, "startNextRound"));
        QTRY_VERIFY(!session->property("identity").toBool());
        QCOMPARE(session->property("purpose").toString(), QStringLiteral("region"));
        QCOMPARE(session->property("nextPurpose").toString(), QString());
        QCOMPARE(session->property("vpnName").toString(), QString());
        QCOMPARE(regionRow->property("description").toString(), standing);
        QVERIFY(!scene.shows(QStringLiteral("evidenceNextPurposeNotice")));
    }

    // The maintainer's 桌面验证取证 card names a chosen adapter that is no longer listed as such,
    // as the player's 采证 page does (I4-2): StartCaptureValidation still sends its id, so the box
    // must not say 自动选择 (review 2026-12-14, #36).
    void maintainerCardNamesAVanishedAdapter()
    {
        CapturePageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("waiting"));
        QVERIFY(scene.open(true));
        QTRY_VERIFY(scene.shows(QStringLiteral("validationAdapterControl")));
        QTRY_VERIFY(!scene.app->captureAdapters().isEmpty());
        auto *box = scene.item(QStringLiteral("validationAdapterControl"));
        QVERIFY(box);
        const QString automatic = QString::fromUtf8("自动选择（唯一推荐网卡）");
        QTRY_COMPARE(box->property("currentText").toString(), automatic);
        QVERIFY(!scene.shows(QStringLiteral("validationAdapterUnavailable")));
        const QString gone = QStringLiteral("\\Device\\NPF_{0B7E3C1A-5D2F-4E6B-9A10-2C4D6E8F0A1B}");
        scene.app->setCaptureAdapterId(gone);
        QTRY_VERIFY2(box->property("currentText").toString().startsWith(QString::fromUtf8("已选网卡不可用")),
                     qPrintable(box->property("currentText").toString()));
        QVERIFY(box->property("currentText").toString().contains(gone));
        QVERIFY(scene.shows(QStringLiteral("validationAdapterUnavailable")));
        scene.app->setCaptureAdapterId(QString());
        QTRY_COMPARE(box->property("currentText").toString(), automatic);
        QVERIFY(!scene.shows(QStringLiteral("validationAdapterUnavailable")));
    }
};

} // namespace

MR_DESKTOP_TEST_SUITE(CaptureEvidenceTools)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    CaptureEvidenceToolsTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "CaptureEvidenceToolsTests.moc"
