// The 捕获诊断 page's 采证步骤 guide and 解析 panel: the observation guide, the last valid event and the
// maintainer's parse counters.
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
class CaptureParsePanelTests : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // The shipping QML straight from the source tree, as the other page suites load it.
        QVERIFY(mrtest::registerShippingQml());
    }


    // -- 采证步骤 (帮助适配其他区服) ------------------------------------------

    // Review K2-4: the guided card a player opens from 帮助适配其他区服 showed a raw 错误码, the
    // opaque adapter id in every adapter label, a 64-digit SHA-256, and claimed 当前正在正式记录
    // while the capture was only listening on a build it cannot record.
    void theObservationGuideSpeaksToAPlayer_data()
    {
        QTest::addColumn<bool>("maintainer");
        QTest::newRow("player") << false;
        QTest::newRow("maintainer") << true;
    }

    void theObservationGuideSpeaksToAPlayer()
    {
        QFETCH(bool, maintainer);
        const QString adapterId = QStringLiteral("\\Device\\NPF_{0B7E3C1A-5D2F-4E6B-9A10-2C4D6E8F0A1B}");
        const QString sha = QStringLiteral("9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08");
        PageScene scene;
        auto *source = scene.fake<CaptureBackend>();
        source->capture = {{QStringLiteral("state"), QStringLiteral("RUNNING")},
                           {QStringLiteral("ffxiv_running"), true},
                           {QStringLiteral("ffxiv_process_id"), 18244},
                           {QStringLiteral("npcap_installed"), true},
                           {QStringLiteral("profile_status"), QStringLiteral("UNSUPPORTED_BUILD")},
                           {QStringLiteral("region"), QStringLiteral("GLOBAL")},
                           {QStringLiteral("game_build"), QStringLiteral("2026.09.01.0000.0000")}};
        source->validation = {{QStringLiteral("active"), false},
                              {QStringLiteral("state"), QStringLiteral("FAILED")},
                              {QStringLiteral("reason"), QStringLiteral("START_FAILED")},
                              {QStringLiteral("message"), QString()},
                              {QStringLiteral("error_code"), QStringLiteral("ERR_CAPTURE_START_FAILED")},
                              {QStringLiteral("trace_path"), QStringLiteral("D:/MentorRecorder/data/validation/trace.jsonl")},
                              {QStringLiteral("sha256_path"), QStringLiteral("D:/MentorRecorder/data/validation/trace.jsonl.sha256")},
                              {QStringLiteral("sha256"), sha}};
        source->adapters = {{QStringLiteral("npcap_installed"), true},
                            {QStringLiteral("adapters"), QJsonArray{QJsonObject{
                                 {QStringLiteral("adapter_id"), adapterId},
                                 {QStringLiteral("description"), QStringLiteral("Intel(R) Ethernet Controller")},
                                 {QStringLiteral("friendly_name"), QString::fromUtf8("以太网")},
                                 {QStringLiteral("is_loopback"), false},
                                 {QStringLiteral("is_up"), true},
                                 {QStringLiteral("recommended"), true}}}}};
        QVERIFY(scene.open(maintainer));
        QTRY_VERIFY(scene.app->capturing());
        QTRY_COMPARE(scene.app->validationState(), QStringLiteral("FAILED"));
        QTRY_COMPARE(scene.app->captureAdapters().size(), 1);
        scene.page->setProperty("observationGuideExpanded", true);
        auto *card = scene.item(QStringLiteral("templateObservationGuideCard"));
        QVERIFY(card);
        QTRY_VERIFY(card->isVisible());

        QStringList texts;
        collectVisibleText(card, texts);
        const QVariantList adapterChoices = card->property("adapterChoices").toList();
        for (const QVariant &choice : adapterChoices)
            texts.append(choice.toMap().value(QStringLiteral("label")).toString());
        const QString all = texts.join(QLatin1Char('\n'));
        static const QRegularExpression hash(QStringLiteral("[0-9A-Fa-f]{64}"));
        // The capture listens, but this build is not recorded: nothing may say it is.
        QVERIFY2(!all.contains(QString::fromUtf8("正在正式记录")), qPrintable(all));
        if (maintainer) {
            // A maintainer keeps every detail of the trace and the adapter.
            QVERIFY2(all.contains(QStringLiteral("ERR_CAPTURE_START_FAILED")), qPrintable(all));
            QVERIFY2(all.contains(adapterId), qPrintable(all));
            QVERIFY2(all.contains(sha), qPrintable(all));
        } else {
            QVERIFY2(!all.contains(QStringLiteral("ERR_")), qPrintable(all));
            QVERIFY2(!all.contains(QStringLiteral("NPF_")), qPrintable(all));
            QVERIFY2(!hash.match(all).hasMatch(), qPrintable(all));
            QVERIFY2(!all.contains(QStringLiteral("SHA256")), qPrintable(all));
            // The Collector sent no sentence, so the player reads the generic one, never the code.
            QVERIFY2(all.contains(QString::fromUtf8("操作没有完成，原因不明。")), qPrintable(all));
            QVERIFY2(all.contains(QString::fromUtf8("以太网")), qPrintable(all));
        }

        // On a build that does record, the sentence is true again.
        QJsonObject verified = source->capture;
        verified.insert(QStringLiteral("profile_status"), QStringLiteral("VERIFIED"));
        source->capture = verified;
        scene.app->refreshStatus();
        QTRY_COMPARE(scene.app->protocolProfileStatus(), QStringLiteral("VERIFIED"));
        // The sentence is about starting, so it stands in step 1, which the failed round has
        // left behind for its files (review K4-4): the player reopens it.
        auto *setup = scene.item(QStringLiteral("evidenceStep_1"));
        QVERIFY(setup);
        QCOMPARE(setup->property("status").toString(), QStringLiteral("done"));
        QVERIFY(QMetaObject::invokeMethod(setup, "toggleRequested"));
        QTRY_VERIFY(scene.visibleTexts().join(QLatin1Char('\n'))
                        .contains(QString::fromUtf8("当前正在正式记录，不能切换为采证")));
    }

    // -- 解析 ---------------------------------------------------------------

    void theLastValidEventNamesAKnownKind()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("listening"));
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.app->captureCounters().contains(QStringLiteral("last_valid_event_at_utc")));
        const QVariantMap counters = scene.app->captureCounters();
        QCOMPARE(counters.value(QStringLiteral("last_valid_event_kind")).toString(), QStringLiteral("DUTY_RESULT"));
        const QString expected = mr::Formatters::localTime(counters.value(QStringLiteral("last_valid_event_at_utc")))
                                 + QString::fromUtf8(" 副本结算");
        QTRY_COMPARE(scene.text(QStringLiteral("captureParseValue_lastEvent")), expected);
        QVERIFY(scene.shows(QStringLiteral("captureParseValue_lastEvent")));
        QVERIFY(!scene.shows(QStringLiteral("captureParseUnavailable")));
        QCOMPARE(scene.text(QStringLiteral("captureParseSuccessRate")), mr::Formatters::percent(12879.0 / (12879 + 52)));
        QCOMPARE(scene.text(QStringLiteral("captureParseValue_failures")), QStringLiteral("52 · 17"));
        QCOMPARE(scene.text(QStringLiteral("captureParseValue_rate")), QStringLiteral("38.2 / s"));
    }

    void anUnknownEventKindLeavesTheTimeAlone()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        const QString at = QStringLiteral("2026-09-17T13:38:04.000Z");
        backend->capture = {{QStringLiteral("state"), QStringLiteral("RUNNING")},
                            {QStringLiteral("ffxiv_running"), true},
                            {QStringLiteral("npcap_installed"), true},
                            {QStringLiteral("profile_status"), QStringLiteral("VERIFIED")},
                            {QStringLiteral("parse_ok_count"), 10},
                            {QStringLiteral("parse_fail_count"), 0},
                            {QStringLiteral("duplicate_count"), 0},
                            {QStringLiteral("last_valid_event_at_utc"), at},
                            {QStringLiteral("last_valid_event_kind"), QStringLiteral("BRAND_NEW_KIND")}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.text(QStringLiteral("captureParseValue_lastEvent")), mr::Formatters::localTime(at));
        QVERIFY(!scene.text(QStringLiteral("captureParseValue_lastEvent")).contains(QStringLiteral("BRAND")));
        // No rate reported, no number: an honest dash.
        QCOMPARE(scene.text(QStringLiteral("captureParseValue_rate")), mr::Formatters::dash());

        // A status read changes the figures in place: the metrics and the chain's nodes are the
        // same items, not new ones made on every 2 s poll (review 2026-12-16).
        const QPointer<QQuickItem> failures = scene.item(QStringLiteral("captureParseValue_failures"));
        const QPointer<QQuickItem> game = scene.item(QStringLiteral("captureChainValue_game"));
        QVERIFY(failures && game);
        backend->capture[QStringLiteral("parse_fail_count")] = 3;
        scene.app->refreshStatus();
        QTRY_COMPARE(scene.text(QStringLiteral("captureParseValue_failures")), QStringLiteral("3 · 0"));
        QCOMPARE(scene.item(QStringLiteral("captureParseValue_failures")), failures.data());
        QCOMPARE(scene.item(QStringLiteral("captureChainValue_game")), game.data());
    }

    // Review 2026-12-16: a status without the Npcap version, the process ID or the instance count
    // showed "v?", 0 and 实例 0 on the maintainer grid; a missing fact is a dash.
    void theMaintainerGridSaysNothingItWasNotTold()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{QStringLiteral("state"), QStringLiteral("RUNNING")},
                            {QStringLiteral("ffxiv_running"), true},
                            {QStringLiteral("npcap_installed"), true},
                            {QStringLiteral("profile_status"), QStringLiteral("VERIFIED")}};
        QVERIFY(scene.open(true));
        auto *npcap = scene.item(QStringLiteral("captureMaintainerNpcap"));
        auto *process = scene.item(QStringLiteral("captureMaintainerProcess"));
        QVERIFY(npcap && process);
        QTRY_COMPARE(npcap->property("value").toString(), mr::Formatters::dash());
        QCOMPARE(process->property("value").toString(), mr::Formatters::dash());
        QVERIFY2(process->property("sub").toString().startsWith(QString::fromUtf8("实例 ") + mr::Formatters::dash()),
                 qPrintable(process->property("sub").toString()));
    }

    void withoutParseCountersThePanelSaysSo()
    {
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{QStringLiteral("state"), QStringLiteral("RUNNING")},
                            {QStringLiteral("ffxiv_running"), true}};
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.shows(QStringLiteral("captureParseUnavailable")));
        QVERIFY(!scene.shows(QStringLiteral("captureParseSuccessRate")));
        QVERIFY(!scene.shows(QStringLiteral("captureParseValue_lastEvent")));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(CaptureParsePanel)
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
    CaptureParsePanelTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "CaptureParsePanelTests.moc"
