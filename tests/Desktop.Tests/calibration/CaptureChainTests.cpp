// The 捕获诊断 page's 链路: whole when everything is up, the profile labels, the recording target card,
// a closed game, and a missing, unknown or kept-over Npcap.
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


} // namespace

namespace {
class CaptureChainTests : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // The shipping QML straight from the source tree, as the other page suites load it.
        QVERIFY(mrtest::registerShippingQml());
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
};
} // namespace

MR_DESKTOP_TEST_SUITE(CaptureChain)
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
    CaptureChainTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "CaptureChainTests.moc"
