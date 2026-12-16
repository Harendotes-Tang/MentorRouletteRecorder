// ---------------------------------------------------------------------------
// tst_sharedcalibration - 共享校准 (§5.1,
// §7.2), desktop half: the controller, its AppController wiring and the mock.
//
// What it pins:
//   * every $defs/SharedCalibrationPhase - and user_rejected before it - read
//     in the player's own words: no short id, refusal token, hex or enum;
//   * which buttons a calibration state offers;
//   * 分享给其他玩家: the clipboard always gets the code, the browser gets the
//     issue address only when the code is in it and it is a github.com address,
//     and each ERR_SHARE_CODE_UNAVAILABLE reason has its own sentence;
//   * which share is offered: this machine's own calibration ("local"), or
//     another player's that proved itself here ("verified", §20.6), and the
//     toast that follows the basis the Collector names;
//   * 导入校准码 shows the Collector's own message and never sends empty text;
//   * 立即检查 / consent / 不用共享的 send empty requests and re-read the status;
//   * the mock's --mock-shared fixtures project to the states they are named for.
// The card itself, in shipping QML, is SharedCalibrationCardTests.cpp; the settings switch
// (shared_calibration_enabled) is CalibrationTests' captureSettingSwitchesReachTheCollector.
//
// The requests (立即检查, 分享, 导入, accept / reject, the wiring) are SharedCalibrationRequestsTests.cpp; the mock's
// fixtures are SharedCalibrationMockTests.cpp.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "CollectorRefusalTestSupport.h"
#include "PlayerVocabulary.h"
#include "SharedCalibrationTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AutomaticRecordingController.h"
#include "CalibrationController.h"
#include "CollectorText.h"
#include "CollectorTextTestSupport.h"
#include "IBackend.h"
#include "MockBackend.h"
#include "SharedCalibrationController.h"
#include "SharedCalibrationStatusFixtures.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

#include <algorithm>

namespace {

/// The profile in use as a Collector reports it once it recorded one complete duty and
/// nothing is left to audit (plans/shared-calibration.md §20.6), with the §20.5 marks the
/// desktop never shows.  marks false leaves those out, as every Collector before §20 does
/// - one that already reports PROVEN but still refuses to hand the code out.
QJsonObject provenCandidate(bool auditPending = false,
                            const QString &provenance = QStringLiteral("PUBLISHED"), bool marks = true)
{
    QJsonObject row = candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("PROVEN"), provenance,
                                auditPending, QStringLiteral("AUDIT"));
    if (marks) {
        row.insert(QStringLiteral("disputed"), QJsonArray{QStringLiteral("CONTENT_FINDER_POP")});
        row.insert(QStringLiteral("preferred"), true);
        row.insert(QStringLiteral("shape_prior"), true);
    }
    return row;
}

} // namespace

namespace {
class SharedCalibrationTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // -- projection ---------------------------------------------------------

    void projectsEachPhaseInPlayerWords_data()
    {
        QTest::addColumn<QString>("phase");
        QTest::addColumn<QString>("lastFetch");
        QTest::addColumn<bool>("userRejected");
        QTest::addColumn<QString>("view");
        QTest::addColumn<QString>("needle");

        QTest::newRow("fetching") << "FETCHING" << "" << false << "fetching"
                                  << QString::fromUtf8("正在查找其他玩家分享的校准");
        QTest::newRow("verifying") << "VERIFYING" << "OK" << false << "verifying"
                                   << QString::fromUtf8("已找到共享校准，等待本机验证");
        QTest::newRow("consent") << "AWAITING_CONSENT" << "OK" << false << "consent"
                                 << QString::fromUtf8("确认是否使用");
        QTest::newRow("verified") << "VERIFIED" << "OK" << false << "verified"
                                  << QString::fromUtf8("正在使用共享校准，已通过本机检查");
        QTest::newRow("rejected") << "REJECTED" << "OK" << false << "rejected"
                                  << QString::fromUtf8("这份共享校准不适用于你的游戏，已改为本机校准");
        QTest::newRow("index-unavailable") << "UNAVAILABLE" << "INDEX_UNAVAILABLE" << false << "unavailable"
                                           << QString::fromUtf8("暂时没能下载共享校准，将继续本机校准");
        QTest::newRow("codes-unavailable") << "UNAVAILABLE" << "CODES_UNAVAILABLE" << false << "unavailable"
                                           << QString::fromUtf8("暂时没能下载共享校准，将继续本机校准");
        QTest::newRow("none-for-build") << "NONE" << "NONE_FOR_BUILD" << false << "none_for_build"
                                        << QString::fromUtf8("暂时没有当前游戏版本的共享校准，将继续本机校准");
        QTest::newRow("disabled") << "NONE" << "DISABLED" << false << "disabled"
                                  << QString::fromUtf8("已关闭");
        // A refusal also reads REJECTED; user_rejected has to be read first.
        QTest::newRow("user-rejected") << "REJECTED" << "OK" << true << "user_rejected"
                                       << QString::fromUtf8("已改为本机校准");
        QTest::newRow("user-rejected-first") << "VERIFYING" << "OK" << true << "user_rejected"
                                             << QString::fromUtf8("已改为本机校准");
    }

    void projectsEachPhaseInPlayerWords()
    {
        QFETCH(QString, phase);
        QFETCH(QString, lastFetch);
        QFETCH(bool, userRejected);
        QFETCH(QString, view);
        QFETCH(QString, needle);

        mr::SharedCalibrationController controller;
        const QJsonArray candidates{candidate(QStringLiteral("DOWNLOADED"))};
        controller.refreshFromCaptureStatus(captureWith(
            QStringLiteral("OBSERVING"), sharedStatus(phase, userRejected, lastFetch, candidates)));

        QVERIFY(controller.available());
        QCOMPARE(controller.view(), view);
        QVERIFY2(controller.headline().contains(needle), qPrintable(controller.headline()));
        verifyPlayerCopy(controller.headline());
        verifyPlayerCopy(controller.detail(), true);
    }

    void aRefusalSaysHowToUndoIt()
    {
        mr::SharedCalibrationController controller;
        controller.refreshFromCaptureStatus(captureWith(
            QStringLiteral("OBSERVING"), sharedStatus(QStringLiteral("REJECTED"), true)));
        QVERIFY(controller.userRejected());
        QVERIFY(controller.detail().contains(QString::fromUtf8("清空校准进度")));
    }

    void anOlderCollectorWithoutSharedOffersNothing()
    {
        mr::SharedCalibrationController controller;
        controller.refreshFromCaptureStatus(captureWith(QStringLiteral("OBSERVING"), {}));
        QVERIFY(!controller.available());
        QCOMPARE(controller.view(), QStringLiteral("none"));
        QVERIFY(controller.headline().isEmpty());
        QVERIFY(!controller.canCheck());
        QVERIFY(!controller.canImport());
        QVERIFY(!controller.canReject());
    }

    void importedCodesSayImportedRatherThanFound()
    {
        mr::SharedCalibrationController controller;
        controller.refreshFromCaptureStatus(captureWith(
            QStringLiteral("OBSERVING"),
            sharedStatus(QStringLiteral("VERIFYING"), false, QString(),
                         {candidate(QStringLiteral("MANUAL"))})));
        QVERIFY(controller.headline().contains(QString::fromUtf8("校准码已导入")));

        controller.refreshFromCaptureStatus(captureWith(
            QStringLiteral("OBSERVING"),
            sharedStatus(QStringLiteral("VERIFYING"), false, QStringLiteral("OK"),
                         {candidate(QStringLiteral("MANUAL")), candidate(QStringLiteral("DOWNLOADED"))})));
        QVERIFY(controller.headline().contains(QString::fromUtf8("已找到共享校准")));
    }

    // -- 18.3 / 18.4: gates graded by where the code came from ---------------

    void theVerifyingSentenceFollowsTheProvenance_data()
    {
        QTest::addColumn<QJsonArray>("candidates");
        QTest::addColumn<QString>("provenance");
        QTest::addColumn<QString>("headline");

        const QString published = QString::fromUtf8("已找到共享校准，等待本机验证。");
        const QString queue = QString::fromUtf8("已找到共享校准，等待本机验证。");
        const QString imported = QString::fromUtf8("校准码已导入。登录后申请随机任务并进入副本，通过检查后才能开始记录。");
        const QString audit = QStringLiteral("AUDIT");
        const QString required = QStringLiteral("REQUIRED");
        // A pasted code the last index read lists is judged like a downloaded one (18.5),
        // so "已导入" is not what decides the sentence any more - the gate is.
        QTest::newRow("downloaded-published")
            << QJsonArray{candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("PUBLISHED"), false, audit)}
            << "published" << published;
        QTest::newRow("imported-and-listed")
            << QJsonArray{candidate(QStringLiteral("MANUAL"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("PUBLISHED"), false, audit)}
            << "published" << published;
        QTest::newRow("imported-unpublished")
            << QJsonArray{candidate(QStringLiteral("MANUAL"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("IMPORTED"))}
            << "imported" << imported;
        QTest::newRow("one-published-among-them")
            << QJsonArray{candidate(QStringLiteral("MANUAL"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("IMPORTED"), false, required),
                          candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("PUBLISHED"), false, audit)}
            << "published" << published;
        // Audit 2026-10-03 (ON1-1): a published code is used on the login check alone only
        // when nothing usable records, it carries no conflict mark and no other code has more
        // submitters. Otherwise its match is REQUIRED like a pasted code's, and promising
        // "通过就开始记录" at login would be false: one queue on this machine comes first.
        QTest::newRow("published-under-the-full-gate")
            << QJsonArray{candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("PUBLISHED"), false, required)}
            << "published" << queue;
        QTest::newRow("listed-and-pasted-under-the-full-gate")
            << QJsonArray{candidate(QStringLiteral("MANUAL"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("PUBLISHED"), false, required)}
            << "published" << queue;
        QTest::newRow("published-and-unpublished-both-under-the-full-gate")
            << QJsonArray{candidate(QStringLiteral("MANUAL"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("IMPORTED"), false, required),
                          candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("PUBLISHED"), false, required)}
            << "published" << queue;
        // One code that may be used at login is enough for that promise to hold.
        QTest::newRow("one-at-login-beside-one-under-the-full-gate")
            << QJsonArray{candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("PUBLISHED"), false, required),
                          candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("PUBLISHED"), false, audit)}
            << "published" << published;
        // A published code not judged yet reports no gate: neither promise can be made.
        QTest::newRow("published-not-judged-yet")
            << QJsonArray{candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("PUBLISHED"))}
            << "published" << QString::fromUtf8("已找到共享校准，等待本机验证。");
        // A rejected candidate decides nothing any more, so the one still in the running does.
        QTest::newRow("rejected-published-is-ignored")
            << QJsonArray{candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("REJECTED"),
                                    QStringLiteral("PUBLISHED")),
                          candidate(QStringLiteral("MANUAL"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("IMPORTED"))}
            << "imported" << imported;
        // An older Collector reports no provenance: neither promise can be made, and the
        // wording from before the split stands unchanged.
        QTest::newRow("not-reported-downloaded")
            << QJsonArray{candidate(QStringLiteral("DOWNLOADED"))} << QString()
            << QString::fromUtf8("已找到共享校准，等待本机验证。");
        QTest::newRow("not-reported-manual")
            << QJsonArray{candidate(QStringLiteral("MANUAL"))} << QString()
            << QString::fromUtf8("校准码已导入。登录或排本时会自动检查是否可用。");
        // One candidate without a provenance is not "all imported" either.
        QTest::newRow("half-reported")
            << QJsonArray{candidate(QStringLiteral("MANUAL"), QStringLiteral("VERIFYING"),
                                    QStringLiteral("IMPORTED")),
                          candidate(QStringLiteral("MANUAL"))}
            << QString()
            << QString::fromUtf8("校准码已导入。登录或排本时会自动检查是否可用。");
    }

    void theVerifyingSentenceFollowsTheProvenance()
    {
        QFETCH(QJsonArray, candidates);
        QFETCH(QString, provenance);
        QFETCH(QString, headline);

        mr::SharedCalibrationController c;
        c.refreshFromCaptureStatus(captureWith(
            QStringLiteral("OBSERVING"),
            sharedStatus(QStringLiteral("VERIFYING"), false, QStringLiteral("OK"), candidates)));
        QCOMPARE(c.view(), QStringLiteral("verifying"));
        QCOMPARE(c.candidateProvenance(), provenance);
        QVERIFY(!c.auditPending());
        QCOMPARE(c.headline(), headline);
        verifyPlayerCopy(c.headline());
        verifyPlayerCopy(c.detail(), true);
    }

    // -- a better code checked underneath a profile that already records -----

    void aCandidateCheckedUnderARecordingProfileNeverSaysRecordingHasNotStarted_data()
    {
        QTest::addColumn<QString>("origin");
        QTest::addColumn<QString>("provenance");
        QTest::addColumn<QString>("headline");

        const QString better = QString::fromUtf8("找到了更完整的共享校准，正在检查是否可用。自动记录照常进行。");
        const QString pasted = QString::fromUtf8("校准码已导入，正在检查是否可用。自动记录照常进行。");
        // The machine's own queue-inferred calibration records; a code that reads the server's own
        // match is being checked underneath it.
        QTest::newRow("under a local queue-inferred profile")
            << "LOCAL_CALIBRATION" << "PUBLISHED" << better;
        QTest::newRow("under a local queue-inferred profile, pasted code")
            << "LOCAL_CALIBRATION" << "IMPORTED" << pasted;
    }

    void aCandidateCheckedUnderARecordingProfileNeverSaysRecordingHasNotStarted()
    {
        QFETCH(QString, origin);
        QFETCH(QString, provenance);
        QFETCH(QString, headline);

        mr::SharedCalibrationController c;
        const QJsonArray checking{candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("VERIFYING"), provenance)};
        c.refreshFromCaptureStatus(captureWith(
            QStringLiteral("OBSERVING"),
            sharedStatus(QStringLiteral("VERIFYING"), false, QStringLiteral("OK"), checking), origin,
            QStringLiteral("VERIFIED")));

        QCOMPARE(c.view(), QStringLiteral("verifying"));
        QCOMPARE(c.headline(), headline);
        QCOMPARE(c.detail(),
                 QString::fromUtf8("自动记录照常进行。检查通过后会自动换用新的共享校准，已保存的记录不会改动。"));
        // The sentences from before 1.3.2 promised that nothing records yet; both would be false here.
        QVERIFY(!c.headline().contains(QString::fromUtf8("通过就开始记录")));
        QVERIFY(!c.detail().contains(QString::fromUtf8("检查通过后才能开始自动记录")));
        verifyPlayerCopy(c.headline());
        verifyPlayerCopy(c.detail());
    }

    /// With nothing in force the candidate explains the remaining login check.
    void aCandidateCheckedWithNothingRecordingExplainsTheNextStep()
    {
        mr::SharedCalibrationController c;
        const QJsonArray checking{candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("VERIFYING"),
                                            QStringLiteral("PUBLISHED"), false,
                                            QStringLiteral("AUDIT"))};
        c.refreshFromCaptureStatus(captureWith(
            QStringLiteral("OBSERVING"),
            sharedStatus(QStringLiteral("VERIFYING"), false, QStringLiteral("OK"), checking), QString(),
            QStringLiteral("UNSUPPORTED_BUILD")));

        QCOMPARE(c.headline(), QString::fromUtf8("已找到共享校准，等待本机验证。"));
        QCOMPARE(c.detail(),
                 QString::fromUtf8("无需手动导入。登录游戏时会自动检查，检查通过后才能开始自动记录。如果不能使用，会继续本机校准，已有进度会保留。"));
    }

    void aRetrievedCandidateExplainsItsVerificationGate_data()
    {
        QTest::addColumn<QString>("gate");
        QTest::addColumn<QString>("nextStep");
        QTest::newRow("login") << "AUDIT" << QString::fromUtf8("登录游戏时会自动检查");
        QTest::newRow("queue") << "REQUIRED" << QString::fromUtf8("请申请随机任务并进入副本");
        QTest::newRow("unknown") << "" << QString::fromUtf8("登录或排本时会自动检查");
    }

    void aRetrievedCandidateExplainsItsVerificationGate()
    {
        QFETCH(QString, gate);
        QFETCH(QString, nextStep);
        mr::SharedCalibrationController controller;
        const QJsonArray checking{candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("VERIFYING"),
                                            QStringLiteral("PUBLISHED"), false, gate)};
        controller.refreshFromCaptureStatus(captureWith(QStringLiteral("OBSERVING"),
            sharedStatus(QStringLiteral("VERIFYING"), false, QStringLiteral("OK"), checking)));
        QVERIFY(controller.detail().startsWith(QString::fromUtf8("无需手动导入。")));
        QVERIFY(controller.detail().contains(nextStep));
        QVERIFY(controller.detail().contains(QString::fromUtf8("检查通过后才能开始自动记录")));
        if (gate == QLatin1String("AUDIT"))
            QVERIFY(!controller.detail().contains(QString::fromUtf8("申请随机任务")));
    }

    void aRecordingProfileUnderAuditSaysSoInGrey()
    {
        mr::SharedCalibrationController c;
        const QJsonArray audited{candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("IN_USE"),
                                           QStringLiteral("PUBLISHED"), true)};
        c.refreshFromCaptureStatus(captureWith(
            QStringLiteral("OBSERVING"),
            sharedStatus(QStringLiteral("VERIFIED"), false, QStringLiteral("OK"), audited, true),
            QStringLiteral("SHARED_CALIBRATION")));

        QCOMPARE(c.view(), QStringLiteral("verified"));
        QVERIFY(c.inUse());
        QVERIFY(c.auditPending());
        // It records because the login burst matched; it must not claim more than that.
        QCOMPARE(c.headline(),
                 QString::fromUtf8("正在使用共享校准，登录检查已通过。"));
        QCOMPARE(c.detail(),
                 QString::fromUtf8("排本和进本还在核对中，记录照常进行。如果之后发现不匹配，会停止使用这份校准并继续本机校准，期间生成的记录会标为“待复核”，请检查并补正。"));
        verifyPlayerCopy(c.headline());
        verifyPlayerCopy(c.detail());
        // The audit changes nothing a player can do about it.
        QVERIFY(c.canReject() && !c.canImport() && !c.canCheck() && !c.canShare());

        // Once every audited criterion has passed - or on a Collector that never reports
        // the field - the plain sentence returns.
        c.refreshFromCaptureStatus(captureWith(
            QStringLiteral("OBSERVING"),
            sharedStatus(QStringLiteral("VERIFIED"), false, QStringLiteral("OK"),
                         {candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("IN_USE"),
                                    QStringLiteral("PUBLISHED"))}),
            QStringLiteral("SHARED_CALIBRATION")));
        QVERIFY(!c.auditPending());
        QCOMPARE(c.headline(),
                 QString::fromUtf8("正在使用共享校准，已通过本机检查。"));
        QVERIFY(c.detail().contains(QString::fromUtf8("能在你的游戏中使用")));
    }

    void actionsFollowTheCalibrationState()
    {
        mr::SharedCalibrationController c;
        c.refreshFromCaptureStatus(captureWith(QStringLiteral("OBSERVING"), sharedStatus(QStringLiteral("NONE"))));
        QVERIFY(c.canCheck() && c.canImport() && !c.canReject() && !c.canShare());

        c.refreshFromCaptureStatus(captureWith(QStringLiteral("OBSERVING"), sharedStatus(QStringLiteral("VERIFYING"))));
        QVERIFY(!c.canCheck() && c.canImport() && c.canReject());

        // Awaiting consent is the phase importing matters most in, not least: the two answers
        // on offer are "bind this queue-inferred code" and "refuse every shared code until
        // 重新观察", and a player holding a friend's better code needs a third.
        c.refreshFromCaptureStatus(captureWith(QStringLiteral("OBSERVING"), sharedStatus(QStringLiteral("AWAITING_CONSENT"))));
        QVERIFY(c.canImport() && c.canReject());

        c.refreshFromCaptureStatus(captureWith(QStringLiteral("OBSERVING"), sharedStatus(QStringLiteral("REJECTED"), true)));
        QVERIFY(!c.canCheck() && !c.canImport() && !c.canReject());

        c.refreshFromCaptureStatus(captureWith(QStringLiteral("DONE"), sharedStatus(QStringLiteral("NONE")),
                                               QStringLiteral("LOCAL_CALIBRATION")));
        QVERIFY(c.canShare() && !c.canCheck() && !c.canImport());

        // Retention: the shared profile records while calibration stays armed beside it.
        c.refreshFromCaptureStatus(captureWith(QStringLiteral("OBSERVING"), sharedStatus(QStringLiteral("VERIFIED")),
                                               QStringLiteral("SHARED_CALIBRATION")));
        QVERIFY(c.inUse() && c.canReject() && !c.canShare() && !c.canImport() && !c.canCheck());
        QCOMPARE(c.view(), QStringLiteral("verified"));

        c.refreshFromCaptureStatus(captureWith(QStringLiteral("DONE"), sharedStatus(QStringLiteral("VERIFIED")),
                                               QStringLiteral("SHARED_CALIBRATION")));
        QVERIFY(!c.canShare());

        // 分享给其他玩家 follows the profile in force, not the calibration: after a restart
        // calibration is IDLE and its card is gone, and that is exactly the player whose
        // calibration is worth sharing - gating on DONE would offer nothing here.
        const auto restarted = [&c](const QString &origin, const QJsonObject &shared) {
            c.refreshFromCaptureStatus(captureWith(QStringLiteral("IDLE"), shared, origin));
            return c.canShare();
        };
        QVERIFY(restarted(QStringLiteral("LOCAL_CALIBRATION"), sharedStatus(QStringLiteral("NONE"))));
        QVERIFY(!c.canCheck() && !c.canImport() && !c.canReject());
        // Never someone else's that has not proven itself here (no candidate says PROVEN), never
        // the shipped one, never without a profile, never on an old Collector.
        QVERIFY(!restarted(QStringLiteral("SHARED_CALIBRATION"), sharedStatus(QStringLiteral("VERIFIED"))) && c.inUse());
        QVERIFY(!restarted(QStringLiteral("SHIPPED"), sharedStatus(QStringLiteral("NONE"))));
        QVERIFY(!restarted(QString(), sharedStatus(QStringLiteral("NONE"))));
        QVERIFY(!restarted(QStringLiteral("LOCAL_CALIBRATION"), {}) && !c.available());
    }

    void changedFiresOnlyWhenSomethingChanged()
    {
        mr::SharedCalibrationController c;
        QSignalSpy changed(&c, &mr::SharedCalibrationController::changed);
        const auto capture = captureWith(QStringLiteral("OBSERVING"), sharedStatus(QStringLiteral("FETCHING")));
        c.refreshFromCaptureStatus(capture);
        c.refreshFromCaptureStatus(capture);
        QCOMPARE(changed.count(), 1);
    }

    // -- which share is offered (plans/shared-calibration.md §20.6) ----------

    void shareKindFollowsTheProfileInForce_data()
    {
        QTest::addColumn<QString>("calibrationState");
        QTest::addColumn<QString>("origin");
        QTest::addColumn<QJsonObject>("shared");
        QTest::addColumn<QString>("kind");

        const QJsonObject none = sharedStatus(QStringLiteral("NONE"));
        const auto verified = [](const QJsonArray &candidates, bool auditPending = false) {
            return sharedStatus(QStringLiteral("VERIFIED"), false, QStringLiteral("OK"), candidates, auditPending);
        };
        const QJsonObject inUse = candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("IN_USE"),
                                            QStringLiteral("PUBLISHED"), false, QStringLiteral("AUDIT"));

        // This machine's own calibration: today's 分享给其他玩家, whatever calibration is doing.
        QTest::newRow("local-done") << "DONE" << "LOCAL_CALIBRATION" << none << "local";
        QTest::newRow("local-restarted") << "IDLE" << "LOCAL_CALIBRATION" << none << "local";
        // Another player's calibration that recorded one complete duty here and has nothing
        // left to audit: the player can say it works.
        QTest::newRow("shared-proven") << "DONE" << "SHARED_CALIBRATION" << verified({provenCandidate()})
                                       << "verified";
        QTest::newRow("shared-proven-restarted") << "IDLE" << "SHARED_CALIBRATION"
                                                 << verified({provenCandidate()}) << "verified";
        // Still being watched, or still audited: nothing has been proven yet.
        QTest::newRow("shared-in-use") << "OBSERVING" << "SHARED_CALIBRATION" << verified({inUse}) << "";
        QTest::newRow("shared-candidate-audited") << "OBSERVING" << "SHARED_CALIBRATION"
                                                  << verified({provenCandidate(true)}) << "";
        QTest::newRow("shared-snapshot-audited") << "OBSERVING" << "SHARED_CALIBRATION"
                                                 << verified({provenCandidate()}, true) << "";
        // A pasted code no index lists can prove itself too, but the Collector keeps no text for
        // it and refuses every click (SHARED): only a published code is offered.
        QTest::newRow("proven-imported") << "DONE" << "SHARED_CALIBRATION"
                                         << verified({provenCandidate(false, QStringLiteral("IMPORTED"))}) << "";
        // Collectors 1.1.0-1.7.2 already report PROVEN for a bound shared profile but refuse
        // GetCalibrationShareCode for it; only a §20 Collector sends the candidate marks.
        QTest::newRow("proven-old-collector") << "DONE" << "SHARED_CALIBRATION"
            << verified({provenCandidate(false, QStringLiteral("PUBLISHED"), false)}) << "";
        // Only the profile in use - the first candidate - counts, never one behind it.
        QTest::newRow("proven-not-first") << "OBSERVING" << "SHARED_CALIBRATION"
                                          << verified({inUse, provenCandidate()}) << "";
        // A profile restored from disk whose code was not recovered lists no candidate.
        QTest::newRow("shared-no-candidate") << "IDLE" << "SHARED_CALIBRATION" << verified({}) << "";
        // A proven candidate never turns the shipped profile, or no profile, into a share.
        QTest::newRow("shipped") << "IDLE" << "SHIPPED" << verified({provenCandidate()}) << "";
        QTest::newRow("no-profile") << "OBSERVING" << "" << none << "";
        // An older Collector that sends no calibration.shared offers nothing to send the request with.
        QTest::newRow("old-collector-local") << "DONE" << "LOCAL_CALIBRATION" << QJsonObject() << "";
    }

    void shareKindFollowsTheProfileInForce()
    {
        QFETCH(QString, calibrationState);
        QFETCH(QString, origin);
        QFETCH(QJsonObject, shared);
        QFETCH(QString, kind);

        mr::SharedCalibrationController c;
        c.refreshFromCaptureStatus(captureWith(calibrationState, shared, origin, QStringLiteral("VERIFIED")));
        QCOMPARE(c.shareKind(), kind);
        QCOMPARE(c.canShare(), !kind.isEmpty());

        if (kind == QLatin1String("local")) {
            QCOMPARE(c.shareButtonText(), QString::fromUtf8("分享给其他玩家"));
            QCOMPARE(c.shareHintText(), mr::SharedCalibrationController::shareHint());
        } else if (kind == QLatin1String("verified")) {
            QCOMPARE(c.shareButtonText(), QString::fromUtf8("这份校准好用，告诉其他玩家"));
            QCOMPARE(c.shareHintText(), mr::SharedCalibrationController::verifiedShareHint());
            // Proven is not a different view: the card still says the shared profile is in use.
            QCOMPARE(c.view(), QStringLiteral("verified"));
            QVERIFY(c.inUse() && c.canReject());
        } else {
            QVERIFY(c.shareHintText().isEmpty());
        }
        verifyPlayerCopy(c.shareButtonText(), kind.isEmpty());
        verifyPlayerCopy(c.shareHintText(), kind.isEmpty());
        verifyPlayerCopy(c.headline(), true);
        verifyPlayerCopy(c.detail(), true);
    }

    void theVerifiedHintSaysWhatTheClickDoes()
    {
        QCOMPARE(mr::SharedCalibrationController::verifiedShareHint(),
                 QString::fromUtf8("会打开 GitHub 页面，把这份校准记为你也核实过，让其他玩家的软件更优先使用它。"));
        verifyPlayerCopy(mr::SharedCalibrationController::verifiedShareHint());
        // The local sentence is unchanged, and the two never read alike.
        QVERIFY(mr::SharedCalibrationController::shareHint().contains(QString::fromUtf8("本机校准")));
        QVERIFY(mr::SharedCalibrationController::shareHint()
                != mr::SharedCalibrationController::verifiedShareHint());
    }

    void theShareTextsChangeWithTheProfile()
    {
        // One controller across a restart of the evidence: the button and its hint must
        // follow, and changed() must say so, or a bound QML text would keep the old words.
        mr::SharedCalibrationController c;
        QSignalSpy changed(&c, &mr::SharedCalibrationController::changed);
        c.refreshFromCaptureStatus(captureWith(
            QStringLiteral("OBSERVING"),
            sharedStatus(QStringLiteral("VERIFIED"), false, QStringLiteral("OK"),
                         {candidate(QStringLiteral("DOWNLOADED"), QStringLiteral("IN_USE"),
                                    QStringLiteral("PUBLISHED"), false, QStringLiteral("AUDIT"))}),
            QStringLiteral("SHARED_CALIBRATION"), QStringLiteral("VERIFIED")));
        QCOMPARE(c.shareKind(), QString());
        changed.clear();

        c.refreshFromCaptureStatus(captureWith(
            QStringLiteral("DONE"),
            sharedStatus(QStringLiteral("VERIFIED"), false, QStringLiteral("OK"), {provenCandidate()}),
            QStringLiteral("SHARED_CALIBRATION"), QStringLiteral("VERIFIED")));
        QCOMPARE(c.shareKind(), QStringLiteral("verified"));
        QVERIFY(!changed.isEmpty());
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(SharedCalibration)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    SharedCalibrationTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "SharedCalibrationTests.moc"
