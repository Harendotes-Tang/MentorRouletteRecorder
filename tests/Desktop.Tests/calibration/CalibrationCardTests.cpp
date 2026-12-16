// 本机校准's card in shipping QML: the progress and blockers a player reads, the wording of the retained zone
// loads, the pop shape and the job rows, and the card beside a recording profile. The projections, the
// controller and the dialog are CalibrationTests.cpp; fixtures are support/LocalCalibrationFixtures.h.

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
#include "LocalCalibrationFixtures.h"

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


} // namespace

namespace {
class CalibrationCardTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQmlComponents());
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
};
} // namespace

MR_DESKTOP_TEST_SUITE(CalibrationCard)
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
    CalibrationCardTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "CalibrationCardTests.moc"
