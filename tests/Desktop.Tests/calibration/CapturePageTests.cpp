// ---------------------------------------------------------------------------
// tst_capturepage - the 捕获诊断 page in shipping QML
// (docs/ui-design.md §4.4).
//
// What it pins:
//   * the title row: a player reads the listening state in words and never a
//     start / stop button; a maintainer gets the button and the 维护者工具 block;
//   * 链路: the summary line and the four columns when everything is up, while
//     the game is not running, and while Npcap is missing (with the 降级模式 panel);
//   * 链路 with the game closed but the installed version known: the profile is
//     answered for that version instead of being deferred to the game's launch,
//     and nothing tells the player to go play a duty while the game is shut;
//   * 最近有效事件: time plus the Chinese name of a known kind, the time alone
//     for a kind this build does not know;
//   * a player's page carries no opcode, hex or ERR_ token and no maintainer text.
//
// The page is loaded with App, Fmt, Jobs, Roles and ReduceMotion only - the scene of
// support/CapturePageScene.h, which SharedCalibrationCardTests uses too - so it must not
// need Settings.
//
// The page's other subjects: CapturePathRecoveryTests.cpp (path recovery), CaptureChainTests.cpp (链路 and Npcap),
// CaptureParsePanelTests.cpp (采证步骤, 解析), CaptureHeroVerdictTests.cpp (headline verdicts, the evidence round)
// and CaptureAdapterCardsTests.cpp (网卡选择 and the refusal sentence).
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "CollectorRefusalTestSupport.h"
#include "CapturePageScene.h"
#include "CapturePageFixtures.h"
#include "PlayerVocabulary.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "CollectorText.h"
#include "CollectorTextTestSupport.h"
#include "Formatters.h"
#include "IBackend.h"
#include "MockBackend.h"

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
class CapturePageTests : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // The shipping QML straight from the source tree, as the other page suites load it.
        QVERIFY(mrtest::registerShippingQml());
    }

    // -- 标题行 -------------------------------------------------------------

    void playersReadTheListeningStateInsteadOfAButton()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("listening"));
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("listening"));
        QVERIFY(scene.shows(QStringLiteral("captureHeaderStatus")));
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeaderStatusText")), QString::fromUtf8("自动监听中"));
        QVERIFY(!scene.shows(QStringLiteral("captureHeaderAction")));
        QVERIFY(!scene.shows(QStringLiteral("captureMaintainerSection")));
        QVERIFY(!scene.shows(QStringLiteral("validationEvidenceCard")));
        QVERIFY(!scene.shows(QStringLiteral("candidateValidationCard")));
        QVERIFY(!scene.shows(QStringLiteral("liveCaptureStatusBox")));
        QVERIFY(!scene.shows(QStringLiteral("offlineReplayRow")));
        QVERIFY(scene.shows(QStringLiteral("exportDiagnosticsButton")));
    }

    void playersWaitingForTheGameAreToldSo()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("waiting"));
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeaderStatusText")), QString::fromUtf8("等待游戏启动"));
        QVERIFY(!scene.shows(QStringLiteral("captureHeaderAction")));
    }

    void unknownRegionOffersOrdinarySettings_data()
    {
        QTest::addColumn<bool>("running");
        QTest::addColumn<QString>("region");
        QTest::addColumn<bool>("readable");
        QTest::addColumn<bool>("expected");
        QTest::newRow("unknown running region") << true << QStringLiteral("UNKNOWN") << true << true;
        QTest::newRow("closed game") << false << QStringLiteral("UNKNOWN") << true << false;
        QTest::newRow("known CN") << true << QStringLiteral("CN") << true << false;
        QTest::newRow("known GLOBAL") << true << QStringLiteral("GLOBAL") << true << false;
        QTest::newRow("unreadable installation") << true << QStringLiteral("UNKNOWN") << false << false;
    }

    void unknownRegionOffersOrdinarySettings()
    {
        QFETCH(bool, running);
        QFETCH(QString, region);
        QFETCH(bool, readable);
        QFETCH(bool, expected);
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{QStringLiteral("state"), QStringLiteral("STOPPED")},
                            {QStringLiteral("ffxiv_running"), running},
                            {QStringLiteral("npcap_installed"), true},
                            {QStringLiteral("profile_status"), QStringLiteral("NONE")},
                            {QStringLiteral("region"), region},
                            {QStringLiteral("game_build"), QStringLiteral("2026.10.20.0000.0000")},
                            {QStringLiteral("install_path_readable"), readable}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->ffxivRunning(), running);
        QTRY_COMPARE(scene.shows(QStringLiteral("openRegionSettingsButton")), expected);
        if (!expected)
            return;

        QCOMPARE(scene.text(QStringLiteral("protocolProfileHeadline")), QString::fromUtf8("尚未识别游戏区服"));
        const auto visible = scene.visibleTexts().join(QLatin1Char('\n'));
        QVERIFY(visible.contains(QString::fromUtf8("未识别区服")));
        QVERIFY(!visible.contains(QString::fromUtf8("未识别版本")));
        QVERIFY(scene.text(QStringLiteral("protocolProfileExplanation")).contains(QString::fromUtf8("设置 → 通用")));
        QSignalSpy requested(scene.page, SIGNAL(openRegionSettingsRequested()));
        QVERIFY(requested.isValid());
        auto *button = scene.item(QStringLiteral("openRegionSettingsButton"));
        QVERIFY(button && button->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        QCOMPARE(requested.count(), 1);
        QVERIFY(!scene.page->property("observationGuideExpanded").toBool());
        QCOMPARE(backend->counts.value(QStringLiteral("StartCaptureValidation")), 0);
        QCOMPARE(backend->counts.value(QStringLiteral("StartCapture")), 0);
        const auto evidence = qEnvironmentVariable("MR_CAPTURE_RECOVERY_EVIDENCE_DIR");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            auto *window = qobject_cast<QQuickWindow *>(scene.root.get());
            QVERIFY(window);
            for (const bool dark : {true, false}) {
                if (scene.app->isDark() != dark) scene.app->toggleTheme();
                QTest::qWait(150);
                QVERIFY(window->grabWindow().save(QDir(evidence).filePath(
                    QStringLiteral("capture-region-unknown-%1.png")
                        .arg(dark ? QStringLiteral("dark") : QStringLiteral("light")))));
            }
        }
    }

    // Review RV1-5 (X1): a region chosen in settings for another client that contradicts
    // this client's install path also leaves the region unknown. The card says why in the
    // Collector's words, not 「无法从安装路径判断区服」, and still offers 设置区服. A note
    // whose key this catalogue does not hold is listed, as sent, with the other Collector notes.
    void aRegionChosenForAnotherClientSaysSo()
    {
        const QString mismatch = QString::fromUtf8(
            "设置中手动指定的区服、这个客户端的安装路径和它的程序文件表明的区服不一致，因此暂不进行任何自动记录。"
            "安装路径能明确表明区服时以路径为准：如果手动指定的区服选错了，请到设置里清除它；"
            "如果是安装文件夹的名称让软件认错了区服，请把游戏移到名称里不带其他区服字样的文件夹，再重新启动游戏。");
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{QStringLiteral("state"), QStringLiteral("STOPPED")},
                            {QStringLiteral("ffxiv_running"), true},
                            {QStringLiteral("npcap_installed"), true},
                            {QStringLiteral("profile_status"), QStringLiteral("NONE")},
                            {QStringLiteral("region"), QStringLiteral("UNKNOWN")},
                            {QStringLiteral("game_build"), QStringLiteral("2026.10.20.0000.0000")},
                            {QStringLiteral("install_path_readable"), true}};
        backend->extras = {{QStringLiteral("warnings"), QJsonArray{mismatch}},
                           {QStringLiteral("warning_refs"), QJsonArray{QJsonObject{
                                {QStringLiteral("key"), QStringLiteral("capture.game.region_override_mismatch")}}}}};
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.shows(QStringLiteral("openRegionSettingsButton")));
        QTRY_COMPARE(scene.text(QStringLiteral("protocolProfileExplanation")), mismatch);
        QVERIFY(!scene.text(QStringLiteral("protocolProfileExplanation")).contains(QString::fromUtf8("无法从安装路径判断区服")));

        // Once the region is known the card no longer asks for one. An older Collector's note
        // (capture.game.region_override_applied, no longer in the catalogue nor emitted) is an
        // ordinary note in the tools panel, in the words it was sent with.
        const QString applied = QString::fromUtf8(
            "这个客户端的安装路径表明的区服与设置中为它手动指定的区服不一致，已按手动指定的区服处理。"
            "若这不是你想要的，请到设置里清除手动指定的区服。");
        backend->capture.insert(QStringLiteral("region"), QStringLiteral("TC"));
        backend->extras = {{QStringLiteral("warnings"), QJsonArray{applied}},
                           {QStringLiteral("warning_refs"), QJsonArray{QJsonObject{
                                {QStringLiteral("key"), QStringLiteral("capture.game.region_override_applied")}}}}};
        scene.app->refreshStatus();
        QTRY_VERIFY(!scene.shows(QStringLiteral("openRegionSettingsButton")));
        QTRY_VERIFY(scene.shows(QStringLiteral("collectorWarningsList")));
        QVERIFY(scene.visibleTexts().contains(QStringLiteral("· ") + applied));
    }

    void maintainersKeepTheCaptureButtonAndTheirTools()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("listening"));
        QVERIFY(scene.open(true));
        QTRY_VERIFY(scene.shows(QStringLiteral("captureHeaderAction")));
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeaderAction")), scene.app->captureActionLabel());
        QVERIFY(!scene.app->captureActionLabel().isEmpty());
        QVERIFY(!scene.shows(QStringLiteral("captureHeaderStatus")));
        QVERIFY(scene.shows(QStringLiteral("captureMaintainerSection")));
        QVERIFY(scene.shows(QStringLiteral("validationEvidenceCard")));
        QVERIFY(scene.shows(QStringLiteral("candidateValidationCard")));
        QVERIFY(scene.shows(QStringLiteral("captureAdapterTable")));
        QVERIFY(scene.shows(QStringLiteral("captureMetricGrid")));
        QVERIFY(scene.shows(QStringLiteral("liveCaptureStatusBox")));
        QVERIFY(scene.shows(QStringLiteral("offlineReplayRow")));
        QVERIFY(scene.shows(QStringLiteral("validationMarker_pop")));
    }

    // -- 链路 ---------------------------------------------------------------

    void optionalNetworkPathFactsUsePlayerWording_data()
    {
        QTest::addColumn<QJsonValue>("path");
        QTest::addColumn<QString>("expected");
        const auto measured = [](const char *kind) {
            return QJsonObject{{"query_ipv4", "OK"}, {"query_ipv6", "OK"},
                               {"query_adapters", "OK"}, {"kind", QLatin1String(kind)}};
        };
        QTest::newRow("older Collector") << QJsonValue(QJsonValue::Undefined) << QString();
        QTest::newRow("null optional field") << QJsonValue(QJsonValue::Null) << QString();
        QTest::newRow("unmeasured")
            << QJsonValue(QJsonObject{{"query_ipv4", "UNMEASURED"}, {"query_ipv6", "UNMEASURED"},
                                     {"kind", "UNKNOWN"}}) << QString();
        QTest::newRow("kind without measured query")
            << QJsonValue(QJsonObject{{"query_ipv4", "UNMEASURED"}, {"query_ipv6", "UNMEASURED"},
                                     {"kind", "LOOPBACK"}}) << QString();
        QTest::newRow("failed query")
            << QJsonValue(QJsonObject{{"query_ipv4", "FAILED"}, {"query_ipv6", "FAILED"},
                                     {"kind", "UNKNOWN"}}) << QString::fromUtf8("网络路径：暂时无法确认。");
        QTest::newRow("truncated query does not imply no connection")
            << QJsonValue(QJsonObject{{"query_ipv4", "TRUNCATED"}, {"query_ipv6", "OK"},
                                     {"kind", "NO_CONNECTIONS"}}) << QString::fromUtf8("网络路径：暂时无法确认。");
        QTest::newRow("unknown measured path")
            << QJsonValue(measured("UNKNOWN")) << QString::fromUtf8("网络路径：暂时无法确认。");
        QTest::newRow("future kind stays private")
            << QJsonValue(measured("FUTURE_ACCELERATOR_KIND")) << QString::fromUtf8("网络路径：暂时无法确认。");
        QTest::newRow("loopback") << QJsonValue(measured("LOOPBACK"))
            << QString::fromUtf8("网络路径：游戏通过本机回环连接转接。");
        QTest::newRow("local proxy") << QJsonValue(measured("LOCAL"))
            << QString::fromUtf8("网络路径：游戏通过本机转接。");
        QTest::newRow("multiple interfaces") << QJsonValue(measured("MULTIPLE_INTERFACES"))
            << QString::fromUtf8("网络路径：游戏连接经过多个网卡。");
        QTest::newRow("selected interface") << QJsonValue(measured("SELECTED_INTERFACE"))
            << QString::fromUtf8("网络路径：游戏连接在正在读取的网卡上。");
        QTest::newRow("other interface") << QJsonValue(measured("OTHER_INTERFACE"))
            << QString::fromUtf8("网络路径：游戏连接所在的网卡没有在读取。");
        QTest::newRow("unmapped") << QJsonValue(measured("UNMAPPED"))
            << QString::fromUtf8("网络路径：暂未找到游戏连接所在的网卡。");
        QTest::newRow("IPv6 only is unsupported") << QJsonValue(measured("IPV6_ONLY"))
            << QString::fromUtf8("网络路径：仅检测到 IPv6 连接，当前暂不支持读取。");
        QTest::newRow("no connection measured") << QJsonValue(measured("NO_CONNECTIONS"))
            << QString::fromUtf8("网络路径：暂未检测到游戏连接。");
        auto mixed = measured("SELECTED_INTERFACE");
        mixed.insert(QStringLiteral("ipv6_connections"), 1);
        mixed.insert(QStringLiteral("ipv6_capture_supported"), false);
        QTest::newRow("mixed IPv4 and IPv6 keeps the capability limit") << QJsonValue(mixed)
            << QString::fromUtf8("网络路径：游戏连接在正在读取的网卡上。\n检测到的 IPv6 连接暂不支持读取。");
        mixed.insert(QStringLiteral("capture_open_failures"), 1);
        QTest::newRow("partial coverage does not replace IPv6 warning") << QJsonValue(mixed)
            << QString::fromUtf8("网络路径：游戏连接在正在读取的网卡上。\n检测到的 IPv6 连接暂不支持读取。\n部分网络路径未能监听，请重新检测网卡或导出诊断报告。");
        mixed.insert(QStringLiteral("query_ipv4"), QStringLiteral("FAILED"));
        mixed.remove(QStringLiteral("capture_open_failures"));
        QTest::newRow("known IPv6 limitation survives incomplete IPv4 query") << QJsonValue(mixed)
            << QString::fromUtf8("网络路径：暂时无法确认。\n检测到的 IPv6 连接暂不支持读取。");
        auto ipv6 = measured("IPV6_ONLY");
        ipv6.insert(QStringLiteral("ipv6_connections"), 1);
        ipv6.insert(QStringLiteral("ipv6_capture_supported"), false);
        QTest::newRow("IPv6 only does not repeat the warning") << QJsonValue(ipv6)
            << QString::fromUtf8("网络路径：仅检测到 IPv6 连接，当前暂不支持读取。");
        auto noIPv6 = measured("SELECTED_INTERFACE");
        noIPv6.insert(QStringLiteral("ipv6_connections"), 0);
        noIPv6.insert(QStringLiteral("ipv6_capture_supported"), false);
        QTest::newRow("no IPv6 connection needs no capability warning") << QJsonValue(noIPv6)
            << QString::fromUtf8("网络路径：游戏连接在正在读取的网卡上。");
        auto partial = measured("OTHER_INTERFACE");
        partial.insert(QStringLiteral("capture_open_failures"), 1);
        partial.insert(QStringLiteral("candidate_limit_reached"), true);
        QTest::newRow("partial capture and bounded candidates") << QJsonValue(partial)
            << QString::fromUtf8("网络路径：游戏连接所在的网卡没有在读取。\n部分网络路径未能监听，请重新检测网卡或导出诊断报告。\n网卡较多，目前仅监听部分候选路径。");
        auto raw = measured("LOCAL");
        raw.insert(QStringLiteral("capture_open_failures"), QStringLiteral("ERR_NPF_127.0.0.1"));
        raw.insert(QStringLiteral("adapter_name"), QStringLiteral("NPF_PRIVATE_DEVICE"));
        raw.insert(QStringLiteral("local_address"), QStringLiteral("192.0.2.51:54000"));
        QTest::newRow("unknown raw properties are never displayed") << QJsonValue(raw)
            << QString::fromUtf8("网络路径：游戏通过本机转接。");
    }

    void optionalNetworkPathFactsUsePlayerWording()
    {
        QFETCH(QJsonValue, path);
        QFETCH(QString, expected);
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{"state", "RUNNING"}, {"ffxiv_running", true},
                            {"ffxiv_process_id", 18244}, {"npcap_installed", true},
                            {"profile_status", "VERIFIED"}};
        if (!path.isUndefined())
            backend->capture.insert(QStringLiteral("network_path"), path);
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.text(QStringLiteral("captureNetworkPathSummary")), expected);
        QCOMPARE(scene.shows(QStringLiteral("captureNetworkPathSummary")), !expected.isEmpty());
        const QString summary = scene.text(QStringLiteral("captureNetworkPathSummary"));
        for (const auto &raw : {QStringLiteral("FUTURE_ACCELERATOR_KIND"), QStringLiteral("NPF_"),
                                QStringLiteral("192.0.2.51"), QStringLiteral("127.0.0.1"),
                                QStringLiteral("ERR_")})
            QVERIFY2(!summary.contains(raw), qPrintable(summary));
    }

    void networkPathSummaryUpdatesAndClearsWithCollectorFacts()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{"state", "RUNNING"}, {"ffxiv_running", true},
                            {"ffxiv_process_id", 18244}, {"npcap_installed", true},
                            {"profile_status", "VERIFIED"},
                            {"network_path", QJsonObject{{"query_ipv4", "OK"}, {"query_ipv6", "OK"},
                                                          {"kind", "LOOPBACK"}}}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.text(QStringLiteral("captureNetworkPathSummary")),
                     QString::fromUtf8("网络路径：游戏通过本机回环连接转接。"));
        backend->capture.insert(QStringLiteral("network_path"),
                                QJsonObject{{"query_ipv4", "OK"}, {"query_ipv6", "OK"}, {"kind", "IPV6_ONLY"}});
        scene.app->refreshStatus();
        QTRY_COMPARE(scene.text(QStringLiteral("captureNetworkPathSummary")),
                     QString::fromUtf8("网络路径：仅检测到 IPv6 连接，当前暂不支持读取。"));
        backend->capture.remove(QStringLiteral("network_path"));
        scene.app->refreshStatus();
        QTRY_VERIFY(!scene.shows(QStringLiteral("captureNetworkPathSummary")));
        QCOMPARE(scene.text(QStringLiteral("captureNetworkPathSummary")), QString());
    }

    void networkPathFactsDisappearWhenCollectorDisconnects()
    {
        PageScene scene;
        auto *backend = scene.fake<UnreadableBackend>();
        backend->connected = true;
        backend->statusReadable = true;
        backend->capture = {{"state", "RUNNING"}, {"ffxiv_running", true},
                            {"ffxiv_process_id", 18244}, {"npcap_installed", true},
                            {"profile_status", "VERIFIED"},
                            {"network_path", QJsonObject{{"query_ipv4", "OK"}, {"query_ipv6", "OK"},
                                                          {"kind", "LOCAL"}}}};
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.shows(QStringLiteral("captureNetworkPathSummary")));
        backend->setConnected(false);
        QTRY_VERIFY(!scene.shows(QStringLiteral("captureNetworkPathSummary")));
        QCOMPARE(scene.text(QStringLiteral("captureNetworkPathSummary")), QString());
    }

    void networkPathWarningsWrapWithinTheHero_data()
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

    void networkPathWarningsWrapWithinTheHero()
    {
        QFETCH(bool, dark);
        QFETCH(QString, language);
        const ScopedCatalogue catalogue(language);
        QVERIFY2(catalogue.loaded(), qPrintable(catalogue.path()));
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{"state", "RUNNING"}, {"ffxiv_running", true},
                            {"ffxiv_process_id", 18244}, {"npcap_installed", true},
                            {"profile_status", "VERIFIED"},
                            {"network_path", QJsonObject{{"query_ipv4", "OK"}, {"query_ipv6", "OK"},
                                                          {"kind", "LOOPBACK"}, {"capture_open_failures", 1},
                                                          {"candidate_limit_reached", true}}}};
        QVERIFY(scene.open());
        if (scene.app->isDark() != dark)
            scene.app->toggleTheme();
        auto *window = qobject_cast<QQuickWindow *>(scene.root.get());
        QVERIFY(window);
        window->setWidth(900);
        auto *summary = scene.item(QStringLiteral("captureNetworkPathSummary"));
        auto *hero = scene.item(QStringLiteral("captureHeroPanel"));
        QVERIFY(summary && hero);
        QTRY_VERIFY(summary->isVisible() && summary->width() > 0 && summary->height() > 0);
        const QStringList expected{
            QCoreApplication::translate("CaptureHeroPanel", "网络路径：游戏通过本机回环连接转接。"),
            QCoreApplication::translate("CaptureHeroPanel", "部分网络路径未能监听，请重新检测网卡或导出诊断报告。"),
            QCoreApplication::translate("CaptureHeroPanel", "网卡较多，目前仅监听部分候选路径。")};
        QCOMPARE(summary->property("text").toString(), expected.join(QLatin1Char('\n')));
        if (language != QLatin1String("zh_CN"))
            QVERIFY(!summary->property("text").toString().contains(QString::fromUtf8("网络路径")));
        QTRY_VERIFY(summary->height() + 1 >= summary->property("paintedHeight").toReal());
        QTRY_VERIFY(summary->mapToItem(hero, QPointF(0, summary->height())).y() <= hero->height() + 1);
        const QPointF topLeft = summary->mapToItem(hero, QPointF());
        QVERIFY(topLeft.x() >= 0 && topLeft.x() + summary->width() <= hero->width() + 1);
        const QString evidence = qEnvironmentVariable("MR_NETWORK_PATH_EVIDENCE_DIR");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            QTest::qWait(150);
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(
                QStringLiteral("network-path-warnings-%1.png")
                    .arg(QString::fromLatin1(QTest::currentDataTag())))));
        }
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(CapturePage)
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
    CapturePageTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "CapturePageTests.moc"
