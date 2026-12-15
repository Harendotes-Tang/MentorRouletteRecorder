// ---------------------------------------------------------------------------
// DutyCommunityController::request: how one 副本提醒与导随宏 request's outcome reaches
// the dialog. A failure carries its error code and whether it was put off rather than
// refused - never sent, lost on the way, or answered with a retryable code - so the
// GitHub device-authorization poll asks again only when asking again can help
// (review 2026-12-14, #31). Also checks which requests the dialog sends at
// reconnect and between a delete response and the list that follows it.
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
#include <QQuickStyle>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <QTimer>

#include <functional>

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
