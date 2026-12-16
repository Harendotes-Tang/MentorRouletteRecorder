// 共享校准's requests: 立即检查, 分享给其他玩家 (the clipboard, the issue address and each refusal reason),
// 导入校准码, accept / reject, and the AppController wiring that turns outcomes into toasts. The
// projections are SharedCalibrationTests.cpp; status builders are support/SharedCalibrationStatusFixtures.h.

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

/// GetCalibrationShareCode as the Collector answers it, with the basis it names.
QJsonObject shareAnswer(const QString &basis, bool codeInUrl = true,
                        const QString &host = QStringLiteral("https://github.com/"))
{
    QString url = host + QStringLiteral("Harendotes-Tang/MentorRecorder-Calibrations/issues/new"
                                        "?template=share-calibration.yml");
    if (codeInUrl)
        url += QStringLiteral("&basis=") + basis + QStringLiteral("&code=") + QLatin1String(kVectorCode);
    QJsonObject answer{{QStringLiteral("code"), QLatin1String(kVectorCode)},
                       {QStringLiteral("code_sha256"), QString(64, QLatin1Char('a'))},
                       {QStringLiteral("issue_url"), url},
                       {QStringLiteral("code_in_url"), codeInUrl}};
    if (!basis.isEmpty())
        answer.insert(QStringLiteral("basis"), basis);
    return answer;
}

/// Answers every message synchronously and records what was sent.
class SharedBackend final : public mr::IBackend
{
public:
    QStringList calls;
    QList<QJsonObject> payloads;
    QJsonObject capture{{QStringLiteral("ffxiv_running"), true},
                        {QStringLiteral("ffxiv_process_id"), 4242},
                        {QStringLiteral("profile_status"), QStringLiteral("UNSUPPORTED_BUILD")},
                        {QStringLiteral("state"), QStringLiteral("RUNNING")},
                        {QStringLiteral("npcap_installed"), true},
                        {QStringLiteral("silent_reason"), QStringLiteral("NONE")}};
    void setShareResult(const QJsonObject &result) { shareResult = result; }
    void setCheckExtra(const QJsonObject &extra) { checkExtra = extra; }
    QJsonObject shareResult;
    QString failType;
    /// A message whose reply is left unanswered, so the controller stays busy.
    QString holdType;
    QString errorCode;
    QString errorMessage;
    QJsonObject errorDetails;
    QString outcome = QStringLiteral("STARTED");
    /// More fields of the CheckSharedCalibration answer (its message / message_ref).
    QJsonObject checkExtra;
    QJsonObject importResult;
    QJsonObject rejectResult{{QStringLiteral("withdrawn_profile_id"), QJsonValue::Null},
                             {QStringLiteral("dropped_candidates"), 1}};

    QString backendName() const override { return QStringLiteral("mock"); }
    bool isConnected() const override { return true; }

    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        calls.append(type);
        payloads.append(payload);
        auto *reply = new mr::BackendReply(QString::number(calls.size()), type, this);
        if (type == holdType)
            return reply;
        if (type == failType)
            reply->fail(errorCode, errorMessage, errorDetails);
        else
            mrtest::answerUnmodelled(reply, type, answer(type));
        return reply;
    }

    int count(const char *type) const
    {
        return static_cast<int>(std::count(calls.begin(), calls.end(), QLatin1String(type)));
    }

private:
    QJsonObject answer(const QString &type) const
    {
        if (type == QLatin1String("GetStatus"))
            return {{QStringLiteral("capture"), capture}};
        if (type == QLatin1String("GetCaptureStatus"))
            return capture;
        if (type == QLatin1String("GetCaptureSettings"))
            return {{QStringLiteral("follow_game"), true},
                    {QStringLiteral("shared_calibration_enabled"), true}};
        if (type == QLatin1String("GetCaptureValidationStatus"))
            return {{QStringLiteral("active"), false}, {QStringLiteral("state"), QStringLiteral("IDLE")}};
        if (type == QLatin1String("GetCalibrationShareCode"))
            return shareResult;
        if (type == QLatin1String("ImportCalibrationCode"))
            return importResult;
        if (type == QLatin1String("RejectSharedCalibration"))
            return rejectResult;
        if (type == QLatin1String("CheckSharedCalibration")) {
            QJsonObject result = checkExtra;
            result.insert(QStringLiteral("outcome"), outcome);
            return result;
        }
        if (type == QLatin1String("AcceptSharedQueueInference"))
            return {{QStringLiteral("outcome"), outcome}};
        return {};
    }
};


QString lastNotice(const QSignalSpy &spy)
{
    return spy.isEmpty() ? QString() : spy.last().at(0).toString();
}

/// 分享给其他玩家 on SharedBackend: the controller, its browser and clipboard seams and its notices.
struct ShareBench
{
    SharedBackend backend;
    mr::SharedCalibrationController c;
    Seams seams;
    QSignalSpy notices{&c, &mr::SharedCalibrationController::notice};

    ShareBench()
    {
        c.setBackend(&backend);
        seams.attach(c);
    }
};


} // namespace

namespace {
class SharedCalibrationRequestsTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // -- requests -----------------------------------------------------------

    void checkNowToastsEveryOutcome_data()
    {
        QTest::addColumn<QString>("outcome");
        QTest::addColumn<QString>("needle");
        QTest::newRow("started") << "STARTED" << QString::fromUtf8("正在查找");
        QTest::newRow("already") << "ALREADY_FETCHING" << QString::fromUtf8("正在查找，请稍等");
        QTest::newRow("disabled") << "DISABLED" << QString::fromUtf8("设置");
        QTest::newRow("not-needed") << "NOT_NEEDED" << QString::fromUtf8("不需要");
    }

    void checkNowToastsEveryOutcome()
    {
        QFETCH(QString, outcome);
        QFETCH(QString, needle);
        SharedBackend backend;
        backend.outcome = outcome;
        mr::SharedCalibrationController c;
        c.setBackend(&backend);
        QSignalSpy notices(&c, &mr::SharedCalibrationController::notice);
        QSignalSpy rereads(&c, &mr::SharedCalibrationController::refreshRequested);

        c.checkNow();
        QCOMPARE(backend.calls, QStringList{QStringLiteral("CheckSharedCalibration")});
        QVERIFY(backend.payloads.first().isEmpty());
        QVERIFY2(lastNotice(notices).contains(needle), qPrintable(lastNotice(notices)));
        verifyPlayerCopy(lastNotice(notices));
        QCOMPARE(rereads.count(), 1);
        QVERIFY(!c.busy());
    }

    // Audit RV5-5 (X6): with the refusal state unreadable the Collector still answers NOT_NEEDED
    // but says why. That sentence is shown - rendered from the catalogue in the interface
    // language - instead of claiming a usable calibration or a choice of local calibration.
    void checkNowShowsTheCollectorsReasonForNotLooking()
    {
        const QVariantMap ref = mrtest::textRef("sharing.check.state_unreadable");
        const QString unreadable = mr::collector_text::chinese(ref);
        QVERIFY(!unreadable.isEmpty());
        SharedBackend backend;
        backend.outcome = QStringLiteral("NOT_NEEDED");
        backend.checkExtra = {{QStringLiteral("message"), unreadable},
                              {QStringLiteral("message_ref"), QJsonObject::fromVariantMap(ref)}};
        mr::SharedCalibrationController c;
        c.setBackend(&backend);
        QSignalSpy notices(&c, &mr::SharedCalibrationController::notice);
        QSignalSpy rereads(&c, &mr::SharedCalibrationController::refreshRequested);
        c.checkNow();
        QCOMPARE(lastNotice(notices), unreadable);
        verifyPlayerCopy(lastNotice(notices));
        QCOMPARE(rereads.count(), 1);
        {
            const mrtest::MarkedLanguage language;
            c.checkNow();
            QCOMPARE(lastNotice(notices), mrtest::marked("sharing.check.state_unreadable", unreadable));
        }
        // A sentence without a catalogue reference is shown as the Collector wrote it.
        backend.checkExtra = {{QStringLiteral("message"), unreadable}};
        c.checkNow();
        QCOMPARE(lastNotice(notices), unreadable);
        // Without either, NOT_NEEDED keeps its own line.
        backend.setCheckExtra({});
        c.checkNow();
        QVERIFY2(lastNotice(notices).contains(QString::fromUtf8("暂时不需要查找")), qPrintable(lastNotice(notices)));
        QCOMPARE(rereads.count(), 4);
    }

    void shareOpensTheIssueAndCopiesTheCode()
    {
        ShareBench bench;
        const QString url = QStringLiteral(
            "https://github.com/Harendotes-Tang/MentorRecorder-Calibrations/issues/new?template=share-calibration.yml&code=")
            + QLatin1String(kVectorCode);
        bench.backend.shareResult = {{QStringLiteral("code"), QLatin1String(kVectorCode)},
                               {QStringLiteral("code_sha256"), QString(64, QLatin1Char('a'))},
                               {QStringLiteral("issue_url"), url},
                               {QStringLiteral("code_in_url"), true}};

        bench.c.share();
        QCOMPARE(bench.backend.calls, QStringList{QStringLiteral("GetCalibrationShareCode")});
        QVERIFY(bench.backend.payloads.first().isEmpty());
        QCOMPARE(bench.seams.copied, QStringList{QLatin1String(kVectorCode)});
        QCOMPARE(bench.seams.opened.size(), 1);
        QCOMPARE(bench.seams.opened.first(), QUrl(url));
        QVERIFY(lastNotice(bench.notices).contains(QString::fromUtf8("浏览器")));
        QVERIFY(lastNotice(bench.notices).contains(QString::fromUtf8("剪贴板")));
        verifyPlayerCopy(lastNotice(bench.notices));

        // No browser at all: the code is still on the clipboard, and the toast says so.
        bench.seams.setOpenResult(false);
        bench.c.share();
        QCOMPARE(bench.seams.copied.size(), 2);
        QVERIFY(lastNotice(bench.notices).contains(QString::fromUtf8("没能打开浏览器")));
    }

    void shareOnlyCopiesWhenTheCodeDidNotFitTheUrl()
    {
        ShareBench bench;
        bench.backend.shareResult = {{QStringLiteral("code"), QLatin1String(kVectorCode)},
                               {QStringLiteral("code_sha256"), QString(64, QLatin1Char('a'))},
                               {QStringLiteral("issue_url"),
                                QStringLiteral("https://github.com/x/y/issues/new?template=share-calibration.yml")},
                               {QStringLiteral("code_in_url"), false}};

        bench.c.share();
        QVERIFY(bench.seams.opened.isEmpty());
        QCOMPARE(bench.seams.copied, QStringList{QLatin1String(kVectorCode)});
        QVERIFY(lastNotice(bench.notices).contains(QString::fromUtf8("剪贴板")));
        QVERIFY(lastNotice(bench.notices).contains(QString::fromUtf8("无法自动打开 GitHub 分享页面")));
        // Review K2-5: the import button is 手动导入校准码 inside the folded 其他方式 now; the
        // sentence the other player follows names it where it is.
        QCOMPARE(lastNotice(bench.notices),
                 QString::fromUtf8("校准码已复制到剪贴板。由于内容较长，无法自动打开 GitHub 分享页面。"
                                   "你可以直接把它发给其他玩家，让对方在「其他方式」中点「手动导入校准码」并粘贴。"));
        verifyPlayerCopy(lastNotice(bench.notices));
    }

    void shareNeverOpensAnAddressOutsideGithub()
    {
        QVERIFY(mr::SharedCalibrationController::isShareIssueUrl(QUrl(QStringLiteral("https://github.com/a/b/issues/new"))));
        for (const char *bad : {"http://github.com/a", "https://github.com.example.com/a", "https://gist.github.com/a",
                                "https://user@github.com/a", "https://github.com:8443/a", "file:///C:/x", ""}) {
            QVERIFY2(!mr::SharedCalibrationController::isShareIssueUrl(QUrl(QString::fromLatin1(bad))), bad);
        }

        ShareBench bench;
        bench.backend.shareResult = {{QStringLiteral("code"), QLatin1String(kVectorCode)},
                               {QStringLiteral("issue_url"), QStringLiteral("https://example.com/issues/new")},
                               {QStringLiteral("code_in_url"), true}};
        bench.c.share();
        QVERIFY(bench.seams.opened.isEmpty());
        QCOMPARE(bench.seams.copied.size(), 1);
        QVERIFY(lastNotice(bench.notices).contains(QString::fromUtf8("分享页面地址有误")));
    }

    void theNoticeFollowsTheBasisOfTheCode_data()
    {
        QTest::addColumn<QString>("basis");
        QTest::addColumn<QString>("notice");
        // VERIFIED: another player's calibration this machine proved; the submission adds an account
        // that checked it rather than a new code.
        QTest::newRow("verified") << "VERIFIED"
            << QString::fromUtf8("已打开 GitHub 页面，校准码也已复制到剪贴板。"
                                 "提交后这份共享校准会多一个核实通过的账号，软件不会自动上传。");
        // CALIBRATED, and a Collector before §20 that names no basis at all: today's sentence.
        QTest::newRow("calibrated") << "CALIBRATED"
            << QString::fromUtf8("已打开 GitHub 分享页面，校准码也已复制到剪贴板。"
                                 "请在浏览器中确认是否提交，软件不会自动上传。");
        QTest::newRow("not-reported") << ""
            << QString::fromUtf8("已打开 GitHub 分享页面，校准码也已复制到剪贴板。"
                                 "请在浏览器中确认是否提交，软件不会自动上传。");
    }

    void theNoticeFollowsTheBasisOfTheCode()
    {
        QFETCH(QString, basis);
        QFETCH(QString, notice);
        ShareBench bench;
        bench.backend.setShareResult(shareAnswer(basis));

        bench.c.share();
        QCOMPARE(bench.seams.copied, QStringList{QLatin1String(kVectorCode)});
        QCOMPARE(bench.seams.opened.size(), 1);
        QCOMPARE(lastNotice(bench.notices), notice);
        verifyPlayerCopy(lastNotice(bench.notices));
    }

    void aVerifiedCodeThatCannotOpenThePageStillReadsRight()
    {
        // The code is the same length whoever shares it, so the long-code and wrong-address
        // fallbacks can meet a verified answer too. They keep their substance but talk about
        // "这份校准" and a GitHub page, not a sharing page the player did not ask for.
        ShareBench bench;

        bench.backend.setShareResult(shareAnswer(QStringLiteral("VERIFIED"), false));
        bench.c.share();
        QVERIFY(bench.seams.opened.isEmpty());
        QCOMPARE(lastNotice(bench.notices),
                 QString::fromUtf8("校准码已复制到剪贴板。由于内容较长，无法自动打开 GitHub 页面。"
                                   "你可以把这份校准直接发给其他玩家，让对方在「其他方式」中点「手动导入校准码」并粘贴。"));
        verifyPlayerCopy(lastNotice(bench.notices));

        bench.backend.setShareResult(shareAnswer(QStringLiteral("VERIFIED"), true, QStringLiteral("https://example.com/")));
        bench.c.share();
        QVERIFY(bench.seams.opened.isEmpty());
        QCOMPARE(lastNotice(bench.notices),
                 QString::fromUtf8("校准码已复制到剪贴板。GitHub 页面地址有误，未打开浏览器；"
                                   "可以把这份校准直接发给其他玩家。"));
        verifyPlayerCopy(lastNotice(bench.notices));

        // No browser at all reads the same either way.
        bench.backend.setShareResult(shareAnswer(QStringLiteral("VERIFIED")));
        bench.seams.setOpenResult(false);
        bench.c.share();
        QCOMPARE(bench.seams.opened.size(), 1);
        QCOMPARE(lastNotice(bench.notices), QString::fromUtf8("没能打开浏览器。校准码已复制，可以直接发给其他玩家。"));
        QCOMPARE(bench.seams.copied.size(), 3);
    }

    void shareRefusalIsExplainedByReason_data()
    {
        QTest::addColumn<QString>("reason");
        QTest::addColumn<QString>("needle");
        QTest::newRow("no-profile") << "NO_PROFILE" << QString::fromUtf8("请先完成校准");
        QTest::newRow("not-local") << "NOT_LOCAL" << QString::fromUtf8("软件自带");
        // §20.5: a shared profile in use is shared once it is proven; SHARED now only means the
        // code text is not on this machine.
        QTest::newRow("shared-not-proven") << "SHARED_NOT_PROVEN"
            << QString::fromUtf8("这份共享校准还在核对中，等它记录过一次完整的随机任务后再试。");
        QTest::newRow("shared") << "SHARED"
            << QString::fromUtf8("这份共享校准在本机找不到对应的校准码，暂时无法分享。");
        QTest::newRow("not-shareable") << "NOT_SHAREABLE" << QString::fromUtf8("暂时不能分享");
        QTest::newRow("missing") << "" << QString::fromUtf8("暂时不能分享");
    }

    void shareRefusalIsExplainedByReason()
    {
        QFETCH(QString, reason);
        QFETCH(QString, needle);
        ShareBench bench;
        bench.backend.failType = QStringLiteral("GetCalibrationShareCode");
        bench.backend.errorCode = QStringLiteral("ERR_SHARE_CODE_UNAVAILABLE");
        bench.backend.errorMessage = QStringLiteral("profile file drifted: D:/data/cn.local.json");
        if (!reason.isEmpty())
            bench.backend.errorDetails = {{QStringLiteral("reason"), reason}};

        bench.c.share();
        QCOMPARE(lastNotice(bench.notices), mr::SharedCalibrationController::shareRefusalMessage(reason));
        QVERIFY2(lastNotice(bench.notices).contains(needle), qPrintable(lastNotice(bench.notices)));
        verifyPlayerCopy(lastNotice(bench.notices));
        QVERIFY(bench.seams.opened.isEmpty());
        QVERIFY(bench.seams.copied.isEmpty());
    }

    void importShowsTheCollectorsMessageAsIs_data()
    {
        QTest::addColumn<QString>("outcome");
        QTest::addColumn<QString>("message");
        QTest::addColumn<bool>("applied");
        QTest::addColumn<QString>("reason");
        QTest::addColumn<QString>("provenance");
        QTest::newRow("applied") << "APPLIED"
            << QString::fromUtf8("校准码已导入。登录或排本时会自动检查是否可用。") << true << "" << "";
        QTest::newRow("not-applicable") << "NOT_APPLICABLE"
            << QString::fromUtf8("这份校准码适用于客户端版本 2026.09.02.0000.0000，当前客户端版本是 2026.09.01.0000.0000，不能通用。")
            << false << "OTHER_BUILD" << "";
        QTest::newRow("malformed") << "MALFORMED"
            << QString::fromUtf8("这不是一份能识别的校准码：内容为空。") << false
            << "E_SHARE_CODE_EMPTY" << "";
        // §18.5: the Collector's own sentence is the one that distinguishes a code the
        // index lists from one it does not, and a revoked one from a malformed one. The
        // desktop adds nothing to it and drops nothing from it.
        QTest::newRow("applied-published") << "APPLIED"
            << QString::fromUtf8("校准码已导入：它与公开仓库里 3 人提交的校准一致，下次登录核实通过就开始记录。")
            << true << "" << "PUBLISHED";
        QTest::newRow("applied-unpublished") << "APPLIED"
            << QString::fromUtf8("校准码已导入：它没有在公开仓库里发布过，要登录并排一次本、核实通过后才启用。")
            << true << "" << "IMPORTED";
        QTest::newRow("revoked") << "NOT_APPLICABLE"
            << QString::fromUtf8("这份校准码已被撤回，不能再用。")
            << false << "REVOKED" << "";
    }

    void importShowsTheCollectorsMessageAsIs()
    {
        QFETCH(QString, outcome);
        QFETCH(QString, message);
        QFETCH(bool, applied);
        QFETCH(QString, reason);
        QFETCH(QString, provenance);
        SharedBackend backend;
        backend.importResult = {{QStringLiteral("outcome"), outcome},
                                {QStringLiteral("reason"), reason.isEmpty() ? QJsonValue(QJsonValue::Null)
                                                                            : QJsonValue(reason)},
                                {QStringLiteral("message"), message},
                                {QStringLiteral("code_sha256"), QJsonValue::Null}};
        if (!provenance.isEmpty())
            backend.importResult.insert(QStringLiteral("provenance"), provenance);
        mr::SharedCalibrationController c;
        c.setBackend(&backend);
        QSignalSpy finished(&c, &mr::SharedCalibrationController::importFinished);
        QSignalSpy notices(&c, &mr::SharedCalibrationController::notice);
        QSignalSpy rereads(&c, &mr::SharedCalibrationController::refreshRequested);

        c.importCode(QStringLiteral("  \n") + QLatin1String(kVectorCode) + QStringLiteral("\n"));
        QCOMPARE(backend.calls, QStringList{QStringLiteral("ImportCalibrationCode")});
        QCOMPARE(backend.payloads.first(), (QJsonObject{{QStringLiteral("code"), QLatin1String(kVectorCode)}}));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().at(0).toBool(), applied);
        QCOMPARE(finished.first().at(1).toString(), message);
        QCOMPARE(notices.count(), applied ? 1 : 0);
        QCOMPARE(rereads.count(), applied ? 1 : 0);
        if (applied)
            QCOMPARE(lastNotice(notices), message);
    }

    // ImportCalibrationCode.message_ref (contracts/collector-texts.md): the answer is
    // shown in the interface language; a key this build does not know shows the
    // Collector's Chinese, as before the catalogue.
    void importShowsTheMessageByItsKey()
    {
        const QVariantMap why = mrtest::textRef("sharing.code.not_a_code");
        const QVariantMap ref = mrtest::textRef("sharing.import.not_imported", {{QStringLiteral("reason"), why}});
        const QString chinese = mr::collector_text::chinese(ref);
        QCOMPARE(chinese, QString::fromUtf8("校准码未导入：") + mr::collector_text::chinese(why));
        for (const bool known : {true, false}) {
            SharedBackend backend;
            backend.importResult = {{QStringLiteral("outcome"), QStringLiteral("MALFORMED")},
                                    {QStringLiteral("reason"), QStringLiteral("E_SHARE_CODE_NOT_A_CODE")},
                                    {QStringLiteral("message"), chinese},
                                    {QStringLiteral("message_ref"),
                                     known ? QJsonObject::fromVariantMap(ref)
                                           : QJsonObject{{QStringLiteral("key"), QStringLiteral("sharing.import.brand_new")}}},
                                    {QStringLiteral("code_sha256"), QJsonValue::Null}};
            mr::SharedCalibrationController c;
            c.setBackend(&backend);
            QSignalSpy finished(&c, &mr::SharedCalibrationController::importFinished);
            const mrtest::MarkedLanguage language;
            c.importCode(QLatin1String(kVectorCode));
            QCOMPARE(finished.count(), 1);
            // Nested sentences are rendered too: the reason reads in the same language.
            QCOMPARE(finished.first().at(1).toString(),
                     known ? QStringLiteral("[sharing.import.not_imported] ")
                                 + QString::fromUtf8("校准码未导入：")
                                 + mrtest::marked("sharing.code.not_a_code", mr::collector_text::chinese(why))
                           : chinese);
        }
    }

    void onlyAnEmptyImportMessageFallsBackToOurOwnSentence()
    {
        SharedBackend backend;
        backend.importResult = {{QStringLiteral("outcome"), QStringLiteral("APPLIED")},
                                {QStringLiteral("reason"), QJsonValue::Null},
                                {QStringLiteral("message"), QString()},
                                {QStringLiteral("code_sha256"), QJsonValue::Null}};
        mr::SharedCalibrationController c;
        c.setBackend(&backend);
        QSignalSpy finished(&c, &mr::SharedCalibrationController::importFinished);
        c.importCode(QLatin1String(kVectorCode));
        QCOMPARE(finished.count(), 1);
        QVERIFY(finished.first().at(0).toBool());
        QVERIFY(!finished.first().at(1).toString().isEmpty());
        verifyPlayerCopy(finished.first().at(1).toString());
    }

    void anEmptyImportIsNeverSent()
    {
        SharedBackend backend;
        mr::SharedCalibrationController c;
        c.setBackend(&backend);
        QSignalSpy finished(&c, &mr::SharedCalibrationController::importFinished);
        c.importCode(QStringLiteral(" \t\n"));
        QVERIFY(backend.calls.isEmpty());
        QCOMPARE(finished.count(), 1);
        QVERIFY(!finished.first().at(0).toBool());
        QVERIFY(finished.first().at(1).toString().contains(QString::fromUtf8("粘贴")));
    }

    void aSecondImportWhileTheFirstIsPendingIsAnswered()
    {
        SharedBackend backend;
        backend.holdType = QStringLiteral("ImportCalibrationCode");
        mr::SharedCalibrationController c;
        c.setBackend(&backend);
        QSignalSpy finished(&c, &mr::SharedCalibrationController::importFinished);
        c.importCode(QLatin1String(kVectorCode));
        QVERIFY(c.busy());
        QCOMPARE(finished.count(), 0);

        // The dialog waits for importFinished; a refused second send must still answer it.
        c.importCode(QLatin1String(kVectorCode));
        QCOMPARE(backend.count("ImportCalibrationCode"), 1);
        QCOMPARE(finished.count(), 1);
        QVERIFY(!finished.first().at(0).toBool());
        verifyPlayerCopy(finished.first().at(1).toString());
    }

    void acceptSendsAnEmptyRequestAndRereadsStatus()
    {
        SharedBackend backend;
        backend.outcome = QStringLiteral("ACCEPTED");
        mr::SharedCalibrationController c;
        c.setBackend(&backend);
        QSignalSpy notices(&c, &mr::SharedCalibrationController::notice);
        QSignalSpy rereads(&c, &mr::SharedCalibrationController::refreshRequested);
        c.acceptQueueInference();
        QCOMPARE(backend.calls, QStringList{QStringLiteral("AcceptSharedQueueInference")});
        QVERIFY(backend.payloads.first().isEmpty());
        QCOMPARE(rereads.count(), 1);
        verifyPlayerCopy(lastNotice(notices));
    }

    void rejectSendsAnEmptyRequestAndRereadsStatus_data()
    {
        QTest::addColumn<QString>("withdrawn");
        QTest::addColumn<int>("dropped");
        QTest::addColumn<QString>("needle");
        QTest::newRow("withdrawn") << "cn.2026.09.01.0000.0000.shared" << 0 << QString::fromUtf8("已停止使用共享校准");
        QTest::newRow("dropped") << "" << 2 << QString::fromUtf8("已取消共享校准的检查");
        QTest::newRow("nothing") << "" << 0 << QString::fromUtf8("已改为本机校准");
    }

    void rejectSendsAnEmptyRequestAndRereadsStatus()
    {
        QFETCH(QString, withdrawn);
        QFETCH(int, dropped);
        QFETCH(QString, needle);
        SharedBackend backend;
        backend.rejectResult = {{QStringLiteral("withdrawn_profile_id"),
                                 withdrawn.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(withdrawn)},
                                {QStringLiteral("dropped_candidates"), dropped}};
        mr::SharedCalibrationController c;
        c.setBackend(&backend);
        QSignalSpy notices(&c, &mr::SharedCalibrationController::notice);
        QSignalSpy rereads(&c, &mr::SharedCalibrationController::refreshRequested);
        c.reject();
        QCOMPARE(backend.calls, QStringList{QStringLiteral("RejectSharedCalibration")});
        QVERIFY(backend.payloads.first().isEmpty());
        QVERIFY2(lastNotice(notices).contains(needle), qPrintable(lastNotice(notices)));
        // The withdrawn profile id is diagnostics, not a sentence.
        verifyPlayerCopy(lastNotice(notices));
        QCOMPARE(rereads.count(), 1);
    }

    void errorDetailsReachAHandlerOnBothDeliveryPaths()
    {
        QObject owner;
        const QJsonObject details{{QStringLiteral("reason"), QStringLiteral("SHARED")}};

        auto *later = new mr::BackendReply(QStringLiteral("1"), QStringLiteral("GetCalibrationShareCode"), &owner);
        QPointer<mr::BackendReply> laterGuard(later);
        QString seenLater;
        later->whenDone(&owner, [&](bool, const QVariantMap &, const QString &, const QString &) {
            seenLater = laterGuard ? laterGuard->errorDetails().value(QStringLiteral("reason")).toString() : QString();
        });
        later->fail(QStringLiteral("ERR_SHARE_CODE_UNAVAILABLE"), QStringLiteral("x"), details);
        QCOMPARE(seenLater, QStringLiteral("SHARED"));

        auto *already = new mr::BackendReply(QStringLiteral("2"), QStringLiteral("GetCalibrationShareCode"), &owner);
        QPointer<mr::BackendReply> alreadyGuard(already);
        already->fail(QStringLiteral("ERR_SHARE_CODE_UNAVAILABLE"), QStringLiteral("x"), details);
        QString seenAlready;
        already->whenDone(&owner, [&](bool, const QVariantMap &, const QString &, const QString &) {
            seenAlready = alreadyGuard ? alreadyGuard->errorDetails().value(QStringLiteral("reason")).toString() : QString();
        });
        QCOMPARE(seenAlready, QStringLiteral("SHARED"));
    }

    // -- application wiring -------------------------------------------------

    void outcomesBecomeToastsAndTheStatusIsReread()
    {
        SharedBackend backend;
        mr::AppController app(&backend, nullptr);
        QTest::qWait(80);
        backend.calls.clear();
        app.calibration()->shared()->reject();
        QTRY_COMPARE(backend.count("GetCaptureStatus"), 1);
        QVERIFY(app.toastMessage().contains(QString::fromUtf8("已取消共享校准的检查")));
        QCOMPARE(backend.count("QueryRuns"), 0);
    }

    void aSharedProfileListensUnderItsOwnName()
    {
        SharedBackend backend;
        backend.capture.insert(QStringLiteral("profile_status"), QStringLiteral("VERIFIED"));
        backend.capture.insert(QStringLiteral("profile_origin"), QStringLiteral("SHARED_CALIBRATION"));
        backend.capture.insert(QStringLiteral("calibration"),
                               calibrationWith(QStringLiteral("OBSERVING"), sharedStatus(QStringLiteral("VERIFIED"))));
        mr::AutomaticRecordingController recording(&backend);
        recording.refresh();
        QTRY_COMPARE(recording.state(), QStringLiteral("listening"));
        QVERIFY(!recording.attention());
        QVERIFY(recording.message().contains(QString::fromUtf8("共享校准已启用")));
        verifyPlayerCopy(recording.message());
    }

    void consentIsAskedForOnTheBanner()
    {
        SharedBackend backend;
        backend.capture.insert(QStringLiteral("calibration"),
                               calibrationWith(QStringLiteral("OBSERVING"), sharedStatus(QStringLiteral("AWAITING_CONSENT"))));
        mr::AutomaticRecordingController recording(&backend);
        recording.refresh();
        QTRY_COMPARE(recording.state(), QStringLiteral("calibrating"));
        QVERIFY(recording.attention());
        QVERIFY(!recording.pendingAlert());
        QVERIFY(recording.message().contains(QString::fromUtf8("同意")));
        verifyPlayerCopy(recording.message());
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(SharedCalibrationRequests)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    SharedCalibrationRequestsTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "SharedCalibrationRequestsTests.moc"
