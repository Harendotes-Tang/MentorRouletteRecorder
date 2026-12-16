// The 捕获诊断 page while the Collector recovers the network path on its own: the hero and chain wording,
// the actions held back until recovery failed, and the 链路 columns and tools layout around it.
// The rest of the 捕获诊断 page's suites are listed in CapturePageTests.cpp; its doubles and probes
// are in support/CapturePageFixtures.h.

#include "DesktopTestRunner.h"
#include "CollectorRefusalTestSupport.h"
#include "CapturePageScene.h"
#include "PlayerVocabulary.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "CollectorText.h"
#include "CollectorTextTestSupport.h"
#include "Formatters.h"
#include "IBackend.h"
#include "MockBackend.h"
#include "CapturePageFixtures.h"

#include <QDir>
#include <QGuiApplication>
#include <QFontDatabase>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QQuickStyle>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QSignalSpy>
#include <QTest>
#include <QTranslator>

namespace {

void verifyCalibrationColumns(const PageScene &scene)
{
    auto *tools = scene.item(QStringLiteral("captureToolsPanel"));
    auto *shared = scene.item(QStringLiteral("calibrationSharedSection"));
    auto *parse = scene.item(QStringLiteral("captureParsePanel"));
    auto *local = scene.item(QStringLiteral("calibrationLocalPanel"));
    QVERIFY(tools && shared && parse && local);
    QTRY_COMPARE(tools->parentItem(), shared->parentItem());
    QTRY_VERIFY(qAbs(tools->y() - shared->y() - shared->height() - 12) <= 1);
    QTRY_COMPARE(parse->parentItem(), local->parentItem());
    QTRY_VERIFY(qAbs(parse->y() - local->y() - local->height() - 12) <= 1);
}

void verifyToolsLayoutTransitions(const PageScene &scene, CaptureBackend &backend,
                                 QQuickWindow &window, const QString &evidence)
{
    auto *tools = scene.item(QStringLiteral("captureToolsPanel"));
    auto *shared = scene.item(QStringLiteral("calibrationSharedSection"));
    auto *parse = scene.item(QStringLiteral("captureParsePanel"));
    QVERIFY(tools && shared && parse);
    // Keep controls and parser samples when changing width or leaving calibration.
    window.setWidth(600);
    QTRY_VERIFY(tools->parentItem() != shared->parentItem());
    QTRY_COMPARE(tools->parentItem(), parse->parentItem());
    QTRY_VERIFY(tools->y() >= parse->y() + parse->height() + 11);
    if (!evidence.isEmpty()) {
        QTest::qWait(150);
        QVERIFY(window.grabWindow().save(QDir(evidence).filePath(
            QStringLiteral("tools-narrow-%1.png").arg(QString::fromLatin1(QTest::currentDataTag())))));
    }
    window.setWidth(900);
    QTRY_COMPARE(tools->parentItem(), shared->parentItem());
    backend.capture["calibration"] = QJsonObject{{"state", "IDLE"}};
    scene.app->recording()->refresh();
    QTRY_VERIFY(!scene.shows(QStringLiteral("calibrationCard")));
    QTRY_COMPARE(tools->parentItem(), parse->parentItem());
    QCOMPARE(scene.item(QStringLiteral("captureToolsPanel")), tools);
    QCOMPARE(scene.item(QStringLiteral("captureParsePanel")), parse);
}


} // namespace

namespace {
class CapturePathRecoveryTests : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // The shipping QML straight from the source tree, as the other page suites load it.
        QVERIFY(mrtest::registerShippingQml());
    }


    void pathRecoveryRenderingAndTransitions_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<QString>("language");
        for (const auto &language : {"zh_CN", "zh_TW", "en", "ja"}) {
            for (const bool dark : {false, true}) {
                const QByteArray name = QStringLiteral("%1-%2").arg(QLatin1String(language))
                    .arg(dark ? QStringLiteral("dark") : QStringLiteral("light")).toUtf8();
                QTest::newRow(name.constData()) << dark << QString::fromLatin1(language);
            }
        }
    }
    void pathRecoveryRenderingAndTransitions()
    {
        QFETCH(bool, dark);
        QFETCH(QString, language);
        const ScopedCatalogue catalogue(language);
        QVERIFY2(catalogue.loaded(), qPrintable(catalogue.path()));
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{"state", "STARTING"}, {"ffxiv_running", true},
                            {"ffxiv_process_id", 8544}, {"npcap_installed", true},
                            {"profile_status", "UNSUPPORTED_BUILD"}, {"region", "CN"},
                            {"game_build", "2026.10.06.0000.0000"},
                            {"messages_decoded", 0}, {"decode_errors", 0},
                            {"silent_reason", "MIDSTREAM"}, {"midstream_suspected", true},
                            {"last_error_code", "ERR_INTERNAL"},
                            {"hint", QString::fromUtf8("请重新登录游戏。")},
                            {"path_recovery", QJsonObject{{"state", "RECOVERING"}, {"attempts", 1}, {"retry_after_ms", 15000}}},
                            {"network_path", QJsonObject{{"query_ipv4", "OK"}, {"query_ipv6", "OK"},
                                 {"kind", "LOOPBACK"}, {"capture_open_failures", 1}}},
                            {"calibration", QJsonObject{{"state", "OBSERVING"},
                                 {"game_build", "2026.10.06.0000.0000"},
                                 {"blockers", QJsonArray{QString::fromUtf8("请在游戏里申请一次随机任务。")}},
                                 {"shared", QJsonObject{{"phase", "VERIFYING"},
                                      {"candidates", QJsonArray{QJsonObject{{"match_source", "MARKER_OFFSET"},
                                           {"provenance", "PUBLISHED"}}}}}},
                                 {"progress", QJsonObject{{"finder_request_seen", true}}}}}};
        backend->adapters = {{"adapters", QJsonArray{
               QJsonObject{{"adapter_id", "old"}, {"friendly_name", "Old adapter"}, {"preference_stale", true},
                           {"is_loopback", false}, {"recommended", false}},
               QJsonObject{{"adapter_id", "new"}, {"friendly_name", "New adapter"}, {"recommended", true},
                           {"is_loopback", false}}}}};
        QVERIFY(scene.open());
        if (scene.app->isDark() != dark) scene.app->toggleTheme();
        auto *window = qobject_cast<QQuickWindow *>(scene.root.get());
        QVERIFY(window);
        window->setWidth(900);
        QTRY_VERIFY(scene.app->recording()->recovering());
        const QVariantMap progressRef = mrtest::textRef("capture.hint.path_recovering");
        const QString progress = mr::collector_text::render(progressRef, QString());
        QVERIFY(!progress.isEmpty());
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeroText")), progress);
        QCOMPARE(scene.text(QStringLiteral("captureChainSummary")), progress);
        QCOMPARE(scene.text(QStringLiteral("captureHeaderStatusText")),
                 QCoreApplication::translate("CaptureHeroCopy", "自动寻找网络路径"));
        QVERIFY(summaryReadsAsWaiting(scene));
        QVERIFY(!scene.shows(QStringLiteral("rescanGameButton")));
        QVERIFY(!scene.shows(QStringLiteral("rescanAdaptersButton")));
        QVERIFY(!scene.shows(QStringLiteral("useRecommendedAdapterButton")));
        QVERIFY(!scene.shows(QStringLiteral("calibrationHeadline")));
        QVERIFY(!scene.shows(QStringLiteral("calibrationExplanation")));
        QVERIFY(!scene.shows(QStringLiteral("calibrationDiscardButton")));
        QVERIFY(!scene.shows(QStringLiteral("sharedCalibrationHeadline")));
        QVERIFY(!scene.shows(QStringLiteral("sharedCalibrationDetail")));
        QCOMPARE(scene.text(QStringLiteral("calibrationBlockerText")), progress);
        // Raw health remains available for diagnosis; progress only controls the instructions.
        QVERIFY(scene.app->captureMidstreamSuspected());
        QVERIFY(!scene.app->recording()->pendingAlert());
        QVERIFY(!scene.visibleTexts().join(QLatin1Char('\n')).contains(QString::fromUtf8("请重新登录游戏")));
        QVERIFY(!scene.visibleTexts().join(QLatin1Char('\n')).contains(QString::fromUtf8("请在游戏里申请一次随机任务")));
        if (language != QLatin1String("zh_CN"))
            QVERIFY(!progress.contains(QString::fromUtf8("正在自动寻找")));
        auto *hero = scene.item(QStringLiteral("captureHeroPanel"));
        for (const auto &name : {"captureHeroHeadline", "captureHeroText", "captureChainSummary"}) {
            auto *item = scene.item(QLatin1String(name));
            QVERIFY(item && hero);
            QTRY_VERIFY(item->height() + 1 >= item->property("paintedHeight").toReal());
            QTRY_VERIFY(item->mapToItem(hero, QPointF(0, item->height())).y() <= hero->height() + 1);
        }
        const QString evidence = qEnvironmentVariable("MR_NETWORK_RECOVERY_EVIDENCE_DIR");
        verifyCalibrationColumns(scene);
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            QTest::qWait(150);
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(
                QStringLiteral("path-recovering-%1.png").arg(QString::fromLatin1(QTest::currentDataTag())))));
        }

        const QVariantMap hintRef = mrtest::textRef("capture.hint.no_ownership");
        backend->capture["state"] = "RUNNING";
        backend->capture["last_error_code"] = "NONE";
        backend->capture["midstream_suspected"] = false;
        backend->capture["silent_reason"] = "NO_STREAM_OWNERSHIP";
        backend->capture["hint"] = mr::collector_text::chinese(hintRef);
        backend->capture["hint_ref"] = QJsonObject::fromVariantMap(hintRef);
        backend->capture["path_recovery"] = QJsonObject{{"state", "FAILED"}, {"attempts", 3}, {"retry_after_ms", 0}};
        scene.app->recording()->refresh();
        QTRY_VERIFY(!scene.app->recording()->recovering());
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeroText")), mr::collector_text::render(hintRef, QString()));
        QVERIFY(scene.shows(QStringLiteral("rescanAdaptersButton")));
        QVERIFY(!scene.shows(QStringLiteral("calibrationExplanation")));
        if (!evidence.isEmpty()) {
            QTest::qWait(150);
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(
                QStringLiteral("path-recovery-failed-%1.png").arg(QString::fromLatin1(QTest::currentDataTag())))));
        }
        backend->capture["path_recovery"] = QJsonObject{{"state", "NONE"}};
        backend->capture["silent_reason"] = "NONE";
        backend->capture["messages_decoded"] = 10;
        scene.app->recording()->refresh();
        QTRY_VERIFY(scene.app->recording()->calibrating());
        QVERIFY(scene.app->calibration()->progress().value(QStringLiteral("finder_request_seen")).toBool());

        verifyToolsLayoutTransitions(scene, *backend, *window, evidence);
    }
    void dashboardRecoveryDefersTheHealthAction()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{"state", "RUNNING"}, {"ffxiv_running", true}, {"ffxiv_process_id", 123},
                            {"npcap_installed", true}, {"profile_status", "VERIFIED"},
                            {"silent_reason", "MIDSTREAM"}, {"midstream_suspected", true},
                            {"hint", QString::fromUtf8("请重新登录游戏。")},
                            {"path_recovery", QJsonObject{{"state", "RECOVERING"}}}};
        scene.pageType = QStringLiteral("DashboardPage");
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.app->recording()->recovering());
        QVERIFY(scene.shows(QStringLiteral("dashboardCaptureHealth")));
        QCOMPARE(scene.text(QStringLiteral("dashboardCaptureHealthText")), scene.app->recording()->message());
        QVERIFY(!scene.shows(QStringLiteral("dashboardCaptureDiagnosticsButton")));
        QVERIFY(!scene.visibleTexts().join(QLatin1Char('\n')).contains(QString::fromUtf8("请重新登录游戏")));
        backend->capture["path_recovery"] = QJsonObject{{"state", "FAILED"}};
        scene.app->recording()->refresh();
        QTRY_VERIFY(scene.shows(QStringLiteral("dashboardCaptureDiagnosticsButton")));
        QCOMPARE(scene.text(QStringLiteral("dashboardCaptureHealthText")), QString::fromUtf8("请重新登录游戏。"));
    }
    void maintainerHealthDefersActionsDuringRecovery()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{"state", "RUNNING"}, {"ffxiv_running", true}, {"ffxiv_process_id", 123},
                            {"npcap_installed", true}, {"profile_status", "VERIFIED"},
                            {"silent_reason", "MIDSTREAM"}, {"midstream_suspected", true},
                            {"hint", QString::fromUtf8("请重新登录游戏。")},
                            {"path_recovery", QJsonObject{{"state", "RECOVERING"}}}};
        const auto oldWarning = mrtest::textRef("capture.warning.preexisting");
        backend->extras["warnings"] = QJsonArray{mr::collector_text::chinese(oldWarning), QStringLiteral("driver note")};
        backend->extras["warning_refs"] = QJsonArray{QJsonObject::fromVariantMap(oldWarning), QJsonValue::Null};
        QVERIFY(scene.open(true));
        auto *tile = scene.item(QStringLiteral("captureMaintainerHealth"));
        QVERIFY(tile);
        QTRY_COMPARE(tile->property("value").toString(), QString::fromUtf8("自动寻找网络路径"));
        QCOMPARE(tile->property("sub").toString(), QString::fromUtf8("请稍候，暂时无需操作"));
        QCOMPARE(scene.app->collectorWarnings(), QVariantList{QStringLiteral("driver note")});
        QVERIFY(!scene.visibleTexts().join(QLatin1Char('\n')).contains(QString::fromUtf8("重新登录")));

        backend->capture["path_recovery"] = QJsonObject{{"state", "FAILED"}};
        scene.app->refreshStatus();
        QTRY_COMPARE(tile->property("value").toString(), QString::fromUtf8("无有效报文"));
        QCOMPARE(tile->property("sub").toString(), QString::fromUtf8("请查看上方说明"));
        QVERIFY(!tile->property("sub").toString().contains(QString::fromUtf8("重新登录")));
    }
    void recoveryDoesNotHideIndependentPrerequisites_data()
    {
        QTest::addColumn<QString>("prerequisite");
        // The chain's summary of each: the controller's sentence as the card above it says it - no
        // pointer to this very page, no raw code - or, for Npcap, the chain's own link.
        QTest::addColumn<QString>("summary");
        QTest::newRow("npcap") << QStringLiteral("npcap") << QString::fromUtf8("Npcap 未安装 · 安装前只能手动记录");
        QTest::newRow("profile") << QStringLiteral("profile")
            << QString::fromUtf8("还没有适用于当前游戏版本的支持文件，暂时不能自动记录。期间可以先手动记录。");
        QTest::newRow("database") << QStringLiteral("database")
            << QString::fromUtf8("暂时不能自动记录。记录数据库可能已损坏，后台服务无法启动。请先复制数据库文件保留一份，再联系维护者排查。");
        // An error this build has no wording for: the controller's sentence trails 「（代码 ERR_…）」.
        QTest::newRow("unknown-error") << QStringLiteral("unknown")
            << QString::fromUtf8("暂时不能自动记录。自动记录服务遇到了暂时无法识别的问题，请导出诊断报告。");
    }
    void recoveryDoesNotHideIndependentPrerequisites()
    {
        QFETCH(QString, prerequisite);
        QFETCH(QString, summary);
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{"state", "RUNNING"}, {"ffxiv_running", true},
                            {"ffxiv_process_id", 123}, {"npcap_installed", true},
                            {"profile_status", "VERIFIED"}, {"silent_reason", "MIDSTREAM"},
                            {"path_recovery", QJsonObject{{"state", "RECOVERING"}}}};
        if (prerequisite == QLatin1String("npcap")) backend->capture["npcap_installed"] = false;
        if (prerequisite == QLatin1String("profile")) backend->capture["profile_status"] = "UNSUPPORTED_BUILD";
        if (prerequisite == QLatin1String("database")) backend->capture["last_error_code"] = "ERR_DB_INTEGRITY";
        if (prerequisite == QLatin1String("unknown")) backend->capture["last_error_code"] = "ERR_BRAND_NEW_FAILURE";
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.app->recording()->blocked());
        QVERIFY(!scene.app->recording()->recovering());
        QVERIFY(!scene.text(QStringLiteral("captureHeroHeadline")).contains(QString::fromUtf8("自动寻找")));
        QVERIFY(!scene.text(QStringLiteral("captureHeroText")).contains(QString::fromUtf8("回到标题画面重新登录")));
        // The summary says the controller's sentence as the card above it does: without the raw
        // code and without sending the player to the page they are on (review 2026-12-16; CR DB10:
        // the whole text, so an empty summary cannot pass).
        QCOMPARE(scene.text(QStringLiteral("captureChainSummary")), summary);
        if (prerequisite != QLatin1String("npcap"))
            QCOMPARE(scene.text(QStringLiteral("captureHeroText")), summary);
    }
    void pathActionsWaitForConfirmedRecoveryFailure_data()
    {
        QTest::addColumn<QString>("recovery");
        QTest::addColumn<bool>("actions");
        QTest::addColumn<bool>("maintainer");
        QTest::newRow("none") << QStringLiteral("NONE") << false << false;
        QTest::newRow("failed") << QStringLiteral("FAILED") << true << false;
        QTest::newRow("unknown") << QStringLiteral("FUTURE_STATE") << true << false;
        QTest::newRow("old-collector") << QString() << true << false;
        QTest::newRow("maintenance-actions") << QStringLiteral("NONE") << true << true;
    }
    void pathActionsWaitForConfirmedRecoveryFailure()
    {
        QFETCH(QString, recovery);
        QFETCH(bool, actions);
        QFETCH(bool, maintainer);
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{"state", "RUNNING"}, {"ffxiv_running", true},
                            {"ffxiv_process_id", 123}, {"npcap_installed", true},
                            {"profile_status", "VERIFIED"}, {"silent_reason", "NONE"},
                            {"adapter_id", "old"},
                            {"network_path", QJsonObject{{"query_ipv4", "OK"}, {"query_ipv6", "OK"},
                                 {"kind", "LOOPBACK"}, {"capture_open_failures", 1}}}};
        if (!recovery.isEmpty()) backend->capture["path_recovery"] = QJsonObject{{"state", recovery}};
        // A remembered preference is not evidence that this run was started manually.
        backend->settings["adapter_id"] = "old";
        backend->adapters = {{"adapters", QJsonArray{
               QJsonObject{{"adapter_id", "old"}, {"friendly_name", "Old adapter"}, {"preference_stale", true},
                           {"is_loopback", false}, {"recommended", false}},
               QJsonObject{{"adapter_id", "new"}, {"friendly_name", "New adapter"}, {"recommended", true},
                           {"is_loopback", false}}}}};
        QVERIFY(scene.open(maintainer));
        QTRY_COMPARE(scene.shows(QStringLiteral("useRecommendedAdapterButton")), actions);
        QCOMPARE(scene.shows(QStringLiteral("rescanAdaptersButton")), actions);
        const QString summary = scene.text(QStringLiteral("captureNetworkPathSummary"));
        QCOMPARE(summary.contains(QString::fromUtf8("请重新检测网卡")), actions);
        if (!actions) {
            QVERIFY(summary.contains(QString::fromUtf8("部分网络路径未能监听。")));
            QVERIFY(!scene.text(QStringLiteral("captureChainSummary")).contains(QString::fromUtf8("请查看下方提示")));
            QVERIFY(!scene.app->recording()->blocked());
        }
    }
    // Owner 2026-12-03. Every game connection on a card the capture reads, and only the start
    // of the connections missed (MIDSTREAM): no rescan reads a connection already open, logging
    // in again does, so 重新检测网卡 is not offered, even beside a card that failed to open and
    // carries none of them. A game connection on a card not read brings it back, and the button
    // asks the Collector to look at its paths again (RescanCapturePaths) before listing the cards.
    void rescanIsNotOfferedWhenOnlyLoggingInAgainHelps_data()
    {
        QTest::addColumn<int>("openFailures");
        QTest::addColumn<int>("onOtherCards");
        QTest::addColumn<bool>("offered");
        QTest::newRow("read-card") << 0 << 0 << false;
        QTest::newRow("unopened-card-without-the-game") << 1 << 0 << false;
        QTest::newRow("unread-card") << 0 << 1 << true;
    }
    void rescanIsNotOfferedWhenOnlyLoggingInAgainHelps()
    {
        QFETCH(int, openFailures);
        QFETCH(int, onOtherCards);
        QFETCH(bool, offered);
        // What the Collector sends for MIDSTREAM since the 2026-12-06 fix round: its own hint, and
        // the connections-already-open sentence among the warnings only.
        const QVariantMap hintRef = mrtest::textRef("capture.hint.midstream");
        const QString hint = mr::collector_text::chinese(hintRef);
        QVERIFY(!hint.isEmpty());
        const QVariantMap warningRef = mrtest::textRef("capture.warning.preexisting");
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->extras = {{"warnings", QJsonArray{mr::collector_text::chinese(warningRef)}},
                           {"warning_refs", QJsonArray{QJsonObject::fromVariantMap(warningRef)}}};
        backend->capture = {{"state", "RUNNING"}, {"ffxiv_running", true}, {"ffxiv_process_id", 123},
                            {"npcap_installed", true}, {"profile_status", "VERIFIED"},
                            {"silent_reason", "MIDSTREAM"}, {"midstream_suspected", true},
                            {"hint", hint}, {"hint_ref", QJsonObject::fromVariantMap(hintRef)},
                            {"messages_decoded", 0}, {"adapter_id", "wifi"},
                            {"path_recovery", QJsonObject{{"state", "FAILED"}}},
                            {"network_path", QJsonObject{{"query_ipv4", "OK"}, {"query_ipv6", "OK"},
                                 {"kind", onOtherCards > 0 ? "MULTIPLE_INTERFACES" : "SELECTED_INTERFACE"},
                                 {"selected_interface_connections", 2},
                                 {"other_interface_connections", onOtherCards},
                                 {"unmapped_ipv4_connections", 0},
                                 {"capture_open_failures", openFailures}}}};
        backend->adapters = {{"adapters", QJsonArray{
               QJsonObject{{"adapter_id", "wifi"}, {"friendly_name", "WLAN"}, {"recommended", true},
                           {"is_loopback", false}}}}};
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.app->captureMidstreamSuspected());
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeroText")), hint);
        QVERIFY(hint.contains(QString::fromUtf8("重新登录")));
        QTRY_COMPARE(scene.shows(QStringLiteral("rescanGameButton")), true);
        QCOMPARE(scene.shows(QStringLiteral("rescanAdaptersButton")), offered);
        if (openFailures > 0) {
            const QString summary = scene.text(QStringLiteral("captureNetworkPathSummary"));
            QVERIFY(summary.contains(QString::fromUtf8("部分网络路径未能监听。")));
            QVERIFY(!summary.contains(QString::fromUtf8("请重新检测网卡")));
        }
        if (offered) {
            QVERIFY(QMetaObject::invokeMethod(scene.item(QStringLiteral("rescanAdaptersButton")), "clicked"));
            QTRY_COMPARE(backend->counts.value(QStringLiteral("RescanCapturePaths")), 1);
        }
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(CapturePathRecovery)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
#ifdef Q_OS_WIN
    // 与实际截图入口一致：offscreen 平台不会自动加载 Windows 的中文字体。
    const int cjkFont = QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/msyh.ttc"));
    QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/consola.ttf"));
    if (cjkFont < 0 && !qEnvironmentVariableIsEmpty("MR_CAPTURE_RECOVERY_EVIDENCE_DIR")) {
        qCritical("Cannot load the CJK font required for capture-page evidence.");
        return 6;
    }
    QFont font;
    font.setFamilies({QStringLiteral("Microsoft YaHei UI"), QStringLiteral("Microsoft YaHei"),
                      QStringLiteral("Segoe UI")});
    QGuiApplication::setFont(font);
#endif
    CapturePathRecoveryTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "CapturePathRecoveryTests.moc"
