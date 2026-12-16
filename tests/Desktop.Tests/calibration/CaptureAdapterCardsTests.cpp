// The 捕获诊断 page's 网卡选择: the Collector's refusal sentence and the cards it offers, listening on
// another card, the saved adapter, and the player-vocabulary guard.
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

/// The automatic fallback (audit 2026-12-02 K2-1): the capture runs on the loopback card while a
/// planned card failed to open, the game's path measured as \a kind. The Collector recommends
/// the PPPoE card unless \a loopbackRecommended. \a staleCard adds a remembered card that no
/// longer carries the game, from a Collector without path recovery, so the stale-card notice shows.
void listenOnAnotherCard(CaptureBackend *backend, const QString &kind, bool loopbackRecommended = false,
                         bool staleCard = false)
{
    backend->capture = {{"state", "RUNNING"}, {"ffxiv_running", true}, {"ffxiv_process_id", 18244},
                        {"npcap_installed", true}, {"profile_status", "VERIFIED"}, {"region", "CN"},
                        {"game_build", "2026.09.01.0000.0000"},
                        {"adapter_id", "\\Device\\NPF_Loopback"},
                        {"messages_decoded", 120}, {"decode_errors", 0},
                        {"network_path", QJsonObject{{"query_ipv4", "OK"}, {"query_ipv6", "OK"},
                                                     {"query_adapters", "OK"}, {"kind", kind},
                                                     {"capture_interfaces", 1}, {"candidate_interfaces", 2},
                                                     {"capture_open_failures", 1}}}};
    if (!staleCard)
        backend->capture.insert(QStringLiteral("path_recovery"), QJsonObject{{"state", "NONE"}});
    QJsonArray rows{
        QJsonObject{{"adapter_id", "\\Device\\NPF_Loopback"}, {"friendly_name", "Npcap Loopback Adapter"},
                    {"description", "Npcap Loopback Adapter"}, {"ipv4_addresses", QJsonArray{}},
                    {"is_loopback", true}, {"is_up", true}, {"recommended", loopbackRecommended}},
        QJsonObject{{"adapter_id", "\\Device\\NPF_{PPP}"}, {"friendly_name", QString::fromUtf8("宽带连接")},
                    {"description", "WAN Miniport (PPPOE)"}, {"ipv4_addresses", QJsonArray{"100.64.0.x"}},
                    {"is_loopback", false}, {"is_up", true}, {"recommended", !loopbackRecommended}}};
    if (staleCard)
        rows.append(QJsonObject{{"adapter_id", "old"}, {"friendly_name", "Old adapter"}, {"description", "Old adapter"},
                                {"ipv4_addresses", QJsonArray{"10.0.0.x"}}, {"is_loopback", false}, {"is_up", true},
                                {"recommended", false}, {"preference_stale", true}});
    backend->adapters = {{"npcap_installed", true}, {"adapters", rows}};
}


/// The 网卡选择 card: the rows by the names a player knows them by, a choice
/// written to CaptureSettings.adapter_id the way the stale-card notice writes
/// it, and 改回自动选择 taking it back with null. No adapter_id and no ERR_
/// token reaches the page.
void verifyAdapterPickerWritesTheChoice(const PageScene &scene, const CaptureBackend &backend, bool wifi)
{
    QTRY_VERIFY(scene.shows(QStringLiteral("captureAdapterPicker")));
    QTRY_COMPARE(scene.text(QStringLiteral("captureAdapterChoiceName_1")),
                 wifi ? QStringLiteral("Wi-Fi") : QString::fromUtf8("以太网 2"));
    QCOMPARE(scene.text(QStringLiteral("captureAdapterChoiceDetail_1")),
             wifi ? QStringLiteral("Wireless Network Adapter · 192.168.2.x")
                  : QStringLiteral("TAP-Windows Adapter V9 · 10.8.0.x"));
    QVERIFY(!scene.shows(QStringLiteral("captureAdapterAutoButton")));
    QVERIFY(!scene.shows(QStringLiteral("useRecommendedAdapterButton")));
    QCOMPARE(chainSub(scene, "adapter"), QString::fromUtf8("请在下方选择网卡"));
    const QString page = scene.visibleTexts().join(QLatin1Char('\n'));
    QVERIFY2(!page.contains(QStringLiteral("NPF_")), qPrintable(page));
    QVERIFY2(!page.contains(QStringLiteral("ERR_")), qPrintable(page));

    // Choosing a card writes it; the Collector retries on its own poll.
    auto *use = scene.item(QStringLiteral("captureAdapterUseButton_1"));
    QVERIFY(use && use->isVisible() && use->property("enabled").toBool());
    QVERIFY(QMetaObject::invokeMethod(use, "clicked"));
    QTRY_COMPARE(backend.writes.size(), 1);
    QCOMPARE(backend.writes.first(), QJsonObject({{"adapter_id", "\\Device\\NPF_{TAP}"}}));
    QTRY_VERIFY(scene.shows(QStringLiteral("captureAdapterChosenTag_1")));
    QVERIFY(!scene.shows(QStringLiteral("captureAdapterUseButton_1")));
    QVERIFY(scene.shows(QStringLiteral("captureAdapterUseButton_0")));
    // One 「改回自动选择」 on the page: the picker's, not the hero's as well (audit 2026-12-06, K2-4).
    QVERIFY(scene.shows(QStringLiteral("captureAdapterAutoButton")));
    QVERIFY(!scene.shows(QStringLiteral("resetCaptureAdapterPreferenceButton")));

    // And taken back: null returns the Collector to 自动选择.
    auto *automatic = scene.item(QStringLiteral("captureAdapterAutoButton"));
    QVERIFY(automatic && automatic->isVisible());
    QVERIFY(QMetaObject::invokeMethod(automatic, "clicked"));
    QTRY_COMPARE(backend.writes.size(), 2);
    QCOMPARE(backend.writes.last(), QJsonObject({{"adapter_id", QJsonValue(QJsonValue::Null)}}));
    QTRY_VERIFY(!scene.shows(QStringLiteral("captureAdapterAutoButton")));
}


} // namespace

namespace {
class CaptureAdapterCardsTests : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // The shipping QML straight from the source tree, as the other page suites load it.
        QVERIFY(mrtest::registerShippingQml());
    }


    // The 2026-11-03 report: the Collector refused to start capture because it
    // could not tell which card carries the game, and its sentence told the
    // player to choose one on this page. The page says that sentence (hero and
    // summary) and offers the cards; a choice is written to
    // CaptureSettings.adapter_id and can be taken back. No adapter_id and no
    // ERR_ token reaches a player. An older Collector sends no sentence: the
    // generic line stands, and the cards are still offered on the code alone.
    void theCollectorsRefusalSentenceReachesThePageAndOffersTheCards_data()
    {
        QTest::addColumn<QString>("errorKey");
        QTest::newRow("collector since 2026-11-04") << QStringLiteral("capture.start.adapter_undetermined");
        QTest::newRow("older collector") << QString();
        QTest::newRow("native opens exhausted") << QStringLiteral("capture.start.adapter_candidates_unavailable");
    }

    void theCollectorsRefusalSentenceReachesThePageAndOffersTheCards()
    {
        QFETCH(QString, errorKey);
        const bool exhausted = errorKey == QLatin1String("capture.start.adapter_candidates_unavailable");
        const QVariantMap ref = mrtest::textRef(errorKey.toLatin1().constData());
        const QString sentence = mr::collector_text::render(ref, QString());
        QVERIFY(errorKey.isEmpty() || !sentence.isEmpty());
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->acceptWrites = true;
        backend->capture = {{"state", "STOPPED"}, {"ffxiv_running", true}, {"ffxiv_process_id", 8544},
                            {"npcap_installed", true}, {"profile_status", "VERIFIED"}, {"region", "CN"},
                            {"game_build", "2026.10.06.0000.0000"}, {"adapter_id", QJsonValue(QJsonValue::Null)},
                            {"last_error_code", "ERR_BAD_REQUEST"},
                            {"path_recovery", QJsonObject{{"state", "NONE"}}},
                            {"network_path", QJsonObject{{"query_ipv4", "OK"}, {"query_ipv6", "OK"},
                                                         {"kind", exhausted ? "OTHER_INTERFACE" : "UNMAPPED"}}}};
        if (!errorKey.isEmpty()) {
            backend->capture["last_error_text"] = mr::collector_text::chinese(ref);
            backend->capture["last_error_ref"] = QJsonObject::fromVariantMap(ref);
        }
        backend->adapters = {{"npcap_installed", true}, {"adapters", QJsonArray{
               QJsonObject{{"adapter_id", "\\Device\\NPF_{HOUSE}"}, {"friendly_name", QString::fromUtf8("以太网")},
                           {"description", "Intel(R) Ethernet Connection"}, {"ipv4_addresses", QJsonArray{"192.168.1.x"}},
                           {"is_loopback", false}, {"is_up", true}, {"recommended", false}},
               QJsonObject{{"adapter_id", "\\Device\\NPF_{TAP}"},
                           {"friendly_name", exhausted ? QStringLiteral("Wi-Fi") : QString::fromUtf8("以太网 2")},
                           {"description", exhausted ? "Wireless Network Adapter" : "TAP-Windows Adapter V9"},
                           {"ipv4_addresses", QJsonArray{exhausted ? "192.168.2.x" : "10.8.0.x"}},
                           {"is_loopback", false}, {"is_up", true}, {"recommended", false}}}}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("blocked"));
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeroHeadline")), QString::fromUtf8("暂时不会自动记录"));
        const QString hero = scene.text(QStringLiteral("captureHeroText"));
        const QString summary = scene.text(QStringLiteral("captureChainSummary"));
        if (exhausted) {
            // All cards failed. Keep the failure visible even when setting a future preference.
            QVERIFY2(!hero.contains(sentence), qPrintable(hero));
            QVERIFY2(hero.contains(QString::fromUtf8("网卡偏好将在下次选卡时生效")), qPrintable(hero));
            QVERIFY2(summary.contains(QString::fromUtf8("Npcap 未能打开任何一张网卡")), qPrintable(summary));
            QCOMPARE(chainSub(scene, "adapter"), QString::fromUtf8("所有网卡都没能打开"));
            QTRY_VERIFY(scene.shows(QStringLiteral("rescanAdaptersButton")));
            QVERIFY(!scene.shows(QStringLiteral("captureAdapterPicker")));
            QVERIFY(scene.shows(QStringLiteral("toggleAdapterPickerButton")));
            QVERIFY(QMetaObject::invokeMethod(scene.item(QStringLiteral("toggleAdapterPickerButton")), "clicked"));
            QTRY_VERIFY(scene.shows(QStringLiteral("captureAdapterPicker")));
            QVERIFY(scene.text(QStringLiteral("captureChainSummary")).contains(QString::fromUtf8("Npcap 未能打开")));
            const QString screenshot = qEnvironmentVariable("MR_CAPTURE_ADAPTER_FAILURE_SCREENSHOT");
            if (!screenshot.isEmpty()) {
                auto *window = scene.page->window();
                QVERIFY(window);
                QVERIFY2(window->grabWindow().save(screenshot), qPrintable(screenshot));
            }
            return;
        }
        if (!errorKey.isEmpty()) {
            QVERIFY2(hero.contains(sentence), qPrintable(hero));
            QVERIFY2(!hero.contains(QString::fromUtf8("无法识别")), qPrintable(hero));
            QVERIFY2(summary.contains(QString::fromUtf8("无法确定游戏流量所在的网卡")), qPrintable(summary));
            QVERIFY2(!summary.contains(QString::fromUtf8("无法识别")), qPrintable(summary));
        } else {
            QVERIFY2(hero.contains(QString::fromUtf8("无法识别")), qPrintable(hero));
            QVERIFY2(summary.contains(QString::fromUtf8("无法识别")), qPrintable(summary));
        }
        QVERIFY2(!hero.contains(QStringLiteral("ERR_")), qPrintable(hero));
        verifyAdapterPickerWritesTheChoice(scene, *backend, false);
    }

    // Audit 2026-12-02 K2-2: with more than eight usable cards the automatic plan tried
    // only eight, so after every one of them failed a choice can still bring in a card
    // that was never tried. The cards are offered then, with a sentence that says why.
    void aRefusalWithCardsLeftUntriedStillOffersThem()
    {
        const QVariantMap ref = mrtest::textRef("capture.start.adapter_candidates_unavailable");
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{"state", "STOPPED"}, {"ffxiv_running", true}, {"ffxiv_process_id", 8544},
                            {"npcap_installed", true}, {"profile_status", "VERIFIED"}, {"region", "CN"},
                            {"game_build", "2026.10.06.0000.0000"}, {"adapter_id", QJsonValue(QJsonValue::Null)},
                            {"last_error_code", "ERR_BAD_REQUEST"},
                            {"last_error_text", mr::collector_text::chinese(ref)},
                            {"last_error_ref", QJsonObject::fromVariantMap(ref)},
                            {"path_recovery", QJsonObject{{"state", "NONE"}}}};
        QJsonArray cards;
        for (int index = 0; index < 9; ++index)
            cards.append(QJsonObject{{"adapter_id", QStringLiteral("card-%1").arg(index)},
                                     {"friendly_name", QStringLiteral("Card %1").arg(index)},
                                     {"ipv4_addresses", QJsonArray{QStringLiteral("10.0.%1.x").arg(index)}},
                                     {"is_loopback", false}, {"is_up", true}, {"recommended", false}});
        backend->adapters = {{"npcap_installed", true}, {"adapters", cards}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->captureAdapters().size(), 9);
        QTRY_VERIFY(scene.shows(QStringLiteral("captureAdapterPicker")));
        const QString text = scene.text(QStringLiteral("captureAdapterPickerText"));
        QVERIFY2(text.contains(QString::fromUtf8("只试了其中一部分")), qPrintable(text));
        QCOMPARE(chainSub(scene, "adapter"), QString::fromUtf8("请在下方选择网卡"));
        QVERIFY(!scene.text(QStringLiteral("captureHeroText")).contains(QString::fromUtf8("网卡偏好将在下次选卡时生效")));
    }

    // Audit 2026-12-02 K2-1: the Collector could not open the card the game uses (the
    // recommended one) and listens on the loopback card instead. The page must not call
    // that ready: the network-card node needs attention, its sub line says the game's
    // card could not be opened, the summary is not 「均已就绪」, the signal stops before
    // the card, and 网卡选择 is offered with a sentence for this state.
    void aCaptureListeningOnAnotherCardIsNotCalledReady_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<bool>("fallback");
        QTest::newRow("other interface") << QStringLiteral("OTHER_INTERFACE") << true;
        QTest::newRow("title screen, no connection yet") << QStringLiteral("NO_CONNECTIONS") << true;
        // The game's connections are on the card being read: no fallback is claimed.
        QTest::newRow("game on the card read") << QStringLiteral("SELECTED_INTERFACE") << false;
    }

    void aCaptureListeningOnAnotherCardIsNotCalledReady()
    {
        QFETCH(QString, kind);
        QFETCH(bool, fallback);
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        listenOnAnotherCard(backend, kind);
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->captureAdapters().size(), 2);
        QTRY_COMPARE(chainValue(scene, "adapter"), QStringLiteral("Npcap Loopback Adapter"));
        // Only the card the Collector recommends is said to carry FF14.
        QVERIFY(!chainSub(scene, "adapter").contains(QString::fromUtf8("有 FF14 连接")));
        auto *signal = scene.item(QStringLiteral("captureChainSignal"));
        QVERIFY(signal);
        if (fallback) {
            QTRY_COMPARE(chainSub(scene, "adapter"), QString::fromUtf8("游戏使用的网卡打不开，正在监听这一张"));
            QTRY_VERIFY2(scene.text(QStringLiteral("captureChainSummary")).contains(QString::fromUtf8("正在监听另一张网卡")),
                         qPrintable(scene.text(QStringLiteral("captureChainSummary"))));
            QVERIFY(!scene.text(QStringLiteral("captureChainSummary")).contains(QString::fromUtf8("均已就绪")));
            QCOMPARE(signal->property("level").toInt(), 2);
            QTRY_VERIFY(scene.shows(QStringLiteral("captureAdapterPicker")));
            const QString text = scene.text(QStringLiteral("captureAdapterPickerText"));
            QVERIFY2(text.contains(QString::fromUtf8("会自动重试")), qPrintable(text));
            if (scene.app->recording()->state() == QLatin1String("listening")) {
                QCOMPARE(scene.text(QStringLiteral("captureHeroHeadline")),
                         QString::fromUtf8("正在监听，但游戏使用的网卡暂时打不开"));
                QVERIFY(scene.text(QStringLiteral("captureHeroText")).contains(QString::fromUtf8("网卡选择")));
            }
            QVERIFY(scene.text(QStringLiteral("captureHeroHeadline"))
                    != QString::fromUtf8("自动记录已开启，正在读取游戏数据"));
        } else {
            QTRY_COMPARE(chainSub(scene, "adapter"), QString::fromUtf8("自动选择"));
            QVERIFY(!scene.text(QStringLiteral("captureChainSummary")).contains(QString::fromUtf8("正在监听另一张网卡")));
            QVERIFY(!scene.shows(QStringLiteral("captureAdapterPicker")));
        }
    }

    // RV-QML L-4: with the stale-card notice on the page in place of 网卡选择, neither the hero nor
    // the 网卡 node points at a card that is not there.
    void theStaleCardNoticeTakesThePickersPlaceEverywhere()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        listenOnAnotherCard(backend, QStringLiteral("OTHER_INTERFACE"), false, true);
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.shows(QStringLiteral("adapterPreferenceStaleNotice")));
        QObject *chain = scene.item(QStringLiteral("captureHeroPanel"))->property("chain").value<QObject *>();
        QVERIFY(chain);
        QTRY_VERIFY(chain->property("listeningElsewhere").toBool());
        QVERIFY(chain->property("adapterChoiceOffered").toBool());
        QCOMPARE(chain->property("adapterPickerShown"), QVariant(false));
        QVERIFY(!scene.shows(QStringLiteral("captureAdapterPicker")));
        QVERIFY(chainSub(scene, "adapter") != QString::fromUtf8("请在下方选择网卡"));
        QVERIFY(!scene.text(QStringLiteral("captureHeroText")).contains(QString::fromUtf8("网卡选择")));
    }

    void aFailedMonitorOffersRetryWithoutStartingValidation()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        const auto ref = mrtest::textRef("capture.fault.monitor_oodle");
        backend->capture = {{"state", "FAILED"}, {"ffxiv_running", true}, {"ffxiv_process_id", 8544},
                            {"npcap_installed", true}, {"profile_status", "VERIFIED"}, {"region", "CN"},
                            {"game_build", "2026.11.25.0000.0000"}, {"last_error_code", "ERR_INTERNAL"},
                            {"last_error_ref", QJsonObject::fromVariantMap(ref)},
                            {"last_error_text", mr::collector_text::chinese(ref)}};
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.text(QStringLiteral("captureChainSummary")).contains(QString::fromUtf8("解压签名")));
        QTRY_VERIFY(scene.shows(QStringLiteral("retryFailedCaptureButton")));
        auto *retry = scene.item(QStringLiteral("retryFailedCaptureButton"));
        QTRY_VERIFY(retry->isEnabled());
        backend->acceptWrites = true;
        backend->holdWrite = true;
        scene.app->updateCaptureSetting(QStringLiteral("adapter_id"), QStringLiteral("saved-device"));
        QVERIFY(!retry->isEnabled());
        scene.app->retryFailedCapture();
        QCOMPARE(backend->counts.value(QStringLiteral("StartCapture")), 0);
        QTRY_VERIFY(backend->heldWrite);
        QVERIFY(!retry->isEnabled());
        QVERIFY(!scene.app->captureActionEnabled());
        QVERIFY(!scene.app->templateObservationActionEnabled());
        scene.app->toggleTemplateObservation();
        QCOMPARE(backend->counts.value(QStringLiteral("StartCaptureValidation")), 0);
        scene.app->setCaptureAdapterId(QStringLiteral("evidence"));
        QVERIFY(scene.app->captureActionEnabled());
        backend->heldWrite->succeed(backend->settings);
        QTRY_VERIFY(retry->isEnabled());
        QCOMPARE(scene.app->captureAdapterId(), QStringLiteral("evidence"));
        QVERIFY(QMetaObject::invokeMethod(retry, "clicked"));
        QTRY_COMPARE(backend->counts.value(QStringLiteral("StartCapture")), 1);
        QVERIFY(!backend->startPayload.contains(QStringLiteral("adapter_id")));
        QCOMPARE(backend->counts.value(QStringLiteral("StopCapture")), 0);
        QCOMPARE(backend->counts.value(QStringLiteral("StartCaptureValidation")), 0);
    }

    void anIdlePlayerCanChooseAnAdapterWithoutStartingCapture()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->acceptWrites = true;
        backend->capture = {{"state", "STOPPED"}, {"ffxiv_running", false}, {"npcap_installed", true}};
        backend->adapters = {{"npcap_installed", true}, {"adapters", QJsonArray{
            QJsonObject{{"adapter_id", "fixture"}, {"friendly_name", "Ethernet"},
                        {"is_loopback", false}, {"recommended", true},
                        {"is_up", true}, {"ipv4_addresses", QJsonArray{"192.168.1.x"}}}}}};
        QVERIFY(scene.open());
        const auto toggle = QStringLiteral("toggleAdapterPickerButton");
        QTRY_VERIFY(scene.shows(toggle));
        QVERIFY(!scene.shows(QStringLiteral("captureAdapterPicker")));
        QVERIFY(QMetaObject::invokeMethod(scene.item(toggle), "clicked"));
        QTRY_VERIFY(scene.shows(QStringLiteral("captureAdapterUseButton_0")));
        auto *use = scene.item(QStringLiteral("captureAdapterUseButton_0"));
        QTRY_VERIFY(use->isEnabled());
        QTRY_VERIFY(scene.app->templateObservationActionEnabled());
        backend->holdWrite = true;
        QVERIFY(QMetaObject::invokeMethod(use, "clicked"));
        QTRY_VERIFY(backend->heldWrite);
        QVERIFY(!scene.app->templateObservationActionEnabled());
        scene.app->toggleTemplateObservation();
        QCOMPARE(backend->counts.value(QStringLiteral("StartCaptureValidation")), 0);
        backend->heldWrite->succeed(backend->settings);
        QTRY_VERIFY(scene.app->templateObservationActionEnabled());
        QCOMPARE(backend->writes.size(), 1);
        QCOMPARE(backend->writes.first().value("adapter_id").toString(), QStringLiteral("fixture"));
        QTRY_COMPARE(scene.app->captureAdapterId(), QStringLiteral("fixture"));
        QVERIFY(QMetaObject::invokeMethod(scene.item(toggle), "clicked"));
        QTRY_VERIFY(scene.text(QStringLiteral("adapterPreferenceSummary")).contains(QStringLiteral("Ethernet")));
        QCOMPARE(backend->counts.value(QStringLiteral("StartCapture")), 0);
    }

    void theSavedAdapterCanBeClearedWithoutOpeningThePicker_data()
    {
        QTest::addColumn<bool>("refuseWrites");
        QTest::newRow("saved") << false;
        QTest::newRow("refused") << true;
    }

    void theSavedAdapterCanBeClearedWithoutOpeningThePicker()
    {
        QFETCH(bool, refuseWrites);
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->settings.insert(QStringLiteral("adapter_id"), QStringLiteral("saved-device"));
        backend->acceptWrites = true;
        backend->refuseWrites = refuseWrites;
        QVERIFY(scene.open());
        scene.app->setCaptureAdapterId(QStringLiteral("saved-device"));
        const auto buttonName = QStringLiteral("resetCaptureAdapterPreferenceButton");
        QTRY_VERIFY(scene.shows(buttonName));
        QVERIFY(!scene.shows(QStringLiteral("captureAdapterPicker")));
        const auto starts = backend->counts.value(QStringLiteral("StartCapture"));
        const auto stops = backend->counts.value(QStringLiteral("StopCapture"));
        QVERIFY(QMetaObject::invokeMethod(scene.item(buttonName), "clicked"));
        QTRY_COMPARE(backend->writes.size(), 1);
        QCOMPARE(backend->writes.constFirst(), QJsonObject({{"adapter_id", QJsonValue::Null}}));
        QTRY_VERIFY(!scene.app->captureSettingsPending());
        QTRY_COMPARE(scene.shows(buttonName), refuseWrites);
        QCOMPARE(scene.app->captureAdapterId(), refuseWrites ? QStringLiteral("saved-device") : QString());
        QCOMPARE(backend->counts.value(QStringLiteral("StartCapture")), starts);
        QCOMPARE(backend->counts.value(QStringLiteral("StopCapture")), stops);
    }

    // RV-QML L-5: the Collector's recommendation comes from the adapter list, which a status read
    // alone does not bring. When the measured path changes, the page reads the list again before
    // it calls the capture a fallback - here the Collector now recommends the card being read.
    void aChangedPathReadsTheAdapterListAgainBeforeCallingAFallback()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        listenOnAnotherCard(backend, QStringLiteral("NO_CONNECTIONS"));
        QVERIFY(scene.open());
        const QString fallbackLine = QString::fromUtf8("游戏使用的网卡打不开，正在监听这一张");
        QTRY_COMPARE(chainSub(scene, "adapter"), fallbackLine);
        const int listings = backend->counts.value(QStringLiteral("ListCaptureAdapters"));
        listenOnAnotherCard(backend, QStringLiteral("MULTIPLE_INTERFACES"), true);
        scene.app->rereadCaptureStatus();
        QTRY_VERIFY(backend->counts.value(QStringLiteral("ListCaptureAdapters")) > listings);
        QTRY_VERIFY(chainSub(scene, "adapter") != fallbackLine);
        QVERIFY(!scene.text(QStringLiteral("captureChainSummary")).contains(QString::fromUtf8("正在监听另一张网卡")));
    }

    // Audit 2026-12-06, K2-2: before login the recommended card is only Windows' route, and the
    // client's web connections at the title screen are not the game's. The node claims an FF14
    // connection only once one of the game's own connections is measured on the card read.
    void theCardIsSaidToCarryFF14OnlyWithAGameConnectionOnIt()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        listenOnAnotherCard(backend, QStringLiteral("NO_CONNECTIONS"), true);
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->captureAdapters().size(), 2);
        QTRY_COMPARE(chainValue(scene, "adapter"), QStringLiteral("Npcap Loopback Adapter"));
        QCOMPARE(chainSub(scene, "adapter"), QString::fromUtf8("自动选择"));

        // Web connections on the card read, none of them the game's own traffic.
        auto path = backend->capture.value(QStringLiteral("network_path")).toObject();
        path.insert(QStringLiteral("kind"), QStringLiteral("SELECTED_INTERFACE"));
        path.insert(QStringLiteral("selected_interface_connections"), 26);
        path.insert(QStringLiteral("game_traffic_connections"), 0);
        backend->capture.insert(QStringLiteral("network_path"), path);
        scene.app->rereadCaptureStatus();
        QTRY_COMPARE(scene.app->captureStatus().value(QStringLiteral("network_path")).toMap()
                         .value(QStringLiteral("kind")).toString(), QStringLiteral("SELECTED_INTERFACE"));
        QCOMPARE(chainSub(scene, "adapter"), QString::fromUtf8("自动选择"));

        // The game's zone connection is on it now.
        path.insert(QStringLiteral("game_traffic_connections"), 1);
        backend->capture.insert(QStringLiteral("network_path"), path);
        scene.app->rereadCaptureStatus();
        QTRY_COMPARE(chainSub(scene, "adapter"), QString::fromUtf8("自动选择（有 FF14 连接）"));
    }

    // Audit 2026-12-06, K2-1: some of the game's connections were open before the reader started
    // on their card, while others decode. The Collector's one signal is the warning
    // capture.warning.preexisting, and the page must not call that ready: the hero says what is
    // missed and how to get it back, the summary is not 「均已就绪」, the signal stops before the
    // card, and the sentence is not listed a second time in the tools card. Only once game data
    // has been decoded in this session: at the title screen nothing can be missed yet, so the
    // page keeps its normal wording and the warning is a line of the tools card (review RV-QML-2).
    // The overview's capture card says the same as the page (review RV-QML-4).
    void aCaptureThatCannotReadSomeConnectionsIsNotCalledReady()
    {
        const auto listen = [](CaptureBackend *backend, int decoded) {
            backend->capture = {{"state", "RUNNING"}, {"ffxiv_running", true}, {"ffxiv_process_id", 18244},
                                {"npcap_installed", true}, {"profile_status", "VERIFIED"}, {"region", "CN"},
                                {"game_build", "2026.09.01.0000.0000"}, {"adapter_id", "\\Device\\NPF_{PPP}"},
                                {"messages_decoded", 120}, {"ipc_decoded", decoded}, {"decode_errors", 0},
                                {"silent_reason", "NONE"}, {"midstream_suspected", false},
                                {"preexisting_connections", 1}, {"path_recovery", QJsonObject{{"state", "NONE"}}}};
        };
        const QVariantMap warning = mrtest::textRef("capture.warning.preexisting");
        const QString sentence = mr::collector_text::chinese(warning);
        QVERIFY(!sentence.isEmpty());
        const QJsonObject warned{{"warnings", QJsonArray{sentence}},
                                 {"warning_refs", QJsonArray{QJsonObject::fromVariantMap(warning)}}};
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        listen(backend, 0);
        backend->extras = warned;
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("listening"));
        QTRY_COMPARE(scene.app->captureUnreadConnectionsWarning(), sentence);
        // Nothing of the game decoded yet (the title screen): the normal wording.
        QVERIFY(!scene.app->captureConnectionsUnread());
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeroHeadline")), QString::fromUtf8("自动记录已开启，正在读取游戏数据"));
        QCOMPARE(scene.text(QStringLiteral("captureChainSummary")),
                 QString::fromUtf8("游戏、驱动、网卡和版本支持均已就绪"));
        QTRY_COMPARE(scene.visibleTexts().join(QLatin1Char('\n')).count(sentence), 1); // in the tools card

        listen(backend, 120);
        scene.app->refreshStatus();
        QTRY_VERIFY(scene.app->captureConnectionsUnread());
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeroHeadline")),
                     QString::fromUtf8("部分游戏连接读不到，进出副本可能漏记"));
        QCOMPARE(scene.text(QStringLiteral("captureHeroText")), sentence);
        // Still listening, as the sidebar says.
        QCOMPARE(scene.text(QStringLiteral("captureHeaderStatusText")), QString::fromUtf8("自动监听中"));
        QCOMPARE(scene.text(QStringLiteral("captureChainSummary")),
                 QString::fromUtf8("部分游戏连接读不到，进出副本可能漏记 · 见上方说明"));
        QCOMPARE(chainSub(scene, "adapter"), QString::fromUtf8("部分游戏连接读不到"));
        auto *signal = scene.item(QStringLiteral("captureChainSignal"));
        QVERIFY(signal);
        QCOMPARE(signal->property("level").toInt(), 2);
        const QString page = scene.visibleTexts().join(QLatin1Char('\n'));
        QVERIFY2(!page.contains(QString::fromUtf8("自动记录已开启，正在读取游戏数据")), qPrintable(page));
        QVERIFY2(!page.contains(QString::fromUtf8("均已就绪")), qPrintable(page));
        QCOMPARE(page.count(sentence), 1);

        // A recovery under way makes the warning stale; the page then speaks of the recovery.
        backend->capture.insert(QStringLiteral("path_recovery"), QJsonObject{{"state", "RECOVERING"}});
        scene.app->refreshStatus();
        QTRY_VERIFY(scene.app->captureUnreadConnectionsWarning().isEmpty());

        // Without the warning the same capture is whole again.
        backend->capture.insert(QStringLiteral("path_recovery"), QJsonObject{{"state", "NONE"}});
        backend->extras = {};
        scene.app->refreshStatus();
        scene.app->recording()->refresh();
        QTRY_COMPARE(scene.text(QStringLiteral("captureChainSummary")),
                     QString::fromUtf8("游戏、驱动、网卡和版本支持均已就绪"));
        QCOMPARE(scene.text(QStringLiteral("captureHeroHeadline")), QString::fromUtf8("自动记录已开启，正在读取游戏数据"));

        PageScene overview;
        auto *overviewBackend = overview.fake<CaptureBackend>();
        listen(overviewBackend, 0);
        overviewBackend->extras = warned;
        overview.pageType = QStringLiteral("DashboardPage");
        QVERIFY(overview.open());
        QTRY_COMPARE(overview.app->captureUnreadConnectionsWarning(), sentence);
        QVERIFY(!overview.shows(QStringLiteral("dashboardCaptureHealth")));
        listen(overviewBackend, 120);
        overview.app->refreshStatus();
        QTRY_VERIFY(overview.shows(QStringLiteral("dashboardCaptureHealth")));
        QCOMPARE(overview.text(QStringLiteral("dashboardCaptureHealthTitle")),
                 QString::fromUtf8("部分游戏连接读不到，进出副本可能漏记"));
        QCOMPARE(overview.text(QStringLiteral("dashboardCaptureHealthText")), sentence);
        QVERIFY(overview.shows(QStringLiteral("dashboardCaptureDiagnosticsButton")));
    }

    // Fix report F1 (A2a-2): with no region chosen, a path that disagrees with the program
    // file carries its own sentence. The card shows it and does not offer 设置区服, which
    // cannot settle a contradiction between the path and the program file.
    void aPathThatContradictsTheProgramFileSaysSoWithoutOfferingARegion()
    {
        const QVariantMap ref = mrtest::textRef("capture.game.region_path_executable_mismatch");
        const QString mismatch = mr::collector_text::chinese(ref);
        QVERIFY(!mismatch.isEmpty());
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
                           {QStringLiteral("warning_refs"), QJsonArray{QJsonObject::fromVariantMap(ref)}}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.text(QStringLiteral("protocolProfileExplanation")), mismatch);
        QVERIFY(scene.shows(QStringLiteral("protocolProfileCard")));
        QVERIFY(!scene.shows(QStringLiteral("openRegionSettingsButton")));
        QVERIFY(!scene.text(QStringLiteral("protocolProfileExplanation")).contains(QString::fromUtf8("手动指定")));
    }

    // The TCP-table reading alone can call for a choice: the game's connections
    // on no card of Npcap's (UNMAPPED) or a local proxy (LOOPBACK), while
    // nothing is being read. A running recovery is the Collector's own search
    // and keeps the cards; the stale-card notice, with its one-click answer,
    // outranks the picker. Audit 2026-11-26 K2-1: an IPv6-only connection is
    // not offered the cards - the Collector reads IPv4 only, so no card can
    // help, and the hero says the connection cannot be read - nor is a local
    // proxy when the Collector says loopback cannot be captured.
    void aPathTheCollectorCannotMapOffersTheCards_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QString>("recovery");
        QTest::addColumn<bool>("stale");
        QTest::addColumn<bool>("loopbackCapturable");
        QTest::addColumn<bool>("picker");
        QTest::newRow("unmapped") << QStringLiteral("UNMAPPED") << QStringLiteral("NONE") << false << true << true;
        QTest::newRow("ipv6 only") << QStringLiteral("IPV6_ONLY") << QStringLiteral("NONE") << false << true << false;
        QTest::newRow("loopback") << QStringLiteral("LOOPBACK") << QStringLiteral("NONE") << false << true << true;
        QTest::newRow("loopback not capturable")
            << QStringLiteral("LOOPBACK") << QStringLiteral("NONE") << false << false << false;
        QTest::newRow("mapped") << QStringLiteral("SELECTED_INTERFACE") << QStringLiteral("NONE") << false << true << false;
        QTest::newRow("recovering") << QStringLiteral("UNMAPPED") << QStringLiteral("RECOVERING") << false << true << false;
        QTest::newRow("stale notice first") << QStringLiteral("UNMAPPED") << QStringLiteral("FAILED") << true << true << false;
    }

    void aPathTheCollectorCannotMapOffersTheCards()
    {
        QFETCH(QString, kind);
        QFETCH(QString, recovery);
        QFETCH(bool, stale);
        QFETCH(bool, loopbackCapturable);
        QFETCH(bool, picker);
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{"state", "STOPPED"}, {"ffxiv_running", true}, {"ffxiv_process_id", 123},
                            {"npcap_installed", true}, {"profile_status", "VERIFIED"}, {"region", "CN"},
                            {"game_build", "2026.10.06.0000.0000"},
                            {"path_recovery", QJsonObject{{"state", recovery}, {"attempts", 0}, {"retry_after_ms", 0}}},
                            {"network_path", QJsonObject{{"query_ipv4", "OK"}, {"query_ipv6", "OK"}, {"kind", kind},
                                                         {"loopback_capture_available", loopbackCapturable},
                                                         {"ipv6_capture_supported", false}}}};
        backend->adapters = {{"adapters", QJsonArray{
               QJsonObject{{"adapter_id", "old"}, {"friendly_name", "Old adapter"}, {"preference_stale", stale},
                           {"ipv4_addresses", QJsonArray{"192.168.1.x"}},
                           {"is_loopback", false}, {"is_up", true}, {"recommended", false}},
               QJsonObject{{"adapter_id", "new"}, {"friendly_name", "New adapter"}, {"recommended", stale},
                           {"is_loopback", false}, {"is_up", true}}}}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->captureAdapters().size(), 2);
        QTRY_COMPARE(scene.shows(QStringLiteral("captureAdapterPicker")), picker);
        QCOMPARE(scene.shows(QStringLiteral("useRecommendedAdapterButton")), stale);
        if (recovery == QLatin1String("RECOVERING")) {
            QVERIFY(QMetaObject::invokeMethod(scene.item(QStringLiteral("toggleAdapterPickerButton")), "clicked"));
            QTRY_VERIFY(scene.shows(QStringLiteral("captureAdapterPicker")));
            QVERIFY(!scene.item(QStringLiteral("captureAdapterUseButton_0"))->isEnabled());
            QVERIFY(scene.text(QStringLiteral("captureAdapterPickerText")).contains(QString::fromUtf8("暂时无法更改")));
        }
        if (kind == QLatin1String("IPV6_ONLY")) {
            // Instead of the cards, the page says this connection cannot be read.
            QVERIFY2(scene.text(QStringLiteral("captureNetworkPathSummary")).contains(QString::fromUtf8("暂不支持读取")),
                     qPrintable(scene.text(QStringLiteral("captureNetworkPathSummary"))));
            QVERIFY(chainSub(scene, "adapter") != QString::fromUtf8("请在下方选择网卡"));
        }
    }

    // Audit 2026-11-26 K2-2: a card the Collector would ignore (no IPv4 address, or
    // not connected - CapturePathPlan.IsUsable) cannot be chosen, and the note under
    // a choice says what the Collector really does with it.
    void theCardsOfferOnlyWhatTheCollectorCanUse()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->acceptWrites = true;
        backend->capture = {{"state", "STOPPED"}, {"ffxiv_running", true}, {"ffxiv_process_id", 123},
                            {"npcap_installed", true}, {"profile_status", "VERIFIED"}, {"region", "CN"},
                            {"game_build", "2026.10.06.0000.0000"},
                            {"path_recovery", QJsonObject{{"state", "NONE"}, {"attempts", 0}, {"retry_after_ms", 0}}},
                            {"network_path", QJsonObject{{"query_ipv4", "OK"}, {"query_ipv6", "OK"}, {"kind", "UNMAPPED"}}}};
        backend->adapters = {{"adapters", QJsonArray{
               QJsonObject{{"adapter_id", "v6"}, {"friendly_name", "IPv6 only"}, {"ipv4_addresses", QJsonArray{}},
                           {"is_loopback", false}, {"is_up", true}, {"recommended", false}},
               QJsonObject{{"adapter_id", "down"}, {"friendly_name", "Unplugged"}, {"ipv4_addresses", QJsonArray{"10.0.0.x"}},
                           {"is_loopback", false}, {"is_up", false}, {"recommended", false}},
               QJsonObject{{"adapter_id", "lo"}, {"friendly_name", "Loopback"}, {"ipv4_addresses", QJsonArray{}},
                           {"is_loopback", true}, {"is_up", true}, {"recommended", false}},
               QJsonObject{{"adapter_id", "tap"}, {"friendly_name", "TAP"}, {"ipv4_addresses", QJsonArray{"10.8.0.x"}},
                           {"is_loopback", false}, {"is_up", true}, {"recommended", false}}}}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->captureAdapters().size(), 4);
        QTRY_VERIFY(scene.shows(QStringLiteral("captureAdapterPicker")));
        QTRY_VERIFY(scene.item(QStringLiteral("captureAdapterUseButton_3")));
        const bool expected[] = {false, false, true, true};
        for (int index = 0; index < 4; ++index) {
            auto *use = scene.item(QStringLiteral("captureAdapterUseButton_%1").arg(index));
            QVERIFY(use);
            QTRY_COMPARE(use->property("enabled").toBool(), expected[index]);
        }
        QVERIFY(!scene.shows(QStringLiteral("captureAdapterChosenNote")));

        auto *tap = scene.item(QStringLiteral("captureAdapterUseButton_3"));
        QVERIFY(QMetaObject::invokeMethod(tap, "clicked"));
        QTRY_VERIFY(scene.shows(QStringLiteral("captureAdapterChosenNote")));
        const QString note = scene.text(QStringLiteral("captureAdapterChosenNote"));
        QVERIFY2(note.contains(QString::fromUtf8("会自动改用那一张")), qPrintable(note));
        QVERIFY2(!note.contains(QString::fromUtf8("一直使用")), qPrintable(note));
    }

    // Audit 2026-11-26 K2-3: with no card listed, the card offers 重新检测网卡 itself
    // rather than pointing at the hero's button, which a player does not see before the
    // Collector's own recovery has run.
    void anEmptyCardListOffersItsOwnRescan()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{"state", "STOPPED"}, {"ffxiv_running", true}, {"ffxiv_process_id", 123},
                            {"npcap_installed", true}, {"profile_status", "VERIFIED"}, {"region", "CN"},
                            {"game_build", "2026.10.06.0000.0000"},
                            {"path_recovery", QJsonObject{{"state", "NONE"}, {"attempts", 0}, {"retry_after_ms", 0}}},
                            {"network_path", QJsonObject{{"query_ipv4", "OK"}, {"query_ipv6", "OK"}, {"kind", "UNMAPPED"}}}};
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.shows(QStringLiteral("captureAdapterPicker")));
        QTRY_VERIFY(scene.shows(QStringLiteral("captureAdapterPickerEmpty")));
        QVERIFY(!scene.shows(QStringLiteral("rescanAdaptersButton")));
        const QString empty = scene.text(QStringLiteral("captureAdapterPickerEmpty"));
        QVERIFY2(!empty.contains(QString::fromUtf8("连接状态旁")), qPrintable(empty));
        QVERIFY(scene.shows(QStringLiteral("captureAdapterPickerRescan")));
        auto *rescan = scene.item(QStringLiteral("captureAdapterPickerRescan"));
        QVERIFY(rescan);
        const int before = backend->counts.value(QStringLiteral("ListCaptureAdapters"));
        QVERIFY(QMetaObject::invokeMethod(rescan, "clicked"));
        QTRY_VERIFY(backend->counts.value(QStringLiteral("ListCaptureAdapters")) > before);
    }

    void aPlayersPageCarriesNoWireVocabulary()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("listening"));
        QVERIFY(scene.open());
        QTRY_VERIFY(!scene.app->parserErrors().isEmpty());
        QTRY_VERIFY(scene.item(QStringLiteral("captureParseFailureText")));
        const QStringList texts = scene.visibleTexts();
        QVERIFY(texts.contains(QString::fromUtf8("游戏数据的格式不符合预期，已跳过")));
        static const QStringList words = mrtest::maintainerWords() + QStringList{
            QStringLiteral("S2C"), QStringLiteral("profile"), QStringLiteral("cn/2026"),
            QStringLiteral("LIVE_CAPTURE_STATUS"), QStringLiteral("ExportDiagnosticsReport")};
        // Review OK-8: the refusal code (E_LEN_MISMATCH …) is a token like any other.
        // A player reads the sentence; the code column is maintainer material.
        static const QRegularExpression refusalCode(QStringLiteral("\\bE_[A-Z_]+"));
        for (const QString &text : texts) {
            QVERIFY2(!refusalCode.match(text).hasMatch(),
                     qPrintable(QStringLiteral("player page leaks a refusal code: %1").arg(text)));
            for (const QString &word : words) {
                QVERIFY2(!text.contains(word, Qt::CaseInsensitive),
                         qPrintable(QStringLiteral("player page leaks \"%1\": %2").arg(word, text)));
            }
        }
    }

    void maintainersReadTheRawRefusal()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("listening"));
        QVERIFY(scene.open(true));
        QTRY_VERIFY(!scene.app->parserErrors().isEmpty());
        QTRY_VERIFY(scene.visibleTexts().join(QLatin1Char('\n')).contains(QStringLiteral("S2C 0x01A3")));
        QVERIFY(scene.visibleTexts().join(QLatin1Char('\n')).contains(QStringLiteral("LIVE_CAPTURE_STATUS")));
        // The refusal code, in its mono column.
        QVERIFY(scene.visibleTexts().contains(QStringLiteral("E_LEN_MISMATCH")));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(CaptureAdapterCards)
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
    CaptureAdapterCardsTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "CaptureAdapterCardsTests.moc"
