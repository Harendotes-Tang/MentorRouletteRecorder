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
// ---------------------------------------------------------------------------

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

using mrtest::findVisualItem;

/// The interface in another language: only the recording controller's missing-Npcap
/// sentence is translated, as the shipping en catalogue words it (audit 2026-11-26 K2-4).
class NpcapSentenceTranslator final : public QTranslator
{
public:
    bool isEmpty() const override { return false; }
    QString translate(const char *context, const char *sourceText, const char *, int) const override
    {
        if (qstrcmp(context, "mr::AutomaticRecordingController") != 0)
            return {};
        if (QString::fromUtf8(sourceText)
            == QString::fromUtf8("尚未安装 Npcap 驱动，暂时不能自动记录。请按「捕获诊断」中的说明安装。"))
            return QString::fromUtf8("The Npcap driver isn't installed, so automatic recording is unavailable "
                                     "for now. Install it as described in “Capture diagnostics”.");
        return {};
    }
};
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

/// Review K2-1: what the page says while it knows nothing about Npcap.
void expectNothingClaimedAboutNpcap(const PageScene &scene, const QString &headline)
{
    QTRY_COMPARE(scene.text(QStringLiteral("captureHeroHeadline")), headline);
    QVERIFY(!scene.shows(QStringLiteral("captureNpcapPanel")));
    QVERIFY(!scene.shows(QStringLiteral("openNpcapButton")));
    QVERIFY(!scene.shows(QStringLiteral("redetectNpcapButton")));
    // The sidebar says 检查中 for the same state, and so does the page.
    QCOMPARE(scene.text(QStringLiteral("captureHeaderStatusText")), QString::fromUtf8("检查中"));
    QCOMPARE(scene.text(QStringLiteral("captureChainSummary")), headline);
    QVERIFY(summaryReadsAsWaiting(scene));
    // A field the Collector did not send is a dash, never a verdict.
    QCOMPARE(chainValue(scene, "npcap"), mr::Formatters::dash());
    QCOMPARE(chainSub(scene, "npcap"), QString::fromUtf8("尚未读取"));
    const QString page = scene.visibleTexts().join(QLatin1Char('\n'));
    QVERIFY2(!page.contains(QString::fromUtf8("未安装")), qPrintable(page));
    QVERIFY2(!page.contains(QString::fromUtf8("驱动缺失")), qPrintable(page));
    QVERIFY2(!page.contains(QString::fromUtf8("需手动记录")), qPrintable(page));
    QVERIFY2(!page.contains(QStringLiteral("npcap.com")), qPrintable(page));
}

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
class CapturePageTests : public QObject
{
    Q_OBJECT

private slots:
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

    void theChainIsWholeWhenEverythingIsUp()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("listening"));
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("listening"));
        QTRY_COMPARE(scene.text(QStringLiteral("captureChainSummary")),
                     QString::fromUtf8("游戏、驱动、网卡和版本支持均已就绪"));
        QCOMPARE(chainValue(scene, "game"), QStringLiteral("ffxiv_dx11.exe"));
        QCOMPARE(chainSub(scene, "game"), QStringLiteral("PID 18244"));
        QCOMPARE(chainValue(scene, "npcap"), QStringLiteral("v1.79"));
        QCOMPARE(chainSub(scene, "npcap"), QString::fromUtf8("WinPcap 兼容模式"));
        QTRY_COMPARE(chainValue(scene, "adapter"), QStringLiteral("Ethernet"));
        QCOMPARE(chainSub(scene, "adapter"), QString::fromUtf8("自动选择（有 FF14 连接）"));
        // A player never reads the profile id; the sidebar's words instead.
        QCOMPARE(chainValue(scene, "profile"), QString::fromUtf8("版本已支持"));
        QCOMPARE(chainSub(scene, "profile"), QString::fromUtf8("与游戏版本匹配"));
        QVERIFY(!scene.shows(QStringLiteral("captureNpcapPanel")));
        QVERIFY(!scene.shows(QStringLiteral("protocolProfileCard")));
        QCOMPARE(scene.text(QStringLiteral("captureHeroHeadline")), QString::fromUtf8("自动记录已开启，正在读取游戏数据"));
    }

    // The profile column names where a recording profile came from: this machine's own
    // calibration or another player's (CaptureChainModel.profileValue).
    void calibratedProfilesAreLabelledInTheChain_data()
    {
        QTest::addColumn<bool>("shared");
        QTest::addColumn<QString>("origin");
        QTest::addColumn<QString>("label");
        QTest::newRow("local") << false << "LOCAL_CALIBRATION" << QString::fromUtf8("本机校准");
        QTest::newRow("shared") << true << "SHARED_CALIBRATION" << QString::fromUtf8("共享校准");
    }

    void calibratedProfilesAreLabelledInTheChain()
    {
        QFETCH(bool, shared);
        QFETCH(QString, origin);
        QFETCH(QString, label);
        PageScene scene;
        if (shared)
            scene.mock->setSharedCalibrationFixture(QStringLiteral("verified"));
        else
            scene.mock->setCalibrationFixture(QStringLiteral("done"));
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->captureStatus().value(QStringLiteral("profile_origin")).toString(), origin);
        QTRY_COMPARE(chainValue(scene, "profile"), label);
    }

    void maintainerSeesSelectionReasonWithoutAutomaticRecording_data()
    {
        QTest::addColumn<QString>("fixture");
        QTest::addColumn<QString>("expected");
        QTest::newRow("multiple") << QStringLiteral("multiple") << QStringLiteral("多个游戏客户端");
        QTest::newRow("exited") << QStringLiteral("multiple-exited") << QStringLiteral("所选游戏已退出");
    }

    void maintainerSeesSelectionReasonWithoutAutomaticRecording()
    {
        QFETCH(QString, fixture);
        QFETCH(QString, expected);
        PageScene scene;
        scene.mock->setRecordingFixture(fixture);
        QVERIFY(scene.open(true));
        QTRY_VERIFY(scene.app->gameSelection()->required());
        QTRY_VERIFY(scene.text(QStringLiteral("captureChainSummary")).contains(expected));
        QVERIFY(scene.visibleTexts().join(QLatin1Char('\n')).contains(expected));
        QVERIFY(!scene.app->recording()->message().contains(expected));
    }

    void multipleClientsWaitForChoiceAndTheSelectedClientReachesThePage()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("multiple"));
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("choosing_game"));
        QVERIFY(scene.shows(QStringLiteral("gameSelectionPanel")));
        QCOMPARE(chainValue(scene, "game"), QString::fromUtf8("待选择"));
        QCOMPARE(chainSub(scene, "game"), QString::fromUtf8("检测到 2 个客户端"));
        QCOMPARE(chainValue(scene, "profile"), QString::fromUtf8("等待选择游戏"));
        scene.app->gameSelection()->select(1);
        QTRY_VERIFY(!scene.app->gameSelection()->required());
        QTRY_COMPARE(scene.app->captureStatus().value(QStringLiteral("ffxiv_process_id")).toInt(), 18245);
        QVERIFY(!scene.app->gameSelection()->currentLabel().isEmpty());
    }

    // 业主反馈（2026-10-05）：只有一个游戏在运行且已锁定时没有可选的对象，「记录对象」
    // 卡片不出现；列出第二个客户端时才出现，选定之后仍留着，以便更换记录对象。
    void theRecordingTargetCardIsHiddenWhileTheOnlyClientIsLocked()
    {
        PageScene scene;
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->gameSelection()->choices().size(), 1);
        QVERIFY(!scene.app->gameSelection()->required());
        QVERIFY(!scene.app->gameSelection()->currentLabel().isEmpty());
        QVERIFY(!scene.shows(QStringLiteral("gameSelectionPanel")));
        const QString page = scene.visibleTexts().join(QLatin1Char('\n'));
        QVERIFY2(!page.contains(QString::fromUtf8("记录对象")), qPrintable(page));
        QVERIFY(!page.contains(QString::fromUtf8("点选游戏窗口")));
    }

    void theRecordingTargetCardStaysWhileSeveralClientsAreListed()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("multiple"));
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.app->gameSelection()->required());
        QVERIFY(scene.shows(QStringLiteral("gameSelectionPanel")));
        scene.app->gameSelection()->select(1);
        QTRY_VERIFY(!scene.app->gameSelection()->required());
        QTRY_VERIFY(!scene.app->gameSelection()->busy());
        QCOMPARE(scene.app->gameSelection()->choices().size(), 2);
        QVERIFY(scene.shows(QStringLiteral("gameSelectionPanel")));
        QVERIFY(scene.text(QStringLiteral("gameSelectionStatusText")).startsWith(QString::fromUtf8("已锁定：")));
    }

    // 只列出一个客户端、但采集服务仍要求选择（所选游戏已退出而另一个还开着）时，
    // 卡片照常出现：这时有事要用户决定。
    void theRecordingTargetCardAppearsWhenTheOnlyListedClientNeedsChoosing()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("multiple-exited"));
        QVERIFY(scene.open());
        QTRY_VERIFY(scene.app->gameSelection()->required());
        QCOMPARE(scene.app->gameSelection()->choices().size(), 1);
        QVERIFY(scene.shows(QStringLiteral("gameSelectionPanel")));
    }

    // 审查 OD-1 / OK-2：唯一的客户端关掉之后（或几个都关掉之后），采集服务可能仍
    // 报 game_selection_required，但列表是空的。没有可选的游戏，页面就是普通的
    // 「等待游戏启动」：不出「记录对象」卡片，链路不变橙，档案不写「等待选择游戏」。
    void aClosedGameWithNothingToChooseIsOrdinaryWaiting_data()
    {
        QTest::addColumn<QString>("reason");
        QTest::newRow("only client closed") << QStringLiteral("EXITED");
        QTest::newRow("every client closed") << QStringLiteral("MULTIPLE");
    }

    void aClosedGameWithNothingToChooseIsOrdinaryWaiting()
    {
        QFETCH(QString, reason);
        PageScene scene;
        auto *backend = scene.fake<CaptureBackend>();
        backend->capture = {{QStringLiteral("state"), QStringLiteral("STOPPED")},
                            {QStringLiteral("ffxiv_running"), false},
                            {QStringLiteral("ffxiv_process_id"), QJsonValue::Null},
                            {QStringLiteral("npcap_installed"), true},
                            {QStringLiteral("profile_status"), QStringLiteral("NONE")},
                            {QStringLiteral("region"), QStringLiteral("UNKNOWN")},
                            {QStringLiteral("game_selection_required"), true},
                            {QStringLiteral("game_selection_reason"), reason},
                            {QStringLiteral("game_processes"), QJsonArray()}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("waiting"));
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeaderStatusText")), QString::fromUtf8("等待游戏启动"));
        QTRY_COMPARE(scene.text(QStringLiteral("captureChainSummary")),
                     QString::fromUtf8("等待游戏启动 · 启动后会检查能否自动记录"));
        QVERIFY(summaryReadsAsWaiting(scene));
        QVERIFY(!scene.shows(QStringLiteral("gameSelectionPanel")));
        QCOMPARE(chainValue(scene, "game"), QString::fromUtf8("未运行"));
        QCOMPARE(chainValue(scene, "profile"), QString::fromUtf8("待游戏启动"));
        const QString page = scene.visibleTexts().join(QLatin1Char('\n'));
        QVERIFY2(!page.contains(QString::fromUtf8("所选游戏已退出")), qPrintable(page));
        QVERIFY(!page.contains(QString::fromUtf8("多个游戏客户端")));
        QVERIFY(!page.contains(QString::fromUtf8("等待选择游戏")));
    }

    void validationRestartWaitDoesNotTellTheUserToChangeClients()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("multiple-exited"));
        scene.mock->setValidationFixture(QStringLiteral("WAITING"));
        QVERIFY(scene.open(true));
        QTRY_VERIFY(scene.app->validationActive());
        QTRY_COMPARE(scene.text(QStringLiteral("gameSelectionStatusText")), QStringLiteral("验证正在等待所选游戏重启"));
        QCOMPARE(scene.text(QStringLiteral("captureChainSummary")), QStringLiteral("验证正在等待所选游戏重启"));
        QVERIFY(!scene.item(QStringLiteral("pickGameWindowButton"))->isEnabled());
    }

    void theChainWaitsWhileTheGameIsNotRunning()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("waiting"));
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.text(QStringLiteral("captureChainSummary")),
                     QString::fromUtf8("等待游戏启动 · 启动后会检查能否自动记录"));
        QCOMPARE(chainValue(scene, "game"), QString::fromUtf8("未运行"));
        QCOMPARE(chainSub(scene, "game"), QString::fromUtf8("启动游戏后自动检测"));
        QCOMPARE(chainValue(scene, "npcap"), QStringLiteral("v1.79"));
        QCOMPARE(chainValue(scene, "profile"), QString::fromUtf8("待游戏启动"));
        QCOMPARE(chainSub(scene, "profile"), QString::fromUtf8("启动游戏后自动检查"));
        QVERIFY(!scene.shows(QStringLiteral("captureNpcapPanel")));
        // Nothing is wrong yet, so no 协议档案 notice either.
        QVERIFY(!scene.shows(QStringLiteral("protocolProfileCard")));
        QVERIFY(summaryReadsAsWaiting(scene));
        // No install directory has ever been remembered, so no version may be
        // named - not even a stale one.
        QVERIFY(!scene.visibleTexts().join(QLatin1Char('\n'))
                     .contains(QString::fromUtf8("已安装版本")));
    }

    // -- 游戏未运行，但已知已安装的版本 --------------------------------------

    void aClosedGameWithAUsableProfileIsReadyBeforeItStarts()
    {
        // The Collector remembers where the game is installed and reads the
        // version off disk, so 协议档案 is already answered for that version.
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("waiting-verified"));
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.text(QStringLiteral("captureChainSummary")),
                     QString::fromUtf8("等待游戏启动 · 已支持安装的游戏版本，启动后会自动记录"));
        // The chain is still not whole: nothing records until the game runs.
        QVERIFY(summaryReadsAsWaiting(scene));
        QCOMPARE(chainValue(scene, "game"), QString::fromUtf8("未运行"));
        QCOMPARE(chainSub(scene, "game"), QString::fromUtf8("已安装版本 2026.09.01"));
        QCOMPARE(chainValue(scene, "profile"), QString::fromUtf8("版本已支持"));
        QCOMPARE(chainSub(scene, "profile"), QString::fromUtf8("与已安装的游戏版本匹配"));
        // 待游戏启动后校验 was the answer only while the version was unknown.
        const QString page = scene.visibleTexts().join(QLatin1Char('\n'));
        QVERIFY(!page.contains(QString::fromUtf8("启动游戏后自动检查")));
        QVERIFY(!scene.shows(QStringLiteral("protocolProfileCard")));
        QVERIFY(!scene.shows(QStringLiteral("calibrationCard")));
    }

    void aClosedGameWithoutAProfileSaysSoWithoutSendingThePlayerIntoADuty()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("waiting-calibrating"));
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.text(QStringLiteral("captureChainSummary")),
                     QString::fromUtf8("等待游戏启动 · 当前安装的游戏版本需要校准"));
        QVERIFY(!summaryReadsAsWaiting(scene));
        QCOMPARE(chainValue(scene, "game"), QString::fromUtf8("未运行"));
        QCOMPARE(chainSub(scene, "game"), QString::fromUtf8("已安装版本 2026.09.01"));
        QCOMPARE(chainValue(scene, "profile"), QString::fromUtf8("待校准"));
        QCOMPARE(chainSub(scene, "profile"), QString::fromUtf8("启动游戏后开始校准"));
        // The hero card explains it over the calibration row, and while the
        // game is closed it never claims to be calibrating now.
        QTRY_VERIFY(scene.shows(QStringLiteral("calibrationCard")));
        // The exact sentence: a regression to the running wording (正在校准当前游戏版本) or the
        // waiting one (等待游戏数据以开始校准) fails here (audit 2026-12-06, K4-3).
        const QString headline = scene.text(QStringLiteral("captureHeroHeadline"));
        QCOMPARE(headline, QString::fromUtf8("启动游戏后会开始校准"));
        const QString page = scene.visibleTexts().join(QLatin1Char('\n'));
        QVERIFY(!page.contains(QString::fromUtf8("尚未识别游戏版本或区服")));
        QVERIFY(!page.contains(QString::fromUtf8("启动游戏后自动检查")));
    }

    void aMissingNpcapBlocksTheChainAndOpensTheDegradedPanel()
    {
        PageScene scene;
        scene.mock->setRecordingFixture(QStringLiteral("listening"));
        scene.mock->setNpcapMissing(true);
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.text(QStringLiteral("captureChainSummary")),
                     QString::fromUtf8("Npcap 未安装 · 安装前只能手动记录"));
        QCOMPARE(chainValue(scene, "npcap"), QString::fromUtf8("未安装"));
        QCOMPARE(chainSub(scene, "npcap"), QString::fromUtf8("驱动缺失"));
        // 降级模式 is the hero card itself: the headline, the explanation, the
        // install steps and the two buttons.
        QVERIFY(scene.shows(QStringLiteral("captureNpcapPanel")));
        QCOMPARE(scene.text(QStringLiteral("captureHeroHeadline")), QString::fromUtf8("未安装 Npcap，自动记录已停用"));
        QVERIFY(scene.text(QStringLiteral("captureHeroText"))
                    .contains(QString::fromUtf8("请自行下载安装")));
        QCOMPARE(scene.text(QStringLiteral("captureHeaderStatusText")), QString::fromUtf8("需手动记录"));
        QVERIFY(scene.shows(QStringLiteral("openNpcapButton")));
        QVERIFY(scene.shows(QStringLiteral("redetectNpcapButton")));
    }

    // Review K2-1: with no status from the Collector - no pipe yet, a Collector that refused
    // to start or exited, a status read that failed - nothing is known about Npcap. The page
    // used to read the missing key as "not installed": the 降级模式 panel, 打开 npcap.com
    // and 需手动记录, sending the player to reinstall a driver for an unrelated problem.
    void aCollectorWithoutAPipeIsNotAMissingNpcap()
    {
        PageScene scene;
        scene.fake<UnreadableBackend>();
        QVERIFY(scene.open());
        QVERIFY(!scene.app->backendConnected());
        expectNothingClaimedAboutNpcap(scene, QString::fromUtf8("正在连接自动记录服务…"));
    }

    void aFailedStatusReadIsNotAMissingNpcap()
    {
        PageScene scene;
        auto *backend = scene.fake<UnreadableBackend>();
        backend->connected = true;
        QVERIFY(scene.open());
        QVERIFY(scene.app->backendConnected());
        expectNothingClaimedAboutNpcap(scene, QString::fromUtf8("正在获取自动记录状态…"));
    }

    void aCollectorThatGoesAwayLeavesNpcapUnknown()
    {
        PageScene scene;
        auto *source = scene.fake<UnreadableBackend>();
        source->connected = true;
        source->statusReadable = true;
        source->capture = {{QStringLiteral("state"), QStringLiteral("RUNNING")},
                           {QStringLiteral("ffxiv_running"), true},
                           {QStringLiteral("npcap_installed"), true},
                           {QStringLiteral("npcap_version"), QStringLiteral("1.79")},
                           {QStringLiteral("profile_status"), QStringLiteral("VERIFIED")}};
        QVERIFY(scene.open());
        QTRY_COMPARE(chainValue(scene, "npcap"), QStringLiteral("v1.79"));

        source->setConnected(false);
        QVERIFY(!scene.app->backendConnected());
        expectNothingClaimedAboutNpcap(scene, QString::fromUtf8("正在连接自动记录服务…"));
    }

    void anIncidentKeptAcrossALostConnectionStaysThePagesVerdict()
    {
        // The recording controller keeps an incident when the pipe goes (a disconnect is no
        // evidence of recovery), and the sidebar keeps saying 无法自动记录. The page says the
        // same - and still claims nothing about Npcap.
        PageScene scene;
        auto *source = scene.fake<UnreadableBackend>();
        source->connected = true;
        source->statusReadable = true;
        source->capture = {{QStringLiteral("state"), QStringLiteral("RUNNING")},
                           {QStringLiteral("ffxiv_running"), true},
                           {QStringLiteral("ffxiv_process_id"), 18244},
                           {QStringLiteral("npcap_installed"), true},
                           {QStringLiteral("profile_status"), QStringLiteral("VERIFIED")},
                           {QStringLiteral("last_error_code"), QStringLiteral("ERR_DB_BUSY")}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("blocked"));
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeaderStatusText")), QString::fromUtf8("无法自动记录"));

        source->setConnected(false);
        QVERIFY(!scene.app->backendConnected());
        QTRY_COMPARE(scene.text(QStringLiteral("captureChainSummary")), QString::fromUtf8("正在连接自动记录服务…"));
        QCOMPARE(scene.app->recording()->state(), QStringLiteral("blocked"));
        QCOMPARE(scene.text(QStringLiteral("captureHeaderStatusText")), QString::fromUtf8("无法自动记录"));
        QCOMPARE(scene.text(QStringLiteral("captureHeroHeadline")), QString::fromUtf8("暂时不会自动记录"));
        QVERIFY(!scene.shows(QStringLiteral("captureNpcapPanel")));
        QCOMPARE(chainValue(scene, "npcap"), mr::Formatters::dash());
    }

    // Audit 2026-11-20, K2-1: a kept Npcap incident says 「请按「捕获诊断」中的说明安装」, but
    // without a status the page hides those steps; the hero keeps the verdict, not the pointer.
    void aKeptNpcapIncidentDoesNotPointAtHiddenSteps()
    {
        PageScene scene;
        auto *source = scene.fake<UnreadableBackend>();
        source->connected = true;
        source->statusReadable = true;
        source->capture = {{QStringLiteral("state"), QStringLiteral("STOPPED")},
                           {QStringLiteral("ffxiv_running"), true},
                           {QStringLiteral("ffxiv_process_id"), 18244},
                           {QStringLiteral("npcap_installed"), false},
                           {QStringLiteral("profile_status"), QStringLiteral("VERIFIED")}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("blocked"));
        QVERIFY(scene.app->recording()->message().contains(QString::fromUtf8("中的说明安装")));

        source->setConnected(false);
        QVERIFY(!scene.app->backendConnected());
        QCOMPARE(scene.app->recording()->state(), QStringLiteral("blocked"));
        QTRY_COMPARE(scene.text(QStringLiteral("captureHeroHeadline")), QString::fromUtf8("暂时不会自动记录"));
        const QString hero = scene.text(QStringLiteral("captureHeroText"));
        QVERIFY2(!hero.contains(QString::fromUtf8("捕获诊断")) && !hero.contains(QString::fromUtf8("说明安装")),
                 qPrintable(hero));
        QVERIFY2(hero.endsWith(QString::fromUtf8("。")), qPrintable(hero));
        QVERIFY(!scene.shows(QStringLiteral("captureNpcapPanel")));
    }

    // Audit 2026-11-26 K2-4: the same in another interface language. The pointer was
    // removed by a pattern over the zh-CN / zh-TW wording, so the English sentence kept
    // "Install it as described in “Capture diagnostics”" while the steps were hidden.
    void aKeptNpcapIncidentDoesNotPointAtHiddenStepsInAnotherLanguage()
    {
        NpcapSentenceTranslator english;
        QVERIFY(QCoreApplication::installTranslator(&english));
        const auto removeTranslator = qScopeGuard([&english] { QCoreApplication::removeTranslator(&english); });
        PageScene scene;
        auto *source = scene.fake<UnreadableBackend>();
        source->connected = true;
        source->statusReadable = true;
        source->capture = {{QStringLiteral("state"), QStringLiteral("STOPPED")},
                           {QStringLiteral("ffxiv_running"), true},
                           {QStringLiteral("ffxiv_process_id"), 18244},
                           {QStringLiteral("npcap_installed"), false},
                           {QStringLiteral("profile_status"), QStringLiteral("VERIFIED")}};
        QVERIFY(scene.open());
        QTRY_COMPARE(scene.app->recording()->state(), QStringLiteral("blocked"));
        QVERIFY(scene.app->recording()->message().contains(QStringLiteral("Capture diagnostics")));

        source->setConnected(false);
        QVERIFY(!scene.app->backendConnected());
        QCOMPARE(scene.app->recording()->state(), QStringLiteral("blocked"));
        QTRY_VERIFY(!scene.text(QStringLiteral("captureHeroText")).isEmpty());
        const QString hero = scene.text(QStringLiteral("captureHeroText"));
        QVERIFY2(!hero.contains(QStringLiteral("Capture diagnostics")) && !hero.contains(QStringLiteral("described")),
                 qPrintable(hero));
        QVERIFY2(hero.contains(QStringLiteral("Npcap")), qPrintable(hero));
    }

    // OB8-D1：只读得到 Npcap 自带 libpcap 的版本时，采集服务报「libpcap 1.10.6」；页面在
    // 前面再加「v」就成了「vlibpcap 1.10.6」。只有以数字开头的版本号才加「v」。
    void aLibpcapVersionIsNotPrefixedWithAV()
    {
        for (const bool maintainer : {false, true}) {
            PageScene scene;
            auto *backend = scene.fake<CaptureBackend>();
            backend->capture = {{QStringLiteral("state"), QStringLiteral("RUNNING")},
                                {QStringLiteral("ffxiv_running"), true},
                                {QStringLiteral("npcap_installed"), true},
                                {QStringLiteral("npcap_version"), QStringLiteral("libpcap 1.10.6")},
                                {QStringLiteral("profile_status"), QStringLiteral("VERIFIED")}};
            QVERIFY(scene.open(maintainer));
            QTRY_COMPARE(chainValue(scene, "npcap"), QStringLiteral("libpcap 1.10.6"));
            if (maintainer)
                QTRY_VERIFY(scene.shows(QStringLiteral("captureMetricGrid")));
            const QString page = scene.visibleTexts().join(QLatin1Char('\n'));
            QVERIFY2(!page.contains(QStringLiteral("vlibpcap")), qPrintable(page));
        }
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
        const QString enNoPackets = QString::fromUtf8("No game traffic has arrived on the current listening paths. In “Capture diagnostics”, click “Check adapters again” to check the network paths again; if reading still cannot resume, export a diagnostic report.");
        QTest::newRow("en no_packets") << en << enNoPackets << enNoPackets;
        QTest::newRow("en closing") << en << QString::fromUtf8("Automatic recording is unavailable for now. The adapter cannot be opened. See “Capture diagnostics”.")
                                    << QStringLiteral("Automatic recording is unavailable for now. The adapter cannot be opened.");
        QTest::newRow("en instructions") << en << QString::fromUtf8("Automatic network path discovery could not restore reading. See the instructions in “Capture diagnostics”.")
                                         << QStringLiteral("Automatic network path discovery could not restore reading.");
        const QString enThen = QString::fromUtf8("Can't find where the game is installed, so its version can't be confirmed and automatic recording is unavailable for now. Make sure the game is running, then see “Capture diagnostics”.");
        QTest::newRow("en then") << en << enThen << enThen;
        const QString enMeanwhile = QString::fromUtf8("There's no support file for this game version yet, so automatic recording is unavailable for now. See “Capture diagnostics”; meanwhile you can record manually.");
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
