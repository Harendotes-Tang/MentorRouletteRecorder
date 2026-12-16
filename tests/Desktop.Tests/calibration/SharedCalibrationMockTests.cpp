// 共享校准 on the mock backend: every --mock-shared fixture projects to the state it is named for, and the
// mock's share, import, reject and withdraw answers. The projections are SharedCalibrationTests.cpp; status
// builders are support/SharedCalibrationStatusFixtures.h.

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
class SharedCalibrationMockTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // -- mock fixtures ------------------------------------------------------

    void everyMockStateProjects_data()
    {
        QTest::addColumn<QString>("fixture");
        QTest::addColumn<QString>("view");
        for (const auto &[fixture, view] : std::initializer_list<std::pair<const char *, const char *>>{
                 {"fetching", "fetching"}, {"verifying", "verifying"}, {"consent", "consent"},
                 {"verified", "verified"}, {"verified-auditing", "verified"},
                 {"verified-proven", "verified"}, {"imported-published", "verifying"},{"imported-unpublished", "verifying"},
                 {"rejected", "rejected"}, {"unavailable", "unavailable"},
                 {"user-rejected", "user_rejected"}, {"none-for-build", "none_for_build"}, {"share", "none"}}) {
            QTest::newRow(fixture) << QString::fromLatin1(fixture) << QString::fromLatin1(view);
        }
    }

    void everyMockStateProjects()
    {
        QFETCH(QString, fixture);
        QFETCH(QString, view);
        mr::MockBackend backend;
        backend.setSharedCalibrationFixture(fixture);
        mr::AppController app(&backend, nullptr);
        QTRY_VERIFY(app.calibration()->shared()->available());
        QCOMPARE(app.calibration()->shared()->view(), view);
        QCOMPARE(app.calibration()->shared()->canShare(),
                 fixture == QLatin1String("share") || fixture == QLatin1String("verified-proven"));
        QCOMPARE(app.calibration()->shared()->shareKind(),
                 fixture == QLatin1String("share") ? QStringLiteral("local")
                 : fixture == QLatin1String("verified-proven") ? QStringLiteral("verified")
                                                               : QString());
        QCOMPARE(app.calibration()->shared()->inUse(),
                 fixture.startsWith(QStringLiteral("verified")));
        verifyPlayerCopy(app.calibration()->shared()->headline(), fixture == QLatin1String("share"));
        verifyPlayerCopy(app.calibration()->shared()->detail(), true);
    }

    void theThreeGradedMockStatesProjectTheirOwnSentences_data()
    {
        QTest::addColumn<QString>("fixture");
        QTest::addColumn<QString>("provenance");
        QTest::addColumn<bool>("auditPending");
        QTest::addColumn<QString>("headline");
        QTest::addColumn<QString>("detail");

        QTest::newRow("verified-auditing")
            << "verified-auditing" << "published" << true
            << QString::fromUtf8("正在使用共享校准，登录检查已通过。")
            << QString::fromUtf8("排本和进本还在核对中");
        QTest::newRow("imported-published")
            << "imported-published" << "published" << false
            << QString::fromUtf8("已找到共享校准，等待本机验证。")
            << QString::fromUtf8("检查通过后才能开始自动记录");
        QTest::newRow("imported-unpublished")
            << "imported-unpublished" << "imported" << false
            << QString::fromUtf8("校准码已导入。登录后申请随机任务并进入副本，通过检查后才能开始记录。")
            << QString::fromUtf8("检查通过后才能开始自动记录");
    }

    void theThreeGradedMockStatesProjectTheirOwnSentences()
    {
        QFETCH(QString, fixture);
        QFETCH(QString, provenance);
        QFETCH(bool, auditPending);
        QFETCH(QString, headline);
        QFETCH(QString, detail);

        mr::MockBackend backend;
        backend.setSharedCalibrationFixture(fixture);
        mr::AppController app(&backend, nullptr);
        const auto *shared = app.calibration()->shared();
        QTRY_VERIFY(shared->available());
        QTRY_COMPARE(shared->candidateProvenance(), provenance);
        QCOMPARE(shared->auditPending(), auditPending);
        QCOMPARE(shared->headline(), headline);
        QVERIFY2(shared->detail().contains(detail), qPrintable(shared->detail()));
        verifyPlayerCopy(shared->headline());
        verifyPlayerCopy(shared->detail());
    }

    void theMockSharesALocalCalibrationAndRefusesASharedOne()
    {
        mr::MockBackend local;
        local.setSharedCalibrationFixture(QStringLiteral("share"));
        mr::AppController app(&local, nullptr);
        QTRY_VERIFY(app.calibration()->shared()->canShare());
        Seams seams;
        seams.attach(*app.calibration()->shared());
        app.calibration()->shared()->share();
        QTRY_COMPARE(seams.copied.size(), 1);
        QVERIFY(seams.copied.first().startsWith(QStringLiteral("MRC1.")));
        QCOMPARE(seams.opened.size(), 1);
        QVERIFY(mr::SharedCalibrationController::isShareIssueUrl(seams.opened.first()));

        // §20.5: a shared profile still watched is refused as not proven yet - whether or not
        // its match is still audited - never as "not ours".
        for (const QString &fixture : {QStringLiteral("verified"), QStringLiteral("verified-auditing")}) {
            mr::MockBackend shared;
            shared.setSharedCalibrationFixture(fixture);
            mr::AppController other(&shared, nullptr);
            QTRY_VERIFY(other.calibration()->shared()->inUse());
            QVERIFY(!other.calibration()->shared()->canShare());
            Seams otherSeams;
            otherSeams.attach(*other.calibration()->shared());
            other.calibration()->shared()->share();
            QTRY_COMPARE(other.toastMessage(),
                         mr::SharedCalibrationController::shareRefusalMessage(QStringLiteral("SHARED_NOT_PROVEN")));
            QVERIFY(otherSeams.copied.isEmpty());
            QVERIFY(otherSeams.opened.isEmpty());
        }
    }

    void theMockSharesAProvenSharedCalibrationAsVerified()
    {
        mr::MockBackend backend;
        backend.setSharedCalibrationFixture(QStringLiteral("verified-proven"));
        mr::AppController app(&backend, nullptr);
        auto *shared = app.calibration()->shared();
        QTRY_VERIFY(shared->inUse());
        QTRY_COMPARE(shared->shareKind(), QStringLiteral("verified"));
        QVERIFY(shared->canShare() && shared->canReject());
        QVERIFY(!shared->auditPending());
        // The §20.5 marks ride along on the candidate and reach no sentence.
        verifyPlayerCopy(shared->headline());
        verifyPlayerCopy(shared->detail(), true);
        verifyPlayerCopy(shared->shareHintText());
        verifyPlayerCopy(shared->shareButtonText());

        Seams seams;
        seams.attach(*shared);
        shared->share();
        QTRY_COMPARE(seams.copied.size(), 1);
        QCOMPARE(seams.copied.first(), QLatin1String(kVectorCode));
        QCOMPARE(seams.opened.size(), 1);
        const QUrl opened = seams.opened.first();
        QVERIFY(mr::SharedCalibrationController::isShareIssueUrl(opened));
        QVERIFY2(opened.toString(QUrl::FullyEncoded).contains(QStringLiteral("basis=")),
                 qPrintable(opened.toString(QUrl::FullyEncoded)));
        QTRY_COMPARE(app.toastMessage(),
                     QString::fromUtf8("已打开 GitHub 页面，校准码也已复制到剪贴板。"
                                       "提交后这份共享校准会多一个核实通过的账号，软件不会自动上传。"));
    }

    void theMockRefusesAnUnprovenSharedProfileInTheCollectorsWords()
    {
        // The desktop explains the refusal by its reason alone; the mock's own message is the
        // Collector's sentence all the same, as this file's fixtures promise.
        mr::MockBackend backend;
        backend.setSharedCalibrationFixture(QStringLiteral("verified"));
        bool answered = false;
        bool succeeded = true;
        QString code;
        QString message;
        backend.request(QStringLiteral("GetCalibrationShareCode"))->whenDone(&backend,
            [&](bool ok, const QVariantMap &, const QString &errorCode, const QString &errorMessage) {
                answered = true;
                succeeded = ok;
                code = errorCode;
                message = errorMessage;
            });
        QTRY_VERIFY(answered);
        QVERIFY(!succeeded);
        QCOMPARE(code, QStringLiteral("ERR_SHARE_CODE_UNAVAILABLE"));
        QCOMPARE(message, QString::fromUtf8("这份共享校准还在核对中，等它完整记录过一次随机任务后再告诉其他玩家。"));
    }

    void withdrawingAProvenSharedProfileReArmsCalibration_data()
    {
        QTest::addColumn<QString>("calibration");
        // The fixture's own DONE, and the restart where calibration reads IDLE.
        QTest::newRow("done") << QString();
        QTest::newRow("restarted") << QStringLiteral("idle");
    }

    void withdrawingAProvenSharedProfileReArmsCalibration()
    {
        // 改为本机校准 on the profile that records: with no calibration of this machine's own
        // behind it, the Collector re-arms calibration. The mock must not turn the withdrawn
        // shared profile into a local one that never existed and offer 分享给其他玩家 for it.
        QFETCH(QString, calibration);
        mr::MockBackend backend;
        if (!calibration.isEmpty())
            backend.setCalibrationFixture(calibration);
        backend.setSharedCalibrationFixture(QStringLiteral("verified-proven"));
        mr::AppController app(&backend, nullptr);
        auto *shared = app.calibration()->shared();
        QTRY_COMPARE(shared->shareKind(), QStringLiteral("verified"));

        shared->reject();
        QTRY_COMPARE(shared->view(), QStringLiteral("user_rejected"));
        QTRY_COMPARE(app.calibration()->state(), QStringLiteral("OBSERVING"));
        QCOMPARE(backend.calibrationFixture(), QStringLiteral("observing"));
        QVERIFY(!shared->canShare());
        QCOMPARE(shared->shareKind(), QString());
        QVERIFY(app.captureStatus().value(QStringLiteral("profile_origin")).toString()
                != QLatin1String("LOCAL_CALIBRATION"));
    }

    void theMockNamesTheBasisOfEveryCodeItHandsOut_data()
    {
        QTest::addColumn<QString>("fixture");
        QTest::addColumn<QString>("basis");
        QTest::newRow("local") << "share" << "CALIBRATED";
        QTest::newRow("verified") << "verified-proven" << "VERIFIED";
    }

    void theMockNamesTheBasisOfEveryCodeItHandsOut()
    {
        QFETCH(QString, fixture);
        QFETCH(QString, basis);
        mr::MockBackend backend;
        backend.setSharedCalibrationFixture(fixture);
        bool answered = false;
        QVariantMap payload;
        backend.request(QStringLiteral("GetCalibrationShareCode"))->whenDone(&backend,
            [&](bool ok, const QVariantMap &answer, const QString &, const QString &) {
                answered = ok;
                payload = answer;
            });
        QTRY_VERIFY(answered);
        QCOMPARE(payload.value(QStringLiteral("basis")).toString(), basis);
        QCOMPARE(payload.value(QStringLiteral("code")).toString(), QLatin1String(kVectorCode));
        QVERIFY(payload.value(QStringLiteral("code_in_url")).toBool());
        const QUrl url(payload.value(QStringLiteral("issue_url")).toString(), QUrl::StrictMode);
        QVERIFY(mr::SharedCalibrationController::isShareIssueUrl(url));
        QVERIFY(url.toString(QUrl::FullyEncoded).contains(QStringLiteral("basis=")));
    }

    void theMockImportsRejectsAndForgetsTheRefusal()
    {
        mr::MockBackend backend;
        backend.setSharedCalibrationFixture(QStringLiteral("unavailable"));
        mr::AppController app(&backend, nullptr);
        auto *shared = app.calibration()->shared();
        QTRY_COMPARE(shared->view(), QStringLiteral("unavailable"));

        QSignalSpy finished(shared, &mr::SharedCalibrationController::importFinished);
        shared->importCode(QStringLiteral("not a code"));
        QTRY_COMPARE(finished.count(), 1);
        QVERIFY(!finished.first().at(0).toBool());
        // The mock answers with the Collector's sentence (sharing.code.not_a_code), which
        // names the prefix a code starts with: the one place "MRC1." belongs in player copy.
        QString refusal = finished.first().at(1).toString();
        QVERIFY2(refusal.contains(QStringLiteral("MRC1.")), qPrintable(refusal));
        verifyPlayerCopy(refusal.remove(QStringLiteral("MRC1.")));

        shared->importCode(QLatin1String(kVectorCode));
        QTRY_COMPARE(finished.count(), 2);
        QVERIFY(finished.last().at(0).toBool());
        QTRY_COMPARE(shared->view(), QStringLiteral("verifying"));
        QVERIFY(shared->headline().contains(QString::fromUtf8("校准码已导入")));

        shared->reject();
        QTRY_COMPARE(shared->view(), QStringLiteral("user_rejected"));
        app.calibration()->discard();
        QTRY_VERIFY(shared->view() != QLatin1String("user_rejected"));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(SharedCalibrationMock)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    SharedCalibrationMockTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "SharedCalibrationMockTests.moc"
