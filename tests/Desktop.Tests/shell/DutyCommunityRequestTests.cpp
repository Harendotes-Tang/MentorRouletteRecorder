// ---------------------------------------------------------------------------
// DutyCommunityController::request: how one 副本提醒与导随宏 request's outcome reaches
// the dialog. A failure carries its error code and whether it was put off rather than
// refused - never sent, lost on the way, or answered with a retryable code - so the
// GitHub device-authorization poll asks again only when asking again can help
// (review 2026-12-14, #31). Also checks which requests the dialog sends at
// reconnect and between a delete response and the list that follows it, and what
// a submission keeps of a refusal or a direct submit answered meanwhile.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "TestCollectorGuard.h"
#include "DutyCommunityController.h"
#include "DutyCommunitySceneFixture.h"
#include "BundledFonts.h"
#include "IBackend.h"

#include <QApplication>
#include <QFont>
#include <QJsonArray>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickStyle>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <QTimer>

#include <functional>
#include <memory>

namespace {

/// Hands every request to \a settle on the next turn of the event loop.
class SettlingBackend final : public mr::IBackend
{
public:
    std::function<void(mr::BackendReply *)> settle;

    QString backendName() const override { return QStringLiteral("ipc"); }
    bool isConnected() const override { return true; }

    mr::BackendReply *request(const QString &messageType, const QJsonObject & = {}) override
    {
        auto *reply = new mr::BackendReply(QStringLiteral("test"), messageType, this);
        QTimer::singleShot(0, reply, [this, reply] { settle(reply); });
        return reply;
    }
};

class DutyCommunityRequestTests : public QObject
{
    Q_OBJECT

    /// Sends one request settled by \a settle and returns what the dialog is told.
    static QList<QVariant> answer(const std::function<void(mr::BackendReply *)> &settle)
    {
        SettlingBackend backend;
        backend.settle = settle;
        mr::DutyCommunityController controller(&backend);
        QSignalSpy answered(&controller, &mr::DutyCommunityController::answered);
        controller.request(7, QStringLiteral("account"));
        if (!answered.wait(3000) || answered.count() != 1)
            return {};
        return answered.takeFirst();
    }

private Q_SLOTS:
    void initTestCase()
    {
        registerSceneQmlTypes();
    }

    void onlyThePlayersVisitRequestsARefreshAfterBrowse()
    {
        Scene scene;
        scene.backend.setCommunityLibraryFetched(true);
        QObject *dialog = openCommunityDialog(scene);
        QVERIFY2(dialog, qPrintable(scene.errors));
        dialog->setProperty("tab", QStringLiteral("public"));
        QTRY_VERIFY(!dialog->property("refreshing").toBool());
        QVERIFY(dialog->property("online").toBool());

        scene.backend.holdCommunityBrowse = true;
        scene.backend.heldCommunityAction = QStringLiteral("refresh");
        const int serial = dialog->property("serial").toInt();
        Q_EMIT scene.app->backendChanged();
        QCOMPARE(dialog->property("serial").toInt(), serial);

        scene.backend.connected = false;
        Q_EMIT scene.backend.connectionChanged();
        scene.backend.connected = true;
        Q_EMIT scene.backend.connectionChanged();
        QTRY_COMPARE(scene.backend.pendingCommunityBrowse.size(), 1);
        const QJsonObject cached{{QStringLiteral("status"), QStringLiteral("ready")},
                                 {QStringLiteral("online"), true}, {QStringLiteral("cached"), true},
                                 {QStringLiteral("entries"), QJsonArray{}}};
        scene.backend.pendingCommunityBrowse.takeFirst()->succeed(cached);
        QTRY_VERIFY(!dialog->property("refreshing").toBool());
        QVERIFY(!scene.backend.heldCommunityReply);

        // A real visit while the saved online switch is still being read must
        // schedule a refresh, but only after the reply permits it.
        dialog->setProperty("tab", QStringLiteral("local"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "reload"));
        QTRY_COMPARE(scene.backend.pendingCommunityBrowse.size(), 1);
        dialog->setProperty("tab", QStringLiteral("public"));
        QVERIFY(!scene.backend.heldCommunityReply);
        scene.backend.pendingCommunityBrowse.takeFirst()->succeed(cached);
        QTRY_VERIFY(scene.backend.heldCommunityReply);
        scene.backend.heldCommunityReply->succeed(cached);
        QTRY_VERIFY(!dialog->property("refreshing").toBool());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    void aStaleReviewWaitsForAnExplicitRefresh()
    {
        Scene scene;
        scene.backend.setCommunityLibraryFetched(true);
        QObject *dialog = openCommunityDialog(scene);
        QVERIFY2(dialog, qPrintable(scene.errors));
        dialog->setProperty("tab", QStringLiteral("public"));
        QTRY_VERIFY(!dialog->property("refreshing").toBool());
        scene.app->setMaintainerToolsVisible(true);
        auto *review = dialog->findChild<QObject *>(QStringLiteral("dutyCommunityReviewDialog"));
        QVERIFY(review && QMetaObject::invokeMethod(dialog, "openReview"));
        QTRY_VERIFY(review->property("configured").toBool());
        const int before = dialog->property("publicRequest").toInt();
        scene.backend.heldCommunityAction = QStringLiteral("review_dispatch");
        QVERIFY(QMetaObject::invokeMethod(review, "submit"));
        QVERIFY(scene.backend.heldCommunityReply);
        scene.backend.heldCommunityReply->succeed({{QStringLiteral("status"), QStringLiteral("review_stale")}});
        QTRY_COMPARE(review->property("reviewOutcome").toString(), QStringLiteral("review_stale"));
        QCOMPARE(dialog->property("publicRequest").toInt(), before);
        QVERIFY(scene.click(QStringLiteral("dutyCommunityReviewRefresh")));
        QTRY_COMPARE(dialog->property("publicRequest").toInt(), before + 1);
        QTRY_VERIFY(!dialog->property("refreshing").toBool());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    void deleteKeepsTheSecondEntryUntilTheListAnswers_data()
    {
        QTest::addColumn<bool>("refuseList");
        QTest::newRow("fresh-list") << false;
        QTest::newRow("busy-after-delete") << true;
    }

    void deleteKeepsTheSecondEntryUntilTheListAnswers()
    {
        QFETCH(bool, refuseList);
        Scene scene;
        QObject *dialog = openCommunityDialog(scene);
        QVERIFY2(dialog, qPrintable(scene.errors));
        openListGroups(dialog);
        const QStringList shown = rowIds(dialog->property("shownRows"));
        QVERIFY(shown.size() >= 2);
        const QString first = dialog->property("currentId").toString();
        QVERIFY(!first.isEmpty());
        const QString second = shown.at(0) == first ? shown.at(1) : shown.at(0);
        QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, second)));
        QVERIFY(scene.click(QStringLiteral("dutyCommunityDelete")));
        scene.backend.heldCommunityAction = QStringLiteral("list");
        QVERIFY(scene.click(QStringLiteral("dutyCommunityConfirmDelete")));
        QTRY_VERIFY(scene.backend.heldCommunityReply);
        QCOMPARE(dialog->property("currentId").toString(), second);
        QVERIFY(dialog->property("confirmingDelete").toBool());
        QVERIFY(!scene.item(QStringLiteral("dutyCommunitySubmit"), true));
        QVERIFY(!scene.item(QStringLiteral("dutyCommunityExport"), true));

        // Even an explicit selection change cannot expose live actions under a double click.
        QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, first)));
        auto *submit = scene.item(QStringLiteral("dutyCommunitySubmit"), true);
        auto *exportButton = scene.item(QStringLiteral("dutyCommunityExport"), true);
        QVERIFY(submit && !submit->isEnabled());
        QVERIFY(exportButton && !exportButton->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QStringList{first})));
        QCOMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
        scene.backend.heldCommunityAction.clear();
        if (refuseList)
            scene.backend.heldCommunityReply->fail("ERR_DB_BUSY", "busy");
        else
            QVERIFY(QMetaObject::invokeMethod(dialog, "loadLocal"));
        QTRY_VERIFY(!dialog->property("deleting").toBool());
        QVERIFY(!rowIds(dialog->property("localRows")).contains(second));
        QVERIFY(rowIds(dialog->property("localRows")).contains(first));
        QVERIFY(submit->isEnabled() && exportButton->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QStringList{second})));
        QCOMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    // Review 2026-12-16 (the residue of 2026-12-14 #12): a 删除 question left open when the window
    // closed was still up, armed, when the window opened again on the same entry.
    void aDeleteQuestionDoesNotOutliveTheWindow()
    {
        Scene scene;
        QObject *dialog = openCommunityDialog(scene);
        QVERIFY2(dialog, qPrintable(scene.errors));
        // As a fresh opening leaves it, on the entry the list starts with.
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(dialog, "openFor"));
        QTRY_VERIFY(dialog->property("visible").toBool());
        const QString first = dialog->property("currentId").toString();
        QVERIFY(!first.isEmpty());
        QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityDelete"), true));
        QVERIFY(scene.click(QStringLiteral("dutyCommunityDelete")));
        QTRY_VERIFY(dialog->property("confirmingDelete").toBool());
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());

        QVERIFY(QMetaObject::invokeMethod(dialog, "openFor"));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QCOMPARE(dialog->property("currentId").toString(), first);
        QVERIFY(!dialog->property("confirmingDelete").toBool());
        QVERIFY(!scene.item(QStringLiteral("dutyCommunityConfirmDelete"), true));
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    // Review 2026-12-16: entries left out after the Collector refused them (items_refused) still held
    // the rest to CC-BY-SA when one of them was taken from a CC-BY-SA entry, and came back unmarked
    // when 删去看不见的字符 or 另存个人版本 started the submission again.
    void whatIsLeftOutAfterARefusalStaysOut()
    {
        Scene scene;
        QObject *dialog = openCommunityDialog(scene);
        QVERIFY2(dialog, qPrintable(scene.errors));
        auto *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
        QVERIFY(submission);
        const QStringList ids = rowIds(dialog->property("localRows"));
        QVERIFY(ids.size() >= 4);
        const QString &kept = ids.at(2);
        const QString &refused = ids.at(3);
        QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QVariant(QStringList{kept, refused}))));
        QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
        // The refused entry is a copy of another player's CC-BY-SA entry; the kept one is the player's own.
        QVariantList rows = qmlList(submission->property("selected"));
        QCOMPARE(rowIds(rows), (QStringList{kept, refused}));
        QVariantMap derived = rows.at(1).toMap();
        derived.insert(QStringLiteral("upstream"), QVariantMap{
            {QStringLiteral("id"), QStringLiteral("someone-elses-entry")},
            {QStringLiteral("license"), QStringLiteral("CC-BY-SA-4.0")},
            {QStringLiteral("issue"), 7}, {QStringLiteral("revision"), 1},
            {QStringLiteral("author"), QVariantMap{{QStringLiteral("login"), QStringLiteral("sharer")},
                                                   {QStringLiteral("id"), 77}}}});
        rows.replace(1, derived);
        submission->setProperty("selected", rows);
        QVERIFY(submission->property("requiresShareAlike").toBool());
        submission->setProperty("refused", QVariantMap{{refused, QStringLiteral("refused")}});
        QVERIFY(QMetaObject::invokeMethod(submission, "leaveOutRefused"));
        QVERIFY(!submission->property("requiresShareAlike").toBool());
        QCOMPARE(rowIds(submission->property("submittable")), QStringList{kept});

        // 删去看不见的字符 on the kept entry saves it and starts again: the refused one stays out.
        QVERIFY(QMetaObject::invokeMethod(submission, "removeRefusedCharacters", Q_ARG(QVariant, rows.at(0))));
        QTRY_COMPARE(rowIds(submission->property("selected")), QStringList{kept});
        QCOMPARE(rowIds(submission->property("submittable")), QStringList{kept});
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    // Review 2026-12-16: an Issue created through the signed-in account while the library was being
    // read again (a reconnect asks for it) left the form as it was and said nothing, so a second
    // click created a second Issue. Created is created: the form closes and says so.
    void aDirectSubmissionIsConfirmedWhateverHappenedMeanwhile()
    {
        Scene scene;
        scene.backend.setCommunityGithubConfigured(true);
        QObject *dialog = openCommunityDialog(scene);
        QVERIFY2(dialog, qPrintable(scene.errors));
        QTRY_VERIFY(dialog->property("configured").toBool());
        const QStringList ids = rowIds(dialog->property("localRows"));
        QVERIFY(!ids.isEmpty());
        auto *authorization = dialog->property("authorization").value<QObject *>();
        QVERIFY(authorization);
        authorization->setProperty("account", QVariantMap{{QStringLiteral("login"), QStringLiteral("fixture")},
                                                          {QStringLiteral("id"), 123}});
        QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QVariant(QStringList{ids.first()}))));
        QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
        scene.backend.holdCommunitySubmission = true;
        auto *consent = scene.item(QStringLiteral("dutyCommunityConsent"), true);
        QVERIFY(consent);
        consent->setProperty("checked", true);
        QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
        QVERIFY(submission);
        QTRY_VERIFY(submission->property("canSubmit").toBool() && submission->property("account").isValid());
        QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunitySubmitNative"), true));
        QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmitNative")));
        QTRY_COMPARE(scene.backend.pendingCommunitySubmissions.size(), 1);
        QCOMPARE(scene.backend.lastCommunitySubmission.value(QStringLiteral("action")).toString(), QStringLiteral("submit"));

        dialog->setProperty("publicAction", QStringLiteral("list"));
        QVERIFY(dialog->property("refreshing").toBool());
        scene.backend.pendingCommunitySubmissions.first()->succeed(
            {{QStringLiteral("status"), QStringLiteral("submitted")}, {QStringLiteral("issue"), 130}});
        QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
        QCOMPARE(dialog->property("note").toString(), QString::fromUtf8("已提交投稿，等待工作流处理。"));
        QCOMPARE(dialog->property("issueText").toString(), QStringLiteral("130"));
        QVERIFY(qmlList(dialog->property("basket")).isEmpty());
        dialog->setProperty("publicAction", QString());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    // Review 2026-12-16: a device-grant poll that failed on the way, and was asked again, made the
    // 点赞 window say 「输入无效或操作失败。 (transport_error)」 while the poll went on; a failure that
    // ended it said the same instead of what went wrong.
    void aPutOffPollKeepsAskingForTheCode()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import MentorRecorder
Item {
    id: root
    property var answers: ({})
    property int reports: 0
    QtObject {
        id: fakeStore
        function call(action, payload, done) { done(root.answers[action]) }
        function report(result) { root.reports += 1 }
    }
    DutyCommunityAuthorization { objectName: "authorization"; store: fakeStore }
})", QUrl());
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *authorization = root->findChild<QObject *>(QStringLiteral("authorization"));
        QVERIFY(authorization);
        auto *poll = authorization->property("poll").value<QObject *>();
        QVERIFY(poll);
        const auto answers = [&root](const QVariantMap &poll) {
            root->setProperty("answers", QVariantMap{
                {QStringLiteral("sign_in"), QVariantMap{{QStringLiteral("status"), QStringLiteral("authorizing")},
                                                        {QStringLiteral("user_code"), QStringLiteral("ABCD-1234")},
                                                        {QStringLiteral("interval"), 5}}},
                {QStringLiteral("poll"), poll}});
        };
        const QString lost = QString::fromUtf8("请求在途中丢失");
        answers({{QStringLiteral("status"), QStringLiteral("transport_error")}, {QStringLiteral("message"), lost},
                 {QStringLiteral("code"), QStringLiteral("ERR_INTERNAL")}, {QStringLiteral("put_off"), true}});
        QVERIFY(QMetaObject::invokeMethod(authorization, "auth", Q_ARG(QVariant, QStringLiteral("sign_in"))));
        QCOMPARE(authorization->property("resultStatus").toString(), QStringLiteral("authorizing"));
        QVERIFY(poll->property("running").toBool());

        QVERIFY(QMetaObject::invokeMethod(authorization, "auth", Q_ARG(QVariant, QStringLiteral("poll"))));
        QVERIFY(poll->property("running").toBool());
        QVERIFY(authorization->property("authorizing").toBool());
        QCOMPARE(authorization->property("code").toString(), QStringLiteral("ABCD-1234"));
        QCOMPARE(authorization->property("resultStatus").toString(), QStringLiteral("authorizing"));

        // Refused outright: the poll ends and the window says what went wrong.
        const QString refused = QString::fromUtf8("采集服务拒绝了请求");
        answers({{QStringLiteral("status"), QStringLiteral("transport_error")}, {QStringLiteral("message"), refused},
                 {QStringLiteral("code"), QStringLiteral("ERR_INTERNAL")}, {QStringLiteral("put_off"), false}});
        QVERIFY(QMetaObject::invokeMethod(authorization, "auth", Q_ARG(QVariant, QStringLiteral("poll"))));
        QVERIFY(!poll->property("running").toBool());
        QVERIFY(!authorization->property("authorizing").toBool());
        QCOMPARE(authorization->property("resultStatus").toString(), QStringLiteral("transport_error"));
        QCOMPARE(authorization->property("resultMessage").toString(), refused);
    }

    void anAnsweredRequestPassesItsResultThrough()
    {
        const auto said = answer([](mr::BackendReply *reply) {
            reply->succeed({{QStringLiteral("status"), QStringLiteral("signed_out")}});
        });
        QCOMPARE(said.size(), 3);
        QCOMPARE(said.at(0).toInt(), 7);
        QCOMPARE(said.at(1).toMap().value(QStringLiteral("status")).toString(), QStringLiteral("signed_out"));
        QVERIFY(said.at(2).toString().isEmpty());
    }

    void aFailureSaysWhetherItWasPutOff_data()
    {
        QTest::addColumn<QString>("how");
        QTest::addColumn<QString>("code");
        QTest::addColumn<bool>("putOff");
        // The Collector's own refusals: asked again, they would be refused again.
        QTest::newRow("refused-internal") << QStringLiteral("refused") << QStringLiteral("ERR_INTERNAL") << false;
        QTest::newRow("refused-bad-request") << QStringLiteral("refused") << QStringLiteral("ERR_BAD_REQUEST") << false;
        // Answered with a code that says nothing was done yet.
        QTest::newRow("busy") << QStringLiteral("refused") << QStringLiteral("ERR_DB_BUSY") << true;
        QTest::newRow("timed-out") << QStringLiteral("refused") << QStringLiteral("ERR_TIMEOUT") << true;
        // Never answered by the Collector at all: these keep a generic code, so only the
        // reply's own transport state can tell them from a refusal.
        QTest::newRow("never-sent") << QStringLiteral("unsent") << QStringLiteral("ERR_INTERNAL") << true;
        QTest::newRow("lost-on-the-way") << QStringLiteral("transport") << QStringLiteral("ERR_INTERNAL") << true;
    }

    void aFailureSaysWhetherItWasPutOff()
    {
        QFETCH(QString, how);
        QFETCH(QString, code);
        QFETCH(bool, putOff);
        const auto said = answer([how, code](mr::BackendReply *reply) {
            const QString message = QStringLiteral("fixture failure");
            if (how == QLatin1String("unsent"))
                reply->failUnsent(code, message);
            else if (how == QLatin1String("transport"))
                reply->failTransport(code, message);
            else
                reply->fail(code, message);
        });
        QCOMPARE(said.size(), 3);
        const QVariantMap result = said.at(1).toMap();
        QCOMPARE(result.value(QStringLiteral("error_code")).toString(), code);
        QVERIFY(result.contains(QStringLiteral("put_off")));
        QCOMPARE(result.value(QStringLiteral("put_off")).toBool(), putOff);
        QCOMPARE(said.at(2).toString(), QStringLiteral("fixture failure"));
    }

    void withoutABackendTheRequestIsRefusedAtOnce()
    {
        mr::DutyCommunityController controller(nullptr);
        QSignalSpy answered(&controller, &mr::DutyCommunityController::answered);
        controller.request(3, QStringLiteral("account"));
        QCOMPARE(answered.count(), 1);
        QCOMPARE(answered.first().at(0).toInt(), 3);
        QVERIFY(answered.first().at(1).toMap().isEmpty());
        QVERIFY(!answered.first().at(2).toString().isEmpty());
    }
};

} // namespace

MR_DESKTOP_TEST_SUITE(DutyCommunityRequest)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    DutyCommunityRequestTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DutyCommunityRequestTests.moc"
