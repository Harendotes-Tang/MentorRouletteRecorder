// 副本提醒与导随宏's shared library tab: entries that read alike folded under the first one,
// the job filter, each entry's 👍 on GitHub, the maintainer's review, shared text shown as written
// and the status icons it may show. (The 收藏 star is in DutyCommunityInteraction; the float's
// module in OverlayDutyNotes.)
//
// The scene is the statistics float's (StatisticsSceneFixture.h), opened on Main.qml.

#include "DesktopTestRunner.h"
#include "DutyCommunitySceneFixture.h"
#include "MockBackendTestSupport.h"
#include "ScopedEnvironmentVariable.h"
#include "StatusCatalog.h"
#include "TestCollectorGuard.h"
#include "BundledFonts.h"

#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QJsonArray>
#include <QQuickItem>
#include <QQuickStyle>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <algorithm>
#include <iterator>

namespace {
class DutyCommunityLibraryTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void communityPublicLibraryFoldsAndFilters();
    void sharedLibraryShowsLikesAndSortsByThem();
    void sharedLibraryLikesAndUnlikesAfterDeviceAuthorization();
    void maintainerReviewUsesThePublishedSnapshot();
    void aFinishedReviewLeavesTheListBeforeTheLibraryShowsIt();
    void aSettledReviewIsNotSentAgainFromTheOldSnapshot();
    void aTransportFailureKeepsTheAccountAndThePoll();
    void aJobOfferedOnlyWhileTickedKeepsItsRowWhenUnticked();
    void sharedTextShowsItsMarkupAsWritten();
    void statusCatalogOffersOnlyTheIconsAtHand();
    void reminderFormInsertsStatusesAndPreviewsTheirIcons();
    void emptySnapshotMarksInstalledSourceRemoved();
    void reopeningKeepsTheActiveRefresh();
    void changedLocalPageIsReadAgainFromTheStart();
    void localPageAcceptsOnlyValidOffsets();
public:
    Q_INVOKABLE void rememberUrl(const QUrl &url) { opened << url; }
    QList<QUrl> opened;
};

QString mockId(int number)
{
    return QStringLiteral("00000000-0000-4000-8000-%1").arg(number, 12, 10, QLatin1Char('0'));
}

/// The visible items called `name` in the visual tree under `root` (list delegates are not
/// QObject children of the list), for rows the list's delegates repeat.
QList<QQuickItem *> visibleNamed(QQuickItem *root, const QString &name)
{
    QList<QQuickItem *> out;
    if (!root || !root->isVisible()) return out;
    if (root->objectName() == name) out << root;
    const QList<QQuickItem *> children = root->childItems();
    for (QQuickItem *child : children)
        out << visibleNamed(child, name);
    return out;
}
} // namespace

void DutyCommunityLibraryTests::initTestCase()
{
    QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence()));
    registerSceneQmlTypes();
}

// The public library folds entries that read alike under the first one (「另有 N 条相似」) and
// can be narrowed to a job (owner, 2026-11-23). The two text pairs are the
// publisher's own test cases: 0.96 alike folds, 0.8 does not.
void DutyCommunityLibraryTests::communityPublicLibraryFoldsAndFilters()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const auto id = [](int number) { return QStringLiteral("00000000-0000-4000-8000-%1").arg(number, 12, 10, QLatin1Char('0')); };
    dialog->setProperty("tab", QStringLiteral("public"));
    dialog->setProperty("publicRows", QVariantList{
        publicEntry(201, "macro", "/p 辛苦了嗷♡ <se.2>\n/p 下次见", "", 4),
        publicEntry(202, "macro", "/p 辛苦了嗷♡ <se.4>\n/p 下次见！", "TANK", 4),
        publicEntry(203, "macro", "/p辛苦了!", "WHM", 0),
        publicEntry(204, "macro", "/p辛苦了~", "PLD,BRD", 4),
        publicEntry(205, "reminder", "/p 辛苦了嗷♡ <se.2>\n/p 下次见", "", 0)});
    const auto listed = [&] {
        QStringList out;
        const QVariantList rows = qmlList(dialog->property("listRows"));
        for (const QVariant &entry : rows)
            out << entry.toMap().value(QStringLiteral("row")).toMap().value(QStringLiteral("content")).toMap()
                       .value(QStringLiteral("id")).toString();
        return out;
    };
    QTRY_COMPARE(listed(), (QStringList{id(201), id(203), id(204), id(205)}));
    openListGroups(dialog);
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunitySimilarToggle"), true));
    QCOMPARE(scene.item(QStringLiteral("dutyCommunitySimilarToggle"), true)->property("text").toString(), s("另有 1 条相似"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySimilarToggle")));
    QTRY_COMPARE(listed(), (QStringList{id(201), id(202), id(203), id(204), id(205)}));
    QCOMPARE(scene.item(QStringLiteral("dutyCommunitySimilarToggle"), true)->property("text").toString(), s("收起相似"));

    // The open entry is always a row on screen: choosing a folded one opens its group, closing
    // the group moves to the entry that stays, and a ticked entry hidden by folding is not acted on.
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySimilarToggle")));
    QTRY_COMPARE(listed().size(), 4);
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, id(202))));
    QTRY_COMPARE(listed().size(), 5);
    QCOMPARE(dialog->property("currentId").toString(), id(202));
    dialog->setProperty("basket", QVariantList{id(202)});
    QCOMPARE(qmlList(dialog->property("checkedIds")).size(), 1);
    QVERIFY(QMetaObject::invokeMethod(dialog, "toggleGroup", Q_ARG(QVariant, id(201))));
    QTRY_COMPARE(listed().size(), 4);
    QCOMPARE(dialog->property("currentId").toString(), id(201));
    QCOMPARE(qmlList(dialog->property("checkedIds")).size(), 0);
    dialog->setProperty("basket", QVariantList());

    // 职业: a 职能 covers its jobs and a job its 职能; 不限 is the entries without one.
    QVERIFY(scene.item(QStringLiteral("dutyCommunityJobFilter"), true));
    const auto setFilter = [&](const char *key, const QVariantList &choice) {
        QVERIFY(QMetaObject::invokeMethod(dialog, "setFilter", Q_ARG(QVariant, QString::fromLatin1(key)),
                                          Q_ARG(QVariant, QVariant(choice))));
    };
    const auto withJob = [&](const QString &choice) {
        setFilter("job", {choice});
        QStringList out = rowIds(dialog->property("filtered"));
        out.sort();
        return out;
    };
    QCOMPARE(withJob(QStringLiteral("PLD")), (QStringList{id(202), id(204)}));
    QCOMPARE(withJob(QStringLiteral("TANK")), (QStringList{id(202), id(204)}));
    QCOMPARE(withJob(QStringLiteral("HEALER")), QStringList{id(203)});
    QCOMPARE(withJob(QStringLiteral("ANY")), (QStringList{id(201), id(205)}));
    // 不限 and the five 职能 lead, so a long list of jobs never pushes them out of the panel.
    const QVariantList jobOptions = qmlList(dialog->property("jobOptions"));
    QStringList leading;
    for (int i = 0; i < 6 && i < jobOptions.size(); ++i)
        leading << jobOptions.at(i).toMap().value(QStringLiteral("value")).toString();
    QCOMPARE(leading, (QStringList{QStringLiteral("ANY"), QStringLiteral("TANK"), QStringLiteral("HEALER"),
                                   QStringLiteral("MELEE"), QStringLiteral("RANGED"), QStringLiteral("CASTER")}));
    QVERIFY(dialog->property("filterActive").toBool());

    // The detail names the licence by its code; what it allows is said on hover.
    setFilter("job", {});
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, id(201))));
    QTRY_VERIFY(visibleText(scene.mainWindow()->contentItem(), s("CC BY 4.0")));
    QTRY_VERIFY(visibleText(scene.mainWindow()->contentItem(), s("社区投稿 · 未核验")));
    QTRY_VERIFY(visibleText(scene.mainWindow()->contentItem(), QStringLiteral("2026-11-23")));

    // Each tab keeps its own filters: a choice left on the public tab does not narrow the local list.
    setFilter("job", {QStringLiteral("PLD")});
    dialog->setProperty("tab", QStringLiteral("local"));
    QTRY_COMPARE(rowIds(dialog->property("filtered")).size(), rowIds(dialog->property("localRows")).size());
    QVERIFY(!dialog->property("filterActive").toBool());
    dialog->setProperty("tab", QStringLiteral("public"));
    setFilter("job", {});

    // The panel lists a dozen rows before a search: a chosen option past them keeps its row, and
    // the rest are counted for the hint that a search finds them (audit 2026-11-26 K3-3).
    QQuickItem *jobFilter = scene.item(QStringLiteral("dutyCommunityJobFilter"), true);
    QVERIFY(jobFilter);
    QVariantList many;
    for (int number = 0; number < 15; ++number)
        many << QVariantMap{{QStringLiteral("value"), QStringLiteral("J%1").arg(number)},
                            {QStringLiteral("label"), QStringLiteral("Job %1").arg(number)},
                            {QStringLiteral("sub"), QString()}, {QStringLiteral("count"), 1}};
    jobFilter->setProperty("options", many);
    jobFilter->setProperty("selection", QVariantList{QStringLiteral("J14")});
    QVariant shown;
    // listed(term, kept, previous): the panel passes the selection and the options it took when it
    // opened.
    QVERIFY(QMetaObject::invokeMethod(jobFilter, "listed", Q_RETURN_ARG(QVariant, shown), Q_ARG(QVariant, QString()),
                                      Q_ARG(QVariant, jobFilter->property("selection")), Q_ARG(QVariant, QVariant(many))));
    QStringList values;
    const QVariantList options = qmlMap(shown).value(QStringLiteral("rows")).toList();
    for (const QVariant &option : options)
        values << option.toMap().value(QStringLiteral("value")).toString();
    QCOMPARE(values.size(), 13);
    QCOMPARE(values.last(), QStringLiteral("J14"));
    QCOMPARE(qmlMap(shown).value(QStringLiteral("hidden")).toInt(), 2);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunityLibraryTests::reopeningKeepsTheActiveRefresh()
{
    Scene scene;
    scene.backend.setCommunityLibraryFetched(true);
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QObject *service = dialog->property("service").value<QObject *>();
    QVERIFY(service);
    scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), false);
    scene.backend.setReplyDelay(10000, QStringLiteral("DutyCommunity"));
    dialog->setProperty("online", true);
    dialog->setProperty("tab", QStringLiteral("public"));
    QCOMPARE(dialog->property("publicAction").toString(), QStringLiteral("refresh"));
    QQuickItem *refresh = scene.item(QStringLiteral("dutyCommunityRefresh"), true);
    QVERIFY(refresh);
    auto *spin = refresh->findChild<QObject *>(QStringLiteral("buttonIconSpin"));
    QVERIFY(spin);
    QTRY_VERIFY(spin->property("running").toBool());
    QVERIFY(!refresh->property("enabled").toBool());
    scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
    QTRY_VERIFY(!spin->property("running").toBool());
    scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), false);
    QTRY_VERIFY(spin->property("running").toBool());
    const int ticket = dialog->property("serial").toInt();
    const int generation = dialog->property("publicRequest").toInt();
    QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QTRY_VERIFY(!spin->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(dialog, "openFor"));
    QTRY_VERIFY(dialog->property("opened").toBool());
    dialog->setProperty("tab", QStringLiteral("public"));
    QCOMPARE(dialog->property("publicRequest").toInt(), generation);
    QTRY_VERIFY(spin->property("running").toBool());

    const auto row = publicEntry(48, "macro", "/p ready", "", 0).value(QStringLiteral("content")).toMap();
    const QVariantMap snapshot{{QStringLiteral("status"), QStringLiteral("ready")}, {QStringLiteral("online"), true},
                               {QStringLiteral("cached"), true}, {QStringLiteral("entries"), QVariantList{row}}};
    const auto reply = [&](int id, const QVariantMap &result) {
        return QMetaObject::invokeMethod(service, "answered", Q_ARG(int, id), Q_ARG(QVariantMap, result),
                                         Q_ARG(QString, QString()));
    };
    QVERIFY(reply(ticket, snapshot));
    QTRY_COMPARE(rowIds(dialog->property("publicRows")), QStringList{row.value(QStringLiteral("id")).toString()});
    QVERIFY(!dialog->property("refreshing").toBool());
    QTRY_VERIFY(!spin->property("running").toBool());
    // It finishes the turn it is in before standing still (AppButton.busyShown).
    QTRY_VERIFY(!spin->property("settling").toBool());
    auto *icon = refresh->findChild<QQuickItem *>(QStringLiteral("buttonIcon"));
    QVERIFY(icon);
    QCOMPARE(icon->rotation(), 0);
    QVERIFY(refresh->property("enabled").toBool());

    // An explicit switch-off supersedes another network refresh, even if that refresh answers last.
    QVERIFY(QMetaObject::invokeMethod(dialog, "refreshPublic"));
    const int superseded = dialog->property("serial").toInt();
    const QVariantMap disable{{QStringLiteral("enabled"), false}};
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadPublic", Q_ARG(QVariant, QStringLiteral("online")),
                                      Q_ARG(QVariant, disable)));
    auto offline = snapshot;
    offline.insert(QStringLiteral("online"), false);
    offline.insert(QStringLiteral("status"), QStringLiteral("offline"));
    QVERIFY(reply(dialog->property("serial").toInt(), offline));
    QVERIFY(reply(superseded, snapshot));
    QVERIFY(!dialog->property("online").toBool());
    QCOMPARE(dialog->property("libraryStatus").toString(), QStringLiteral("offline"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunityLibraryTests::emptySnapshotMarksInstalledSourceRemoved()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    auto installed = publicEntry(42, "macro", "/p ready", "", 0);
    installed.insert(QStringLiteral("upstream"), installed.value(QStringLiteral("content")));
    dialog->setProperty("localRows", QVariantList{installed});
    const auto removed = [&] {
        return visibleText(scene.item(QStringLiteral("dutyCommunityDetail"), true), QStringLiteral("已移除"));
    };
    QTRY_COMPARE(dialog->property("currentId").toString(),
                 installed.value(QStringLiteral("content")).toMap().value(QStringLiteral("id")).toString());
    // No snapshot was fetched at startup. The same empty list from a valid cache is authoritative.
    QVERIFY(!removed());
    scene.backend.holdCommunityBrowse = true;
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadPublic", Q_ARG(QVariant, QStringLiteral("browse")),
                                      Q_ARG(QVariant, QVariantMap{})));
    QTRY_COMPARE(scene.backend.pendingCommunityBrowse.size(), 1);
    scene.backend.pendingCommunityBrowse.takeFirst()->succeed({
        {QStringLiteral("status"), QStringLiteral("offline")}, {QStringLiteral("online"), false},
        {QStringLiteral("cached"), true}, {QStringLiteral("entries"), QJsonArray()}});
    QTRY_VERIFY(removed());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// 共享库 shows each entry's 👍 on GitHub (owner, 2026-11-27): the count on its row and on the
// detail's 点赞 button, with explicit browser fallback when the GitHub App is unconfigured; 点赞最多 puts
// the most liked first. An entry the workflow has not reached yet shows neither. The counts come
// from the mock library, as CommunityLibrary hands them over.
void DutyCommunityLibraryTests::sharedLibraryShowsLikesAndSortsByThem()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QDesktopServices::setUrlHandler(QStringLiteral("https"), this, "rememberUrl");
    const auto urlGuard = qScopeGuard([] { QDesktopServices::unsetUrlHandler(QStringLiteral("https")); });
    opened.clear();
    dialog->setProperty("tab", QStringLiteral("public"));
    const QVariantMap online{{QStringLiteral("enabled"), true}};
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadPublic", Q_ARG(QVariant, QStringLiteral("online")),
                                      Q_ARG(QVariant, online)));
    QTRY_COMPARE(rowIds(dialog->property("publicRows")).size(), 6);
    QTRY_COMPARE(qmlMap(dialog->property("publicLikes")).size(), 5);
    QVERIFY(QMetaObject::invokeMethod(dialog, "showEveryPlace"));
    openListGroups(dialog);

    // A row shows its count; 104 has no like comment yet.
    QQuickItem *content = scene.mainWindow()->contentItem();
    QTRY_VERIFY(!visibleNamed(content, QStringLiteral("dutyCommunityRowLikes")).isEmpty());
    QStringList counts;
    const QList<QQuickItem *> likeRows = visibleNamed(content, QStringLiteral("dutyCommunityRowLikes"));
    for (QQuickItem *likes : likeRows) {
        const QList<QQuickItem *> children = likes->childItems();
        for (QQuickItem *child : children)
            if (child->inherits("QQuickText")) counts << child->property("text").toString();
    }
    QVERIFY2(counts.contains(QStringLiteral("27")) && counts.contains(QStringLiteral("0")), qPrintable(counts.join(u',')));
    QCOMPARE(visibleNamed(content, QStringLiteral("dutyCommunityRowLikes")).size(),
             qmlList(dialog->property("listRows")).size() - 1);

    // 点赞最多: 105 (27), 101 (12), 102 (3) in that order, the entry without a count last.
    QVERIFY(QMetaObject::invokeMethod(dialog, "setSort", Q_ARG(QVariant, QStringLiteral("likes"))));
    QStringList order;
    const QVariantList sortedRows = qmlList(dialog->property("listRows"));
    for (const QVariant &entry : sortedRows)
        order << entry.toMap().value(QStringLiteral("row")).toMap().value(QStringLiteral("content")).toMap()
                     .value(QStringLiteral("id")).toString();
    QVERIFY2(order.indexOf(mockId(105)) == 0 && order.indexOf(mockId(101)) < order.indexOf(mockId(102))
                 && order.last() == mockId(104), qPrintable(order.join(u',')));
    QVERIFY(QMetaObject::invokeMethod(dialog, "setSort", Q_ARG(QVariant, QStringLiteral("updated"))));

    // The button offers an explicit browser action for an unconfigured build.
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, mockId(105))));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityDetailLike"), true));
    QCOMPARE(scene.item(QStringLiteral("dutyCommunityDetailLike"), true)->property("text").toString(), s("点赞 27"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityDetailLike")));
    QVERIFY(opened.isEmpty());
    const auto browser = QStringLiteral("dutyCommunityLikeOpenGitHub");
    QTRY_VERIFY(scene.item(browser, true));
    QVERIFY(scene.click(browser));
    QCOMPARE(opened, (QList<QUrl>{QUrl(QStringLiteral(
        "https://github.com/Harendotes-Tang/MentorRecorder-Calibrations/issues/132#issuecomment-2400000105"))}));
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, mockId(104))));
    QTRY_COMPARE(dialog->property("currentId").toString(), mockId(104));
    QVERIFY(!scene.item(QStringLiteral("dutyCommunityDetailLike"), true));

    // Local entries have no 👍; the star is theirs.
    dialog->setProperty("tab", QStringLiteral("local"));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityDetailFavorite"), true));
    QVERIFY(!scene.item(QStringLiteral("dutyCommunityDetailLike"), true));
    QVERIFY(visibleNamed(content, QStringLiteral("dutyCommunityRowLikes")).isEmpty());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunityLibraryTests::sharedLibraryLikesAndUnlikesAfterDeviceAuthorization()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    scene.backend.setCommunityLibraryFetched(true);
    scene.backend.setCommunityGithubConfigured(true);
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QDesktopServices::setUrlHandler(QStringLiteral("https"), this, "rememberUrl");
    const auto urlGuard = qScopeGuard([] { QDesktopServices::unsetUrlHandler(QStringLiteral("https")); });
    opened.clear();
    dialog->setProperty("tab", QStringLiteral("public"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "showEveryPlace"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, mockId(105))));
    const auto detail = QStringLiteral("dutyCommunityDetailLike");
    const auto signIn = QStringLiteral("dutyCommunityLikeSignIn");
    QTRY_VERIFY(scene.item(detail, true) && scene.item(detail, true)->isEnabled());
    QVERIFY(scene.click(detail));
    QTRY_VERIFY(scene.item(signIn, true));
    QVERIFY(scene.click(signIn));
    auto *authorization = dialog->findChild<QObject *>(QStringLiteral("dutyCommunityLikeAccess"));
    QVERIFY(authorization);
    QTRY_VERIFY(!authorization->property("visible").toBool());
    QTRY_VERIFY(scene.item(detail, true)->isEnabled());
    QCOMPARE(scene.item(detail, true)->property("text").toString(), s("点赞 27"));

    scene.backend.setReplyDelay(350, QStringLiteral("DutyCommunity"));
    QVERIFY(scene.click(detail));
    QVERIFY(!scene.item(detail, true)->isEnabled());
    QCOMPARE(scene.item(detail, true)->property("text").toString(), s("点赞 27"));
    QTRY_COMPARE(scene.item(detail, true)->property("text").toString(), s("已点赞 28"));
    QVERIFY(scene.item(detail, true)->property("iconFilled").toBool());
    QVERIFY(scene.click(detail));
    QVERIFY(!scene.item(detail, true)->isEnabled());
    QTRY_COMPARE(scene.item(detail, true)->property("text").toString(), s("点赞 27"));
    QVERIFY(!scene.item(detail, true)->property("iconFilled").toBool());
    QVERIFY(opened.isEmpty());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunityLibraryTests::maintainerReviewUsesThePublishedSnapshot()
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
void DutyCommunityLibraryTests::aFinishedReviewLeavesTheListBeforeTheLibraryShowsIt()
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
void DutyCommunityLibraryTests::aSettledReviewIsNotSentAgainFromTheOldSnapshot()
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

// A failed request says nothing about the GitHub account: it stays, and 退出 GitHub with it (the
// Collector may still hold the token). A device grant's poll put off - the Collector busy, the
// request or its answer lost on the way - is asked again while the code can still be valid; a
// refusal of the Collector's own, or a grant past that, stops it (review 2026-12-14, #31).
void DutyCommunityLibraryTests::aTransportFailureKeepsTheAccountAndThePoll()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    auto *auth = dialog->property("authorization").value<QObject *>();
    QObject *service = dialog->property("service").value<QObject *>();
    QObject *poll = auth ? auth->property("poll").value<QObject *>() : nullptr;
    QVERIFY(auth && service && poll);
    // Sends \a action and answers it at once, before the mock does; a failure is \a code alone.
    const auto ask = [&](const char *action, const QVariantMap &result, const char *code = nullptr) {
        QMetaObject::invokeMethod(auth, "auth", Q_ARG(QVariant, QString::fromLatin1(action)));
        const QVariantMap answer = code ? QVariantMap{{QStringLiteral("error_code"), QString::fromLatin1(code)}} : result;
        return QMetaObject::invokeMethod(service, "answered", Q_ARG(int, dialog->property("serial").toInt()),
            Q_ARG(QVariantMap, answer), Q_ARG(QString, code ? QStringLiteral("fixture failure") : QString()));
    };
    const auto login = [&] { return qmlMap(auth->property("account")).value(QStringLiteral("login")).toString(); };
    const QVariantMap grant{{QStringLiteral("status"), QStringLiteral("authorizing")},
                            {QStringLiteral("user_code"), QStringLiteral("USER-3")}, {QStringLiteral("interval"), 5}};
    const auto polling = [&] { return auth->property("authorizing").toBool() && poll->property("running").toBool(); };

    QVERIFY(ask("account", {{QStringLiteral("status"), QStringLiteral("signed_in")},
                            {QStringLiteral("account"), QVariantMap{{QStringLiteral("login"), QStringLiteral("player")}}}}));
    for (const char *code : {"ERR_PIPE_CLOSED", "ERR_INTERNAL"}) {
        QVERIFY(ask("account", {}, code));
        QVERIFY(ask("sign_out", {}, code));
        QCOMPARE(login(), QStringLiteral("player"));
    }
    QVERIFY(ask("sign_in", grant));
    for (const char *code : {"ERR_DB_BUSY", "ERR_TIMEOUT", "ERR_PIPE_CLOSED", "ERR_DISCONNECTED"}) {
        QVERIFY(QMetaObject::invokeMethod(poll, "stop"));
        QVERIFY2(ask("poll", {}, code) && polling(), code);
    }
    QCOMPARE(auth->property("code").toString(), QStringLiteral("USER-3"));
    QVERIFY(ask("poll", {}, "ERR_INTERNAL"));
    QVERIFY(!polling());
    // Past the longest a device code lives, a lost poll is not asked again either.
    QVERIFY(ask("sign_in", grant));
    QVERIFY(auth->setProperty("grantDeadline", 1));
    QVERIFY(ask("poll", {}, "ERR_TIMEOUT"));
    QVERIFY(!polling());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// K3-3 (audit 2026-12-06): a job no entry in range names is offered only while it is ticked.
// Unticking it from the keyboard keeps its row, counted 0, and the focus on it: the panel's rows
// are not rebuilt (docs/ui-design.md: 面板开着时勾选或取消勾选不增减行).
void DutyCommunityLibraryTests::aJobOfferedOnlyWhileTickedKeepsItsRowWhenUnticked()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    // The local entries name no job: 骑士 is listed only because it is chosen.
    QVERIFY(QMetaObject::invokeMethod(dialog, "setFilter", Q_ARG(QVariant, QStringLiteral("job")),
                                      Q_ARG(QVariant, QVariant(QVariantList{QStringLiteral("PLD")}))));
    QVERIFY(activateMainWindow(scene));
    QQuickItem *filter = scene.item(QStringLiteral("dutyCommunityJobFilter"), true);
    QVERIFY(filter);
    QObject *menu = filter->property("menu").value<QObject *>();
    QVERIFY(menu && QMetaObject::invokeMethod(menu, "open"));
    QTRY_VERIFY(menu->property("opened").toBool());
    const auto row = [&] {
        return mrtest::findVisualItem(scene.mainWindow()->contentItem(), QStringLiteral("multiFilterOption_PLD"));
    };
    QQuickItem *knight = row();
    QVERIFY(knight && knight->property("checked").toBool());
    knight->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(knight->hasActiveFocus());
    QTest::keyClick(scene.mainWindow(), Qt::Key_Space);
    QTRY_VERIFY(qmlList(dialog->property("jobFilter")).isEmpty());
    QCOMPARE(row(), knight);
    QVERIFY(!knight->property("checked").toBool());
    QVERIFY(knight->hasActiveFocus());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// R2a-4 (audit 2026-12-06): shared text holding markup is shown as written. The list's lines are
// StyledText and the reminder's detail RichText when it has status icons: every piece the author
// wrote is escaped, and the only image a reminder shows is the catalogue's icon of a status it
// names. A macro's lines are StyledText too.
void DutyCommunityLibraryTests::sharedTextShowsItsMarkupAsWritten()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const QString markup = s("<img src=\"http://127.0.0.1:9/x.png\"><a href=\"x\">l</a> & 眩晕");
    // Qt.escapeHtml (Qt 6.12) also writes the author's quotes as &quot;.
    const QString shownMarkup = s("&lt;img src=&quot;http://127.0.0.1:9/x.png&quot;&gt;&lt;a href=&quot;x&quot;&gt;l&lt;/a&gt; &amp; ");
    QVariantMap macro = publicEntry(221, "macro", "", "", 0);
    QVariantMap macroContent = macro.value(QStringLiteral("content")).toMap();
    macroContent.insert(QStringLiteral("title"), markup);
    macroContent.insert(QStringLiteral("body"), QStringLiteral("/p ") + markup);
    macro.insert(QStringLiteral("content"), macroContent);
    dialog->setProperty("tab", QStringLiteral("public"));
    dialog->setProperty("publicRows", QVariantList{macro, publicEntry(222, "reminder", markup.toUtf8().constData(), "", 0)});
    QVERIFY(QMetaObject::invokeMethod(dialog, "showEveryPlace"));
    QQuickItem *window = scene.mainWindow()->contentItem();
    QTRY_COMPARE(visibleNamed(window, QStringLiteral("dutyCommunityRowTitle")).size(), 2);
    for (const char *name : {"dutyCommunityRowTitle", "dutyCommunityRowSub"}) {
        const QList<QQuickItem *> lines = visibleNamed(window, QString::fromLatin1(name));
        for (QQuickItem *line : lines) {
            const QString text = line->property("text").toString();
            QVERIFY2(!text.contains(QStringLiteral("<img")) && !text.contains(QStringLiteral("<a ")), qPrintable(text));
            QVERIFY2(QLatin1String(name) != QLatin1String("dutyCommunityRowTitle") || text.startsWith(shownMarkup),
                     qPrintable(text));
        }
    }

    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, mockId(221))));
    QQuickItem *detail = nullptr;
    const auto findDetail = [&] {
        detail = scene.item(QStringLiteral("dutyCommunityDetail"), true);
        return detail != nullptr;
    };
    QTRY_VERIFY(findDetail() && dialog->property("currentId").toString() == mockId(221));
    QVariant line;
    QVERIFY(QMetaObject::invokeMethod(detail, "lineMarkup", Q_RETURN_ARG(QVariant, line),
                                      Q_ARG(QVariant, QStringLiteral("/p ") + markup)));
    QVERIFY2(line.toString().contains(QStringLiteral("&lt;img&nbsp;src=&quot;http")) && line.toString().contains(QStringLiteral("&amp;"))
                 && !line.toString().contains(QStringLiteral("<img")) && !line.toString().contains(QStringLiteral("<a ")),
             qPrintable(line.toString()));
    // A tab and full-width spaces stay as wide as 复制 copies them; StyledText would fold them
    // (review RV-QML-3).
    QVERIFY(QMetaObject::invokeMethod(detail, "lineMarkup", Q_RETURN_ARG(QVariant, line),
                                      Q_ARG(QVariant, QStringLiteral("/p\t<se.1>") + QString(2, QChar(0x3000))
                                                          + QString::fromUtf8("站位"))));
    QVERIFY2(line.toString().contains(QStringLiteral("&nbsp;&nbsp;&nbsp;")) && line.toString().contains(QStringLiteral("&emsp;&emsp;"))
                 && !line.toString().contains(QLatin1Char('\t')) && !line.toString().contains(QChar(0x3000)),
             qPrintable(line.toString()));

    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, mockId(222))));
    QQuickItem *body = nullptr;
    const auto findBody = [&] {
        body = scene.item(QStringLiteral("dutyCommunityReminderBody"), true);
        return body != nullptr;
    };
    QTRY_VERIFY(findBody() && dialog->property("currentId").toString() == mockId(222));
    QVariant marks;
    QVERIFY(QMetaObject::invokeMethod(dialog, "statusMarks", Q_RETURN_ARG(QVariant, marks),
                                      Q_ARG(QVariant, QStringLiteral("zh-Hans"))));
    const QString shown = body->property("text").toString();
    if (qmlList(marks).isEmpty()) {
        QCOMPARE(shown, markup);
    } else {
        // The body is a rich-text TextEdit: its text is the document Qt serialises again, which
        // writes the quotes as &quot; too.
        QVERIFY2(shown.contains(shownMarkup) && shown.count(QStringLiteral("<img ")) == 1
                     && (shown.contains(QStringLiteral("<img src=\"qrc:")) || shown.contains(QStringLiteral("<img src=\"file:"))),
                 qPrintable(shown));
    }
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// The status icons a reminder may show (audit 2026-12-06, R2a-4, R2a-5): a manifest row whose file
// leaves the icon directory, that names nothing or whose icon is missing is left out, each name is
// offered once, longest first (物理受伤加重 is found before 受伤加重), and a player's own icon goes
// before the bundled one. The bundled names leave out everyday words: 加重, Heavy and Slow.
void DutyCommunityLibraryTests::statusCatalogOffersOnlyTheIconsAtHand()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QDir dir(root.path());
    QVERIFY(dir.mkpath(QStringLiteral("icons/statuses")) && dir.mkpath(QStringLiteral("own/MentorRecorder/icons/statuses")));
    for (const char *file : {"icons/statuses/a.png", "icons/statuses/b.png", "outside.png", "own/MentorRecorder/icons/statuses/b.png"}) {
        QFile png(dir.filePath(QString::fromLatin1(file)));
        QVERIFY(png.open(QIODevice::WriteOnly) && png.write("png") == 3);
    }
    QFile manifest(dir.filePath(QStringLiteral("statuses.json")));
    QVERIFY(manifest.open(QIODevice::WriteOnly));
    manifest.write(R"({"rows": [
        {"key": "up", "file": "statuses/a.png", "width": 32, "height": 32, "names": {"zh-Hans": ["受伤加重", " "]}},
        {"key": "phys", "file": "statuses/b.png", "names": {"zh-Hans": ["物理受伤加重", "受伤加重", ""]},
         "left_out_names": {"zh-Hans": ["加重"]}},
        {"file": "../outside.png", "names": {"zh-Hans": ["越界"]}},
        {"file": "statuses/missing.png", "names": {"zh-Hans": ["缺图"]}},
        {"file": "statuses/a.png", "names": {"zh-Hans": ["", "  "], "en": [""]}}
    ]})");
    manifest.close();
    const mrtest::ScopedEnvironmentVariable own("LOCALAPPDATA", dir.filePath(QStringLiteral("own")).toLocal8Bit());
    const mr::StatusCatalog catalog(manifest.fileName(), dir.filePath(QStringLiteral("icons")));
    const QVariantList marks = catalog.marks(QStringLiteral("zh-Hans"));
    QStringList offered;
    for (const QVariant &mark : marks)
        offered << mark.toMap().value(QStringLiteral("name")).toString() + QLatin1Char('=')
                       + mark.toMap().value(QStringLiteral("source")).toString();
    QCOMPARE(offered, (QStringList{
        s("物理受伤加重=") + QUrl::fromLocalFile(dir.filePath(QStringLiteral("own/MentorRecorder/icons/statuses/b.png"))).toString(),
        s("受伤加重=") + QUrl::fromLocalFile(dir.filePath(QStringLiteral("icons/statuses/a.png"))).toString()}));
    QCOMPARE(marks.at(1).toMap().value(QStringLiteral("ratio")).toDouble(), 1.0);
    QVERIFY(catalog.marks(QStringLiteral("en")).isEmpty());
    QVERIFY(catalog.marks(QStringLiteral("fr")).isEmpty());

    // The names this build bundles, when it has the game art.
    const mr::StatusCatalog shipped;
    QStringList names;
    for (const char *language : {"zh-Hans", "zh-Hant", "en", "ja"}) {
        const QVariantList shippedMarks = shipped.marks(QString::fromLatin1(language));
        for (const QVariant &mark : shippedMarks)
            names << mark.toMap().value(QStringLiteral("name")).toString();
    }
    if (!names.isEmpty()) {
        for (const QString &word : {s("加重"), QStringLiteral("Heavy"), QStringLiteral("Slow")})
            QVERIFY2(!names.contains(word), qPrintable(word));
        QVERIFY(names.contains(s("减速")) && names.contains(s("ヘヴィ")) && names.contains(QStringLiteral("Stun")));
        QVERIFY(names.contains(s("易伤")) && names.contains(s("死宣")));
    }

    // Player shorthand (status-terms.json) counts as a name of its status: 易伤 draws 受伤加重's
    // icon. A one-character word, a name the status already has and a word the manifest keeps out
    // of matching are not taken; the 插入状态 menu lists every status by its game name in the
    // manifest's order, one without an icon at hand too (owner, 2026-12-08).
    QFile terms(dir.filePath(QStringLiteral("status-terms.json")));
    QVERIFY(terms.open(QIODevice::WriteOnly));
    terms.write(R"({"statuses": {
        "up": {"group": "damage", "aliases": {"zh-Hans": ["易伤", "易", "受伤加重"]}},
        "phys": {"group": "damage", "aliases": {"zh-Hans": ["物理易伤", "加重"]}}}})");
    terms.close();
    const mr::StatusCatalog termed(manifest.fileName(), dir.filePath(QStringLiteral("icons")), terms.fileName());
    QStringList termedNames;
    const QVariantList termedMarks = termed.marks(QStringLiteral("zh-Hans"));
    for (const QVariant &mark : termedMarks)
        termedNames << mark.toMap().value(QStringLiteral("name")).toString();
    QCOMPARE(termedNames, (QStringList{s("物理受伤加重"), s("受伤加重"), s("物理易伤"), s("易伤")}));
    QStringList menu;
    const QVariantList termRows = termed.terms(QStringLiteral("zh-Hans"));
    for (const QVariant &term : termRows) {
        const QVariantMap entry = term.toMap();
        menu << entry.value(QStringLiteral("key")).toString() + QLatin1Char(':') + entry.value(QStringLiteral("group")).toString()
                    + QLatin1Char(':') + entry.value(QStringLiteral("name")).toString() + QLatin1Char(':')
                    + entry.value(QStringLiteral("aliases")).toStringList().join(QLatin1Char('/')) + QLatin1Char(':')
                    + (entry.value(QStringLiteral("source")).toString().isEmpty() ? QStringLiteral("-") : QStringLiteral("icon"));
    }
    QCOMPARE(menu, (QStringList{s("up:damage:受伤加重:易伤:icon"), s("phys:damage:物理受伤加重:物理易伤:icon"), s("::缺图::-")}));
}

// The reminder form's 插入状态 menu lists the statuses by group under their game names, naming the
// shorthand also recognised; a pick goes in at the cursor without a space between Chinese words,
// and while the text names a status a preview under it shows the icons the reminder will have, for
// the shorthand too (owner, 2026-12-08). A macro has no such menu.
void DutyCommunityLibraryTests::reminderFormInsertsStatusesAndPreviewsTheirIcons()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVERIFY(QMetaObject::invokeMethod(dialog, "editNew", Q_ARG(QVariant, QStringLiteral("reminder")), Q_ARG(QVariant, QVariant())));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityEditorInsertStatus"), true));
    QQuickItem *menu = scene.item(QStringLiteral("dutyCommunityEditorInsertStatus"), true);
    QVariantMap vulnerability;
    QStringList heads;
    const QVariantList groups = qmlList(menu->property("groups"));
    for (const QVariant &group : groups) {
        heads << group.toMap().value(QStringLiteral("head")).toString();
        const QVariantList items = group.toMap().value(QStringLiteral("items")).toList();
        for (const QVariant &item : items)
            if (item.toMap().value(QStringLiteral("key")).toString() == QLatin1String("vulnerability_up"))
                vulnerability = item.toMap();
    }
    QCOMPARE(heads, (QStringList{s("控制与移动"), s("伤害、治疗与体力"), s("持续伤害"), s("属性耐性")}));
    QCOMPARE(vulnerability.value(QStringLiteral("label")).toString(), s("受伤加重"));
    QVERIFY(vulnerability.value(QStringLiteral("sub")).toString().contains(s("易伤")));

    QQuickItem *area = scene.item(QStringLiteral("dutyCommunityEditorBody"), true);
    QVERIFY(area);
    area->setProperty("text", s("踩到会"));
    QVERIFY(!scene.item(QStringLiteral("dutyCommunityEditorPreview"), true));
    QVERIFY(QMetaObject::invokeMethod(menu, "picked", Q_ARG(QString, QStringLiteral("vulnerability_up")),
                                      Q_ARG(QVariant, QVariant(vulnerability))));
    QCOMPARE(area->property("text").toString(), s("踩到会受伤加重"));
    const QString icon = QStringLiteral("statuses/icon_215020.png");
    const auto preview = [&] {
        QQuickItem *text = scene.item(QStringLiteral("dutyCommunityEditorPreviewText"), true);
        return text ? text->property("text").toString() : QString();
    };
    QTRY_VERIFY(preview().contains(icon));
    area->setProperty("text", s("别吃易伤"));
    QTRY_VERIFY(preview().contains(icon));
    area->setProperty("text", s("没有状态"));
    QTRY_VERIFY(!scene.item(QStringLiteral("dutyCommunityEditorPreview"), true));

    QVERIFY(QMetaObject::invokeMethod(dialog, "editNew", Q_ARG(QVariant, QStringLiteral("macro")), Q_ARG(QVariant, QVariant())));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityEditorInsert"), true));
    QVERIFY(!scene.item(QStringLiteral("dutyCommunityEditorInsertStatus"), true));

    // A macro's command takes the empty line at the cursor, the first one too: looked for from index
    // -1, the line before the cursor was found after it ("//e p hello"; review 2026-12-14, #29).
    QQuickItem *bodyEdit = scene.item(QStringLiteral("dutyCommunityEditorBodyEdit"), true);
    area = scene.item(QStringLiteral("dutyCommunityEditorBody"), true);
    QVERIFY(bodyEdit && area);
    const auto insertAt = [&](const QString &text, int cursor) {
        area->setProperty("text", text);
        bodyEdit->setProperty("used", true);
        area->setProperty("cursorPosition", cursor);
        QMetaObject::invokeMethod(bodyEdit, "insert", Q_ARG(QVariant, QStringLiteral("/e")), Q_ARG(QVariant, true));
        return area->property("text").toString();
    };
    QCOMPARE(insertAt(QStringLiteral("\n/p hello"), 0), QStringLiteral("/e \n/p hello"));
    QCOMPARE(insertAt(QStringLiteral("/p hello\n\n/p bye"), 9), QStringLiteral("/p hello\n/e \n/p bye"));
    QCOMPARE(insertAt(QStringLiteral("/p hello"), 0), QStringLiteral("/p hello\n/e "));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunityLibraryTests::localPageAcceptsOnlyValidOffsets()
{
    mr::MockBackend backend;
    const auto list = [&](QJsonValue offset) {
        return mrtest::ask(backend, QStringLiteral("DutyCommunity"),
                           {{QStringLiteral("action"), QStringLiteral("list")}, {QStringLiteral("offset"), offset}}).payload;
    };
    const auto first = list(QJsonValue::Undefined);
    QCOMPARE(first.value(QStringLiteral("status")).toString(), QStringLiteral("ready"));
    QCOMPARE(list(QJsonValue::Null), first);
    QCOMPARE(list(0), first);
    const auto items = QStringLiteral("items");
    auto rows = first.value(items).toArray();
    QVERIFY(rows.size() > 1);
    rows.removeFirst();
    QCOMPARE(list(1).value(items), QJsonValue(rows));
    QCOMPARE(list(400).value(items), QJsonValue(QJsonArray()));
    const QJsonArray invalidOffsets{QStringLiteral("1"), true, 0.5, 2147483648LL, -1, 401};
    for (const auto &invalid : invalidOffsets)
        QCOMPARE(list(invalid).value(QStringLiteral("status")).toString(), QStringLiteral("invalid_offset"));
}

void DutyCommunityLibraryTests::changedLocalPageIsReadAgainFromTheStart()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY(dialog);
    const auto page = [](int item, int generation, QJsonValue next) {
        const QJsonObject row = QJsonObject::fromVariantMap(publicEntry(item, "macro", "/p Test", "", 0));
        return QJsonObject{{QStringLiteral("status"), QStringLiteral("ready")},
                           {QStringLiteral("items"), QJsonArray{row}}, {QStringLiteral("next"), next},
                           {QStringLiteral("generation"), generation}};
    };
    scene.backend.communityListPages = {page(1, 10, 1), page(2, 11, QJsonValue::Null),
                                        page(3, 11, 1), page(4, 11, QJsonValue::Null)};
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadLocal"));
    QTRY_COMPARE(rowIds(dialog->property("localRows")), (QStringList{mockId(3), mockId(4)}));
    QCOMPARE(scene.backend.requestedCommunityOffsets, (QList<int>{0, 1, 0, 1}));
}

MR_DESKTOP_TEST_SUITE(DutyCommunityLibrary)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    DutyCommunityLibraryTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DutyCommunityLibraryTests.moc"
