// 副本提醒与导随宏's maintainer review on the shared library tab: an entry marked 已核验 or 未核验
// from the published snapshot, followed until the library shows it, and never sent again from the
// old snapshot. The rest of the tab is DutyCommunityLibraryTests.cpp.
//
// The scene is the statistics float's (StatisticsSceneFixture.h), opened on Main.qml.

#include "DesktopTestRunner.h"
#include "DutyCommunitySceneFixture.h"
#include "TestCollectorGuard.h"
#include "BundledFonts.h"

#include <QApplication>
#include <QDir>
#include <QFont>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTest>

#include <algorithm>
#include <iterator>

namespace {
class DutyCommunityReviewTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void maintainerReviewUsesThePublishedSnapshot();
    void aFinishedReviewLeavesTheListBeforeTheLibraryShowsIt();
    void aSettledReviewIsNotSentAgainFromTheOldSnapshot();
};
} // namespace

void DutyCommunityReviewTests::initTestCase()
{
    QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence()));
    registerSceneQmlTypes();
}

void DutyCommunityReviewTests::maintainerReviewUsesThePublishedSnapshot()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    dialog->setProperty("tab", QStringLiteral("public"));
    const QVariantMap online{{QStringLiteral("enabled"), true}};
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadPublic", Q_ARG(QVariant, QStringLiteral("online")),
                                      Q_ARG(QVariant, online)));
    QTRY_COMPARE(rowIds(dialog->property("publicRows")).size(), 6);

    const auto open = QStringLiteral("dutyCommunityReviewOpen");
    const auto apply = QStringLiteral("dutyCommunityReviewApply");
    QVERIFY(!scene.item(open, true));
    auto *review = dialog->findChild<QObject *>(QStringLiteral("dutyCommunityReviewDialog"));
    QVERIFY(review);
    QVERIFY(QMetaObject::invokeMethod(dialog, "openReview"));
    QVERIFY(!review->property("visible").toBool());

    scene.app->setMaintainerToolsVisible(true);
    QTRY_VERIFY(scene.item(open, true));
    QVERIFY(scene.click(open));
    QTRY_VERIFY(review->property("visible").toBool());
    QTRY_VERIFY(review->property("configured").toBool());
    QCOMPARE(review->property("filter").toString(), QStringLiteral("community"));
    QCOMPARE(qmlList(review->property("rows")).size(), 5);
    auto *filter = scene.item(QStringLiteral("dutyCommunityReviewFilter"), true);
    QVERIFY(filter && filter->property("naturalWidth").toReal() > 0);
    QVERIFY(filter->width() >= filter->property("naturalWidth").toReal() - 1);
    auto *entries = scene.item(QStringLiteral("dutyCommunityReviewEntries"), true);
    QVERIFY(entries);
    scene.mainWindow()->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(scene.mainWindow()));
    entries->forceActiveFocus();
    QTRY_VERIFY(entries->hasActiveFocus());
    QTest::keyClick(scene.mainWindow(), Qt::Key_Down);
    QTRY_COMPARE(entries->property("currentIndex").toInt(), 1);
    QTest::keyClick(scene.mainWindow(), Qt::Key_Up);
    QTRY_COMPARE(entries->property("currentIndex").toInt(), 0);
    auto pick = qmlMap(review->property("current"));
    QCOMPARE(pick.value(QStringLiteral("status")).toString(), QStringLiteral("community"));
    QCOMPARE(pick.value(QStringLiteral("revision")).toInt(), 1);
    const QString id = pick.value(QStringLiteral("id")).toString();

    QVERIFY(scene.click(apply));
    QTRY_COMPARE(review->property("reviewOutcome").toString(), QStringLiteral("review_queued"));
    QCOMPARE(qmlList(review->property("rows")).size(), 5);
    QVERIFY(!scene.item(apply, true)->property("enabled").toBool());
    QVERIFY(QMetaObject::invokeMethod(review, "queryRun"));
    QTRY_COMPARE(review->property("reviewOutcome").toString(), QStringLiteral("review_visible"));
    QCOMPARE(qmlList(review->property("rows")).size(), 4);
    QCOMPARE(scene.item(QStringLiteral("dutyCommunityReviewOutcome"), true)->property("text").toString(),
             s("共享库已显示新的核验状态。"));

    auto *verifiedLabel = visibleText(filter, s("已核验"));
    QVERIFY(verifiedLabel);
    QTest::mouseClick(scene.mainWindow(), Qt::LeftButton, {},
        verifiedLabel->mapToScene(QPointF(verifiedLabel->width() / 2, verifiedLabel->height() / 2)).toPoint());
    QTRY_COMPARE(review->property("filter").toString(), QStringLiteral("verified"));
    const auto verified = qmlList(review->property("rows"));
    QCOMPARE(verified.size(), 2);
    const auto updated = std::ranges::find_if(verified, [&id](const QVariant &item) {
        return item.toMap().value(QStringLiteral("id")).toString() == id;
    });
    QVERIFY(updated != verified.cend());
    QCOMPARE(updated->toMap().value(QStringLiteral("revision")).toInt(), 2);

    QVERIFY(QMetaObject::invokeMethod(review, "pick",
                                      Q_ARG(QVariant, static_cast<int>(std::distance(verified.cbegin(), updated)))));
    QCOMPARE(scene.item(apply, true)->property("text").toString(), s("改为未核验"));
    QVERIFY(scene.click(apply));
    QTRY_COMPARE(review->property("reviewOutcome").toString(), QStringLiteral("review_queued"));
    QVERIFY(QMetaObject::invokeMethod(review, "queryRun"));
    QTRY_COMPARE(review->property("reviewOutcome").toString(), QStringLiteral("review_visible"));
    QCOMPARE(qmlList(review->property("rows")).size(), 1);
    // The entry sent has left 已核验; the one left is picked before it is sent (#37).
    QVERIFY(QMetaObject::invokeMethod(review, "pick", Q_ARG(QVariant, 0)));
    QVERIFY(scene.click(apply));
    QTRY_COMPARE(review->property("reviewOutcome").toString(), QStringLiteral("review_queued"));
    scene.backend.heldCommunityAction = QStringLiteral("review_run");
    QVERIFY(QMetaObject::invokeMethod(review, "queryRun"));
    QVERIFY(scene.backend.heldCommunityReply);
    scene.backend.heldCommunityReply->succeed({{QStringLiteral("status"), QStringLiteral("review_unavailable")}});
    QTRY_COMPARE(review->property("reviewOutcome").toString(), QStringLiteral("review_unavailable"));
    QVERIFY(QMetaObject::invokeMethod(review, "queryRun"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityReviewStopTracking")));
    scene.backend.heldCommunityReply->succeed({{QStringLiteral("status"), QStringLiteral("review_succeeded")}});
    QTRY_COMPARE(review->property("reviewOutcome").toString(), QStringLiteral("review_tracking_stopped"));
    QVERIFY(scene.item(QStringLiteral("dutyCommunityReviewRunLink"), true));
    QVERIFY(scene.item(apply, true)->isEnabled());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// A finished review run moves its entry to the new status at once, while GitHub's CDN still serves
// the old snapshot, and the pane keeps asking until the library shows it (owner, 2026-12-06:
// 核验成功后没有从未核验里删去). The list is built anew on every library read and when a run
// settles, and a list view then goes back to its first row: the pick follows its entry by id, and
// once the entry has left the list nothing is picked, so the button never goes out for another
// entry (review 2026-12-14, #37).
void DutyCommunityReviewTests::aFinishedReviewLeavesTheListBeforeTheLibraryShowsIt()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    dialog->setProperty("tab", QStringLiteral("public"));
    const QVariantMap online{{QStringLiteral("enabled"), true}};
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadPublic", Q_ARG(QVariant, QStringLiteral("online")),
                                      Q_ARG(QVariant, online)));
    QTRY_COMPARE(rowIds(dialog->property("publicRows")).size(), 6);
    scene.backend.setCommunityStaleRefreshes(2);
    scene.app->setMaintainerToolsVisible(true);
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityReviewOpen"), true));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityReviewOpen")));
    auto *review = dialog->findChild<QObject *>(QStringLiteral("dutyCommunityReviewDialog"));
    QVERIFY(review);
    QTRY_VERIFY(review->property("visible").toBool() && review->property("configured").toBool());
    QCOMPARE(qmlList(review->property("rows")).size(), 5);
    const auto ids = [&] {
        QStringList out;
        const QVariantList rows = qmlList(review->property("rows"));
        for (const QVariant &item : rows)
            out << item.toMap().value(QStringLiteral("id")).toString();
        return out;
    };
    const auto currentId = [&] { return qmlMap(review->property("current")).value(QStringLiteral("id")).toString(); };
    auto *entries = scene.item(QStringLiteral("dutyCommunityReviewEntries"), true);
    QVERIFY(entries);
    scene.mainWindow()->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(scene.mainWindow()));
    entries->forceActiveFocus();
    QTRY_VERIFY(entries->hasActiveFocus());
    QTest::keyClick(scene.mainWindow(), Qt::Key_Down);
    QTest::keyClick(scene.mainWindow(), Qt::Key_Down);
    QTRY_COMPARE(currentId(), ids().at(2));
    const QString id = currentId();
    // The library read again hands over the same entries as new rows: the pick stays, and so do
    // the keyboard and Space, on its row rather than the first (#37).
    dialog->setProperty("publicRows", dialog->property("publicRows"));
    QCOMPARE(currentId(), id);
    QTRY_COMPARE(entries->property("currentIndex").toInt(), 2);
    QTRY_VERIFY(entries->property("currentItem").value<QQuickItem *>()->hasActiveFocus());
    QTest::keyClick(scene.mainWindow(), Qt::Key_Space);
    QCOMPARE(currentId(), id);
    QVERIFY(scene.click(QStringLiteral("dutyCommunityReviewApply")));
    QTRY_COMPARE(review->property("reviewOutcome").toString(), QStringLiteral("review_queued"));
    QCOMPARE(qmlMap(review->property("submission")).value(QStringLiteral("id")).toString(), id);
    QVERIFY(QMetaObject::invokeMethod(review, "queryRun"));

    // The run succeeded but the library still has the old snapshot: the entry has left 未核验,
    // and nothing there is picked in its place.
    QTRY_COMPARE(review->property("reviewOutcome").toString(), QStringLiteral("review_waiting_publication"));
    QTRY_VERIFY(!dialog->property("refreshing").toBool());
    QCOMPARE(qmlList(review->property("rows")).size(), 4);
    QVERIFY(currentId().isEmpty());
    QTRY_COMPARE(entries->property("currentIndex").toInt(), -1);
    QVERIFY(!scene.item(QStringLiteral("dutyCommunityReviewApply"), true));
    review->setProperty("filter", QStringLiteral("verified"));
    QTRY_VERIFY(ids().contains(id));
    QVERIFY(QMetaObject::invokeMethod(review, "pick", Q_ARG(QVariant, ids().indexOf(id))));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityReviewPublicStatus"), true)->property("text").toString()
                    .contains(s("等待共享库刷新")));
    QVERIFY(!scene.item(QStringLiteral("dutyCommunityReviewApply"), true)->property("enabled").toBool());

    // Every 15 s the pane asks again; the second of these finds the new snapshot.
    QObject *timer = review->findChild<QObject *>(QStringLiteral("dutyCommunityReviewPublicationTimer"));
    QVERIFY(timer && timer->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(timer, "triggered"));
    QTRY_VERIFY(!dialog->property("refreshing").toBool());
    QCOMPARE(review->property("reviewOutcome").toString(), QStringLiteral("review_waiting_publication"));
    review->setProperty("publicationChecks", 1);
    QVERIFY(QMetaObject::invokeMethod(timer, "triggered"));
    QTRY_COMPARE(review->property("reviewOutcome").toString(), QStringLiteral("review_visible"));
    QVERIFY(ids().contains(id));
    QVERIFY(!scene.item(QStringLiteral("dutyCommunityReviewPublicStatus"), true)->property("text").toString()
                 .contains(s("等待共享库刷新")));
    QCOMPARE(qmlMap(review->property("settled")).size(), 0);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// R2b-3 (audit 2026-12-06): an entry listed under the status a finished run gave it, before the
// library shows that, is not sent again, also once another entry's run has finished: the snapshot
// still holds its old status and revision, so 「改为未核验」 would send 已核验 again and the
// workflow would refuse the revision.
void DutyCommunityReviewTests::aSettledReviewIsNotSentAgainFromTheOldSnapshot()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    dialog->setProperty("tab", QStringLiteral("public"));
    const QVariantMap online{{QStringLiteral("enabled"), true}};
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadPublic", Q_ARG(QVariant, QStringLiteral("online")),
                                      Q_ARG(QVariant, online)));
    QTRY_COMPARE(rowIds(dialog->property("publicRows")).size(), 6);
    scene.backend.setCommunityStaleRefreshes(2);
    scene.app->setMaintainerToolsVisible(true);
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityReviewOpen"), true));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityReviewOpen")));
    auto *review = dialog->findChild<QObject *>(QStringLiteral("dutyCommunityReviewDialog"));
    QVERIFY(review);
    QTRY_VERIFY(review->property("visible").toBool() && review->property("configured").toBool());
    const auto apply = QStringLiteral("dutyCommunityReviewApply");
    const auto outcome = [&] { return review->property("reviewOutcome").toString(); };
    // Two entries of 未核验 marked 已核验, each run finished while the library is still the old one.
    QStringList done;
    for (int run = 0; run < 2; ++run) {
        // The first run's entry leaves 未核验 and nothing is picked until the maintainer picks (#37).
        QVERIFY(QMetaObject::invokeMethod(review, "pick", Q_ARG(QVariant, 0)));
        done << qmlMap(review->property("current")).value(QStringLiteral("id")).toString();
        QVERIFY(scene.click(apply));
        QTRY_COMPARE(outcome(), QStringLiteral("review_queued"));
        QVERIFY(QMetaObject::invokeMethod(review, "queryRun"));
        QTRY_COMPARE(outcome(), QStringLiteral("review_waiting_publication"));
        QTRY_VERIFY(!dialog->property("refreshing").toBool());
    }
    QVERIFY(done.at(0) != done.at(1));
    review->setProperty("filter", QStringLiteral("verified"));
    const auto ids = [&] {
        QStringList out;
        const QVariantList rows = qmlList(review->property("rows"));
        for (const QVariant &item : rows)
            out << item.toMap().value(QStringLiteral("id")).toString();
        return out;
    };
    QTRY_VERIFY(ids().contains(done.at(0)));
    QVERIFY(QMetaObject::invokeMethod(review, "pick", Q_ARG(QVariant, ids().indexOf(done.at(0)))));
    QTRY_COMPARE(qmlMap(review->property("current")).value(QStringLiteral("id")).toString(), done.at(0));
    QCOMPARE(scene.item(apply, true)->property("text").toString(), s("改为未核验"));
    QVERIFY(!scene.item(apply, true)->property("enabled").toBool());
    QVERIFY(QMetaObject::invokeMethod(review, "submit"));
    QCOMPARE(qmlMap(review->property("submission")).value(QStringLiteral("id")).toString(), done.at(1));
    QCOMPARE(outcome(), QStringLiteral("review_waiting_publication"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

MR_DESKTOP_TEST_SUITE(DutyCommunityReview)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    DutyCommunityReviewTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DutyCommunityReviewTests.moc"
