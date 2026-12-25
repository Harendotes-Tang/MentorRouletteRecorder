// The 捕获诊断 page's headline verdicts: which fact outranks which (silence, errors, calibration), the
// pointer to the page's own cards, the evidence round pausing recording, and the tools row.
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
class CaptureHeroVerdictTests : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // The shipping QML straight from the source tree, as the other page suites load it.
        QVERIFY(mrtest::registerShippingQml());
    }


    // -- vocabulary -----------------------------------------------------------

    void captureSilenceOutranksObservingCalibration_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<QString>("provenance");
        QTest::newRow("downloaded-dark") << true << QStringLiteral("PUBLISHED");
        QTest::newRow("downloaded-light") << false << QStringLiteral("PUBLISHED");
        QTest::newRow("imported-dark") << true << QStringLiteral("IMPORTED");
        QTest::newRow("imported-light") << false << QStringLiteral("IMPORTED");
    }

    void captureSilenceOutranksObservingCalibration()
    {
        QFETCH(bool, dark);
        QFETCH(QString, provenance);
        const QVariantMap hintRef = mrtest::textRef("capture.hint.no_ownership");
        const QString hint = mr::collector_text::chinese(hintRef);
        QVERIFY(!hint.isEmpty());
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{"state", "RUNNING"}, {"ffxiv_running", true},
                            {"ffxiv_process_id", 8544}, {"npcap_installed", true},
                            {"adapter_id", "issue38-adapter"}, {"adapter_name", QString::fromUtf8("以太网")},
                            {"profile_status", "UNSUPPORTED_BUILD"}, {"region", "CN"},
                            {"game_build", "2026.10.06.0000.0000"},
                            {"messages_decoded", 0}, {"decode_errors", 0},
                            {"raw_packets_observed", 1763421}, {"uptime_ms", 6428057},
                            {"silent_reason", "NO_STREAM_OWNERSHIP"}, {"hint", hint},
                            {"hint_ref", QJsonObject::fromVariantMap(hintRef)},
                            {"calibration", QJsonObject{{"state", "OBSERVING"},
                                 {"game_build", "2026.10.06.0000.0000"},
                                 {"blockers", QJsonArray{QString::fromUtf8("请在游戏里申请一次随机任务。")}},
                                 {"shared", QJsonObject{{"phase", "VERIFYING"},
                                      {"candidates", QJsonArray{QJsonObject{{"match_source", "MARKER_OFFSET"},
                                           {"provenance", provenance}}}}}},
                                 {"progress", QJsonObject{{"finder_request_seen", true}}}}}};
        QVERIFY(scene.open());
        if (scene.app->isDark() != dark) scene.app->toggleTheme();
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("listening_silent"));
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeaderStatusText")), QString::fromUtf8("暂时读不到游戏数据"));
        QCOMPARE(scene.text(QStringLiteral("captureHeroText")), hint);
        QCOMPARE(scene.text(QStringLiteral("captureChainSummary")),
                 QString::fromUtf8("暂时读不到游戏数据 · 请查看上方说明"));
        QVERIFY(scene.shows(QStringLiteral("calibrationCard")));
        QVERIFY(!scene.shows(QStringLiteral("calibrationHeadline")));
        QVERIFY(!scene.shows(QStringLiteral("calibrationExplanation")));
        QVERIFY(!scene.shows(QStringLiteral("sharedCalibrationHeadline")));
        QVERIFY(!scene.shows(QStringLiteral("sharedCalibrationDetail")));
        const QString visible = scene.visibleTexts().join(QLatin1Char('\n'));
        QVERIFY(visible.contains(QString::fromUtf8("无法继续校准")));
        QVERIFY(!visible.contains(QString::fromUtf8("请在游戏里申请一次随机任务")));
        // Neither the summary nor the headline of a calibration under way (audit 2026-12-06, K4-3).
        QVERIFY(!visible.contains(QString::fromUtf8("正在校准 · 进度见")));
        QVERIFY(!visible.contains(QString::fromUtf8("正在校准当前游戏版本")));
        QVERIFY(!visible.contains(QString::fromUtf8("有 FF14 连接")));
        QVERIFY(!visible.contains(QString::fromUtf8("照常完成一次随机任务")));
        QVERIFY(!visible.contains(QString::fromUtf8("请申请随机任务并进入副本")));

        const QString evidence = qEnvironmentVariable("MR_CAPTURE_RECOVERY_EVIDENCE_DIR");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            auto *window = qobject_cast<QQuickWindow *>(scene.root.get());
            QVERIFY(window);
            QTest::qWait(150);
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(
                QStringLiteral("issue38-calibration-no-ownership-%1-%2.png")
                    .arg(provenance.toLower(), dark ? QStringLiteral("dark") : QStringLiteral("light")))));
        }

        backend->capture["silent_reason"] = "NONE";
        backend->capture["messages_decoded"] = 10;
        scene.app->recording()->refresh();
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("calibrating"));
        QTRY_VERIFY(scene.shows(QStringLiteral("sharedCalibrationDetail")));
        QTRY_VERIFY(scene.visibleTexts().join(QLatin1Char('\n')).contains(
            QString::fromUtf8("请在游戏里申请一次随机任务")));
        QVERIFY(scene.app->calibration()->progress().value(QStringLiteral("finder_request_seen")).toBool());
    }

    // A capture error outranks a finished calibration, as it does in
    // AutomaticRecordingController::project(): the badge and the hero say
    // 无法自动记录, the calibration row says its own sentence, and the error code
    // this build has no wording for never reaches the page.
    void aCaptureErrorOutranksAFinishedCalibrationAndNamesNoCode()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{QStringLiteral("state"), QStringLiteral("RUNNING")},
                            {QStringLiteral("ffxiv_running"), true},
                            {QStringLiteral("ffxiv_process_id"), 18244},
                            {QStringLiteral("npcap_installed"), true},
                            {QStringLiteral("profile_status"), QStringLiteral("VERIFIED")},
                            {QStringLiteral("profile_origin"), QStringLiteral("LOCAL_CALIBRATION")},
                            {QStringLiteral("region"), QStringLiteral("CN")},
                            {QStringLiteral("game_build"), QStringLiteral("2026.09.01.0000.0000")},
                            {QStringLiteral("last_error_code"), QStringLiteral("ERR_BRAND_NEW_CODE")},
                            {QStringLiteral("calibration"), QJsonObject{
                                 {QStringLiteral("state"), QStringLiteral("DONE")},
                                 {QStringLiteral("game_build"), QStringLiteral("2026.09.01.0000.0000")},
                                 {QStringLiteral("blockers"), QJsonArray()},
                                 {QStringLiteral("events"), QJsonArray()},
                                 {QStringLiteral("progress"), QJsonObject()}}}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("blocked"));
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeaderStatusText")), QString::fromUtf8("无法自动记录"));
        QCOMPARE(scene.text(QStringLiteral("captureHeroHeadline")), QString::fromUtf8("暂时不会自动记录"));
        const QString text = scene.text(QStringLiteral("captureHeroText"));
        QVERIFY2(!text.contains(QStringLiteral("ERR_")), qPrintable(text));
        // On 捕获诊断 itself the sentence does not send the player to 捕获诊断 (review K2-3).
        QVERIFY2(!text.contains(QString::fromUtf8("捕获诊断")), qPrintable(text));
        QVERIFY2(text.endsWith(QString::fromUtf8("。")), qPrintable(text));
        QVERIFY(scene.shows(QStringLiteral("calibrationCard")));
        QVERIFY(scene.shows(QStringLiteral("calibrationHeadline")));
    }

    // Review K2-3: the controller's pointer to 「捕获诊断」 is dropped wherever it stands in
    // the sentence, and the rest of the sentence stays.
    void theHeroDropsThePointerToItsOwnPage_data()
    {
        QTest::addColumn<QString>("language");
        QTest::addColumn<QString>("message");
        QTest::addColumn<QString>("expected");
        const QString zh = QStringLiteral("zh_CN");
        QTest::newRow("closing") << zh << QString::fromUtf8("暂时不能自动记录。网卡打不开。 请查看「捕获诊断」。")
                                 << QString::fromUtf8("暂时不能自动记录。网卡打不开。");
        QTest::newRow("clause") << zh << QString::fromUtf8("自动寻找网络路径未能恢复读取，请查看「捕获诊断」中的说明。")
                                << QString::fromUtf8("自动寻找网络路径未能恢复读取。");
        QTest::newRow("then") << zh << QString::fromUtf8("找不到游戏的安装位置，暂时不能自动记录。请确认游戏已启动，再查看「捕获诊断」。")
                              << QString::fromUtf8("找不到游戏的安装位置，暂时不能自动记录。请确认游戏已启动。");
        QTest::newRow("middle") << zh << QString::fromUtf8("还没有适用于当前游戏版本的支持文件，暂时不能自动记录。请查看「捕获诊断」，期间可以先手动记录。")
                                << QString::fromUtf8("还没有适用于当前游戏版本的支持文件，暂时不能自动记录。期间可以先手动记录。");
        QTest::newRow("or") << zh << QString::fromUtf8("没能开启自动记录，请点「重试自动记录」或查看「捕获诊断」。管道已断开。")
                            << QString::fromUtf8("没能开启自动记录，请点「重试自动记录」。管道已断开。");
        QTest::newRow("also") << zh << QString::fromUtf8("暂时不能自动记录。请查看「捕获诊断」，也可以回到游戏标题画面后重新登录。")
                              << QString::fromUtf8("暂时不能自动记录。可以回到游戏标题画面后重新登录。");
        QTest::newRow("traditional") << zh << QString::fromUtf8("暫時無法自動記錄。網卡打不開。 請檢視「擷取診斷」。")
                                     << QString::fromUtf8("暫時無法自動記錄。網卡打不開。");
        QTest::newRow("before 5ee8133") << zh << QString::fromUtf8("暂时不能自动记录，请查看诊断。")
                                        << QString::fromUtf8("暂时不能自动记录。");
        // An instruction that names the page is not a pointer (capture.hint.no_packets).
        // It names the button by its label (audit 2026-12-06, K2-4).
        const QString noPackets = QString::fromUtf8("当前监听路径没有收到游戏流量。请在「捕获诊断」点「重新检测网卡」，重新检测网络路径；仍无法恢复时，请导出诊断报告。");
        QTest::newRow("no_packets") << zh << noPackets << noPackets;

        // The other interface languages (review RV4-1): only a sentence that is
        // nothing but the pointer goes; one that also says what to do stays whole.
        const QString en = QStringLiteral("en");
        const QString enNoPackets = QString::fromUtf8("No game traffic has been received on the monitored network paths. Click “Check adapters again” in “Diagnostics” to rescan the network paths. If the app still can't read game data, export a diagnostic report.");
        QTest::newRow("en no_packets") << en << enNoPackets << enNoPackets;
        QTest::newRow("en closing") << en << QString::fromUtf8("Automatic recording is unavailable for now. The adapter cannot be opened. See “Diagnostics”.")
                                    << QStringLiteral("Automatic recording is unavailable for now. The adapter cannot be opened.");
        QTest::newRow("en instructions") << en << QString::fromUtf8("The app still can't read game data after searching for a network path automatically. See the instructions in “Diagnostics”.")
                                         << QStringLiteral("The app still can't read game data after searching for a network path automatically.");
        const QString enThen = QString::fromUtf8("Can't find where the game is installed, so its version can't be confirmed and automatic recording is unavailable for now. Make sure the game is running, then see “Diagnostics”.");
        QTest::newRow("en then") << en << enThen << enThen;
        const QString enMeanwhile = QString::fromUtf8("There's no support file for this game version yet, so automatic recording is unavailable for now. See “Diagnostics”; meanwhile you can record manually.");
        QTest::newRow("en meanwhile") << en << enMeanwhile << enMeanwhile;
        const QString ja = QStringLiteral("ja");
        QTest::newRow("ja closing") << ja << QString::fromUtf8("現在は自動記録できません。アダプターを開けません。 「キャプチャ診断」を確認してください。")
                                    << QString::fromUtf8("現在は自動記録できません。アダプターを開けません。");
        QTest::newRow("ja middle") << ja << QString::fromUtf8("現在のゲームバージョンに使える対応ファイルがまだないため、自動記録できません。「キャプチャ診断」を確認してください。その間は手動で記録できます。")
                                   << QString::fromUtf8("現在のゲームバージョンに使える対応ファイルがまだないため、自動記録できません。その間は手動で記録できます。");
        const QString jaThen = QString::fromUtf8("ゲームのインストール先が見つからず、バージョンを確認できないため、自動記録できません。ゲームが起動していることを確かめてから、「キャプチャ診断」を確認してください。");
        QTest::newRow("ja then") << ja << jaThen << jaThen;
        const QString tw = QStringLiteral("zh_TW");
        const QString twNoPackets = QString::fromUtf8("目前監聽的路徑沒有收到遊戲流量。請在「擷取診斷」點「重新偵測網路卡」，重新偵測網路路徑；仍無法恢復時，請匯出診斷報告。");
        QTest::newRow("zh_TW no_packets") << tw << twNoPackets << twNoPackets;
        QTest::newRow("zh_TW closing") << tw << QString::fromUtf8("暫時無法自動記錄。網卡打不開。 請檢視「擷取診斷」。")
                                       << QString::fromUtf8("暫時無法自動記錄。網卡打不開。");
    }

    void theHeroDropsThePointerToItsOwnPage()
    {
        QFETCH(QString, language);
        QFETCH(QString, message);
        QFETCH(QString, expected);
        const ScopedCatalogue catalogue(language);
        QVERIFY2(catalogue.loaded(), qPrintable(catalogue.path()));
        PageScene scene;
        QVERIFY(scene.open());
        auto *hero = scene.item(QStringLiteral("captureHeroPanel"));
        QVERIFY(hero);
        auto *copy = hero->property("copy").value<QObject *>();
        QVERIFY(copy);
        QVariant result;
        QVERIFY(QMetaObject::invokeMethod(copy, "withoutPagePointer", Q_RETURN_ARG(QVariant, result),
                                          Q_ARG(QVariant, message)));
        QCOMPARE(result.toString(), expected);
    }

    // Review K2-4: while a 采证 round holds the capture the page says so - not 检查中, and
    // not 正在启动监听.
    // Review RV4-2: only a supported version records again once the round stops; on a
    // new region nothing is paused, and the page does not promise it.
    void anEvidenceRoundPausesRecordingInWords_data()
    {
        QTest::addColumn<QString>("profile");
        QTest::addColumn<QString>("region");
        QTest::addColumn<QString>("headline");
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("summary");
        // The Collector's reason for UNSUPPORTED_BUILD (GetProtocolProfileStatus.message_ref).
        QTest::addColumn<QString>("reasonKey");
        QTest::newRow("verified-cn") << QStringLiteral("VERIFIED") << QStringLiteral("CN")
                                     << QString::fromUtf8("新区服采证进行中，自动记录已暂停")
                                     << QString::fromUtf8("停止采证后会恢复自动记录。")
                                     << QString::fromUtf8("正在采证 · 停止采证后恢复自动记录")
                                     << QString();
        // Audit 2026-11-20, K4-2: a region without support is not called an unsupported version.
        QTest::newRow("unsupported-tc") << QStringLiteral("UNSUPPORTED_BUILD") << QStringLiteral("TC")
                                        << QString::fromUtf8("新区服采证进行中")
                                        << QString::fromUtf8("停止采证后恢复正常检测；这个区服暂不自动记录。")
                                        << QString::fromUtf8("正在采证 · 停止采证后恢复正常检测")
                                        << QStringLiteral("profile.unavailable.region_unsupported");
        QTest::newRow("patched-cn") << QStringLiteral("UNSUPPORTED_BUILD") << QStringLiteral("CN")
                                    << QString::fromUtf8("新区服采证进行中")
                                    << QString::fromUtf8("停止采证后恢复正常检测；当前游戏版本暂不自动记录。")
                                    << QString::fromUtf8("正在采证 · 停止采证后恢复正常检测")
                                    << QStringLiteral("profile.unavailable.build_unsupported");
    }

    void anEvidenceRoundPausesRecordingInWords()
    {
        QFETCH(QString, profile);
        QFETCH(QString, region);
        QFETCH(QString, headline);
        QFETCH(QString, text);
        QFETCH(QString, summary);
        QFETCH(QString, reasonKey);
        const QString build = QStringLiteral("2026.09.01.0000.0000");
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{QStringLiteral("state"), QStringLiteral("STOPPED")},
                            {QStringLiteral("ffxiv_running"), true},
                            {QStringLiteral("ffxiv_process_id"), 18244},
                            {QStringLiteral("npcap_installed"), true},
                            {QStringLiteral("profile_status"), profile},
                            {QStringLiteral("region"), region},
                            {QStringLiteral("game_build"), build}};
        if (!reasonKey.isEmpty())
            backend->profile = {{QStringLiteral("status"), profile},
                             {QStringLiteral("region"), region},
                             {QStringLiteral("game_build"), build},
                             {QStringLiteral("message"), QString::fromUtf8("采集服务的说明。")},
                             {QStringLiteral("message_ref"), QJsonObject{{QStringLiteral("key"), reasonKey}}}};
        backend->validation = {{QStringLiteral("active"), true},
                               {QStringLiteral("state"), QStringLiteral("RECORDING")},
                               {QStringLiteral("reason"), QStringLiteral("RECORDING")},
                               {QStringLiteral("session_id"), QStringLiteral("round-observing")}};
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.app->validationActive());
        scene.app->recording()->setUserObservation(true);
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("observing"));
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeroHeadline")), headline);
        QTRY_COMPARE(scene.app->regionUnsupported(),
                     reasonKey == QLatin1String("profile.unavailable.region_unsupported"));
        // regionUnsupported is notified with the status (audit 2026-11-20, K4-5): read it again.
        scene.app->refreshStatus();
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeroText")), text);
        QCOMPARE(scene.text(QStringLiteral("captureHeaderStatusText")), QString::fromUtf8("采证中"));
        QCOMPARE(scene.text(QStringLiteral("captureChainSummary")), summary);
        const QString page = scene.visibleTexts().join(QLatin1Char('\n'));
        QVERIFY2(!page.contains(QString::fromUtf8("正在启动监听")), qPrintable(page));
        QVERIFY2(!page.contains(QString::fromUtf8("正在检查能否自动记录")), qPrintable(page));
    }

    // Owner, 2026-11-20: a client of a region without any support (繁中服, 国际服) is not a
    // patched version waiting for calibration. Every place says "region", the card says
    // calibration will not start, and 采证步骤 opens 新区服采证. A patched build of a
    // supported region keeps the version wording and gets no such button.
    void anUnsupportedRegionIsNotCalledAnUnsupportedVersion_data()
    {
        QTest::addColumn<QString>("region");
        QTest::addColumn<bool>("regionIsTheReason");
        QTest::newRow("tc") << QStringLiteral("TC") << true;
        QTest::newRow("global") << QStringLiteral("GLOBAL") << true;
        QTest::newRow("patched cn") << QStringLiteral("CN") << false;
    }

    void anUnsupportedRegionIsNotCalledAnUnsupportedVersion()
    {
        QFETCH(QString, region);
        QFETCH(bool, regionIsTheReason);
        const QString build = QStringLiteral("2026.09.01.0000.0000");
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{QStringLiteral("state"), QStringLiteral("STOPPED")},
                            {QStringLiteral("ffxiv_running"), true},
                            {QStringLiteral("ffxiv_process_id"), 18244},
                            {QStringLiteral("npcap_installed"), true},
                            {QStringLiteral("profile_status"), QStringLiteral("UNSUPPORTED_BUILD")},
                            {QStringLiteral("region"), region},
                            {QStringLiteral("game_build"), build}};
        const QString key = regionIsTheReason ? QStringLiteral("profile.unavailable.region_unsupported")
                                              : QStringLiteral("profile.unavailable.build_unsupported");
        backend->profile = {{QStringLiteral("status"), QStringLiteral("UNSUPPORTED_BUILD")},
                            {QStringLiteral("region"), region},
                            {QStringLiteral("game_build"), build},
                            {QStringLiteral("message"), QString::fromUtf8("采集服务的说明。")},
                            {QStringLiteral("message_ref"), QJsonObject{{QStringLiteral("key"), key}}}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("blocked"));
        QTRY_COMPARE(scene.app->regionUnsupported(), regionIsTheReason);
        const QString regionSummary = QString::fromUtf8("这个区服暂不支持自动记录");
        const QString versionSummary = QString::fromUtf8("当前游戏版本暂不支持自动记录");
        QTRY_COMPARE(scene.text(QStringLiteral("captureChainSummary")),
                     regionIsTheReason ? regionSummary : versionSummary);
        // The sentence of the modal notice and of 总览, said again once the reason is known.
        QTRY_COMPARE(scene.app->recording()->message().contains(QString::fromUtf8("这个区服")), regionIsTheReason);
        QCOMPARE(scene.app->recording()->message().contains(QString::fromUtf8("当前游戏版本")), !regionIsTheReason);
        const QString page = scene.visibleTexts().join(QLatin1Char('\n'));
        QCOMPARE(page.contains(QString::fromUtf8("区服未适配")), regionIsTheReason);
        QCOMPARE(page.contains(QString::fromUtf8("版本不支持")), !regionIsTheReason);
        QCOMPARE(page.contains(QString::fromUtf8("校准不会自动开始")), regionIsTheReason);
        QVERIFY2(!page.contains(QStringLiteral("profile.unavailable")), qPrintable(page));
        QCOMPARE(scene.shows(QStringLiteral("protocolEvidenceButton")), regionIsTheReason);
        QVERIFY(!scene.shows(QStringLiteral("calibrationCard")));
        if (!regionIsTheReason)
            return;
        QVERIFY(!scene.page->property("observationGuideExpanded").toBool());
        // The page was last opened for 角色识别: the button still opens the region round
        // (audit 2026-11-20, K4-1).
        auto *evidence = findVisualItem(scene.page, QStringLiteral("templateObservationGuideCard"));
        QVERIFY(evidence);
        auto *session = evidence->property("session").value<QObject *>();
        QVERIFY(session);
        session->setProperty("purpose", QStringLiteral("identity"));
        QVERIFY(session->property("identity").toBool());
        QVERIFY(QMetaObject::invokeMethod(scene.item(QStringLiteral("protocolEvidenceButton")), "clicked"));
        QTRY_VERIFY(scene.page->property("observationGuideExpanded").toBool());
        QCOMPARE(session->property("purpose").toString(), QStringLiteral("region"));
        QVERIFY(!session->property("identity").toBool());
    }

    // Review K2-4: a verified build the recording controller has blocked is not 「正在启动监听…」.
    void aBlockedVerifiedBuildIsNotStartingToListen()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{QStringLiteral("state"), QStringLiteral("STOPPED")},
                            {QStringLiteral("ffxiv_running"), true},
                            {QStringLiteral("ffxiv_process_id"), 18244},
                            {QStringLiteral("npcap_installed"), true},
                            {QStringLiteral("profile_status"), QStringLiteral("VERIFIED")},
                            {QStringLiteral("region"), QStringLiteral("CN")},
                            {QStringLiteral("game_build"), QStringLiteral("2026.09.01.0000.0000")}};
        // Follow-the-game is off and the Collector does not take it: the controller blocks.
        backend->settings = {{QStringLiteral("follow_game"), false}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("blocked"));
        QTRY_COMPARE(scene.text(QStringLiteral("captureChainSummary")),
                     QString::fromUtf8("暂时不会自动记录 · 见上方说明"));
        const QString hero = scene.text(QStringLiteral("captureHeroText"));
        QVERIFY2(hero.contains(QString::fromUtf8("重试自动记录")), qPrintable(hero));
        QVERIFY2(!hero.contains(QString::fromUtf8("捕获诊断")), qPrintable(hero));
    }

    void aSilentCaptureDoesNotPointAtItsOwnPage()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{QStringLiteral("state"), QStringLiteral("RUNNING")},
                            {QStringLiteral("ffxiv_running"), true},
                            {QStringLiteral("ffxiv_process_id"), 18244},
                            {QStringLiteral("npcap_installed"), true},
                            {QStringLiteral("adapter_id"), QStringLiteral("silent-adapter")},
                            {QStringLiteral("profile_status"), QStringLiteral("VERIFIED")},
                            {QStringLiteral("region"), QStringLiteral("CN")},
                            {QStringLiteral("game_build"), QStringLiteral("2026.09.01.0000.0000")},
                            {QStringLiteral("messages_decoded"), 0},
                            {QStringLiteral("decode_errors"), 7}};
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.app->captureSilent());
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeroHeadline")),
                     QString::fromUtf8("暂时读不到游戏数据"));
        // Audit 2026-12-06, I1-3: player words, no decoder term, and a next step even with the
        // pointer to this page gone. The dashboard reads the same sentence with its pointer.
        QCOMPARE(scene.text(QStringLiteral("captureHeroText")),
                 QString::fromUtf8("已收到游戏网络数据，但还读不出内容，暂时不能自动记录。软件正在确认原因，请稍候。"));
        QVERIFY(!scene.app->captureHealthText().contains(QString::fromUtf8("解码")));
        QVERIFY(scene.app->captureHealthText().contains(QString::fromUtf8("捕获诊断")));
        // Listening began after the game had connected: logging in again is the way out.
        backend->capture["preexisting_connections"] = 2;
        scene.app->refreshStatus();
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeroText")),
                     QString::fromUtf8("已收到游戏网络数据，但还读不出内容，暂时不能自动记录。开始监听时游戏已有连接，请保持本软件开启，回到游戏标题画面重新登录。"));
        backend->capture.remove(QStringLiteral("preexisting_connections"));

        // Existing decode failures must not replace a measured reason from the Collector.
        backend->capture["silent_reason"] = "NO_STREAM_OWNERSHIP";
        const auto ref = mrtest::textRef("capture.hint.no_ownership");
        backend->capture["hint_ref"] = QJsonObject::fromVariantMap(ref);
        scene.app->recording()->refresh();
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeroText")), mr::collector_text::chinese(ref));
    }

    // Review K2-2 / P-5: the tools row says 已保存 only for a round the 采证 page itself
    // calls saved - not a cancelled wait, not a file without its checksum, not a round the
    // page has moved past with 开始下一轮.
    void theToolsRowFollowsTheEvidenceRound()
    {
        const QString sha = QStringLiteral("9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08");
        const auto completed = [](const QString &reason, const QString &trace, const QString &hash) {
            const QJsonValue null(QJsonValue::Null);
            return QJsonObject{{QStringLiteral("active"), false},
                               {QStringLiteral("state"), QStringLiteral("COMPLETED")},
                               {QStringLiteral("reason"), reason},
                               {QStringLiteral("message"), QString()},
                               {QStringLiteral("session_id"), QStringLiteral("round-tools")},
                               {QStringLiteral("trace_path"), trace.isEmpty() ? null : QJsonValue(trace)},
                               {QStringLiteral("sha256_path"), hash.isEmpty() ? null : QJsonValue(trace + QStringLiteral(".sha256"))},
                               {QStringLiteral("sha256"), hash.isEmpty() ? null : QJsonValue(hash)}};
        };
        const QString trace = QStringLiteral("D:/MentorRecorder/data/validation/trace.jsonl");
        PageScene scene;
        auto *source = scene.fake<CaptureBackend>();
        source->capture = {{QStringLiteral("state"), QStringLiteral("STOPPED")},
                           {QStringLiteral("ffxiv_running"), false},
                           {QStringLiteral("npcap_installed"), true},
                           {QStringLiteral("profile_status"), QStringLiteral("UNSUPPORTED_BUILD")},
                           {QStringLiteral("region"), QStringLiteral("GLOBAL")},
                           {QStringLiteral("game_build"), QStringLiteral("2026.09.01.0000.0000")}};
        source->validation = completed(QStringLiteral("CANCELLED"), QString(), QString());
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->validationState(), QStringLiteral("COMPLETED"));
        auto *row = scene.item(QStringLiteral("templateObservationGuideRow"));
        QVERIFY(row);
        const QString standing = QString::fromUtf8("按步骤采集报文元数据，未适配的区服仍不正式记录");
        QTRY_COMPARE(row->property("description").toString(), standing);
        QCOMPARE(scene.text(QStringLiteral("templateObservationGuideButton")), QString::fromUtf8("采证步骤"));

        // A trace without its checksum file: ended, not saved.
        source->validation = completed(QStringLiteral("COMPLETED"), trace, QString());
        scene.app->refreshCaptureValidation();
        QTRY_COMPARE(row->property("description").toString(), QString::fromUtf8("已结束，文件不完整"));
        QCOMPARE(scene.text(QStringLiteral("templateObservationGuideButton")), QString::fromUtf8("继续"));

        // A failed round says so, as the page does (review RV4-4).
        QJsonObject failed = completed(QStringLiteral("FAILED"), QString(), QString());
        failed.insert(QStringLiteral("state"), QStringLiteral("FAILED"));
        failed.insert(QStringLiteral("session_id"), QStringLiteral("round-failed"));
        failed.insert(QStringLiteral("error_code"), QStringLiteral("ERR_CAPTURE_START_FAILED"));
        source->validation = failed;
        scene.app->refreshCaptureValidation();
        QTRY_COMPARE(row->property("description").toString(), QString::fromUtf8("采证失败，可回传已有文件"));
        QCOMPARE(scene.text(QStringLiteral("templateObservationGuideButton")), QString::fromUtf8("继续"));

        // A whole file waits for the hand-over - until the page moves on to the next round.
        source->validation = completed(QStringLiteral("COMPLETED"), trace, sha);
        scene.app->refreshCaptureValidation();
        QTRY_COMPARE(row->property("description").toString(), QString::fromUtf8("已保存，等回传"));
        scene.page->setProperty("observationGuideExpanded", true);
        auto *guide = scene.item(QStringLiteral("templateObservationGuideCard"));
        QVERIFY(guide);
        auto *session = guide->property("session").value<QObject *>();
        QVERIFY(session);
        QVERIFY(QMetaObject::invokeMethod(session, "startNextRound"));
        QTRY_COMPARE(row->property("description").toString(), standing);
        QCOMPARE(scene.text(QStringLiteral("templateObservationGuideButton")), QString::fromUtf8("采证步骤"));

        // A 角色识别 round tells its state on its own row; this one keeps its standing sentence.
        scene.page->setProperty("observationGuideExpanded", false);
        auto *identityRow = scene.item(QStringLiteral("identityEvidenceRow"));
        QVERIFY(identityRow);
        QCOMPARE(scene.text(QStringLiteral("identityEvidenceButton")), QString::fromUtf8("采证步骤"));
        QJsonObject identity = completed(QStringLiteral("COMPLETED"), trace, sha);
        identity.insert(QStringLiteral("session_id"), QStringLiteral("round-identity"));
        identity.insert(QStringLiteral("identity_probe"), true);
        identity.insert(QStringLiteral("identity_result"), QStringLiteral("DISTINGUISHED"));
        source->validation = identity;
        scene.app->refreshCaptureValidation();
        QTRY_COMPARE(identityRow->property("description").toString(), QString::fromUtf8("已保存，等回传"));
        QCOMPARE(row->property("description").toString(), standing);
        QCOMPARE(scene.text(QStringLiteral("identityEvidenceButton")), QString::fromUtf8("继续"));
        QCOMPARE(scene.text(QStringLiteral("templateObservationGuideButton")), QString::fromUtf8("采证步骤"));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(CaptureHeroVerdict)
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
    CaptureHeroVerdictTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "CaptureHeroVerdictTests.moc"
