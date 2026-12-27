// 副本提醒与导随宏: the community dialog opened from 总览 on the shipping main window - its
// blank states, the ticked entries, the submission and the directory - and the text rules it
// shares with the publishing workflow. The editor and the examples that start it are
// DutyCommunityEditorTests.cpp, the shared library's list DutyCommunityLibraryTests.cpp.
//
// The scene is the statistics float's (StatisticsSceneFixture.h), opened on Main.qml.

#include "DesktopTestRunner.h"
#include "DutyCommunitySceneFixture.h"
#include "TestCollectorGuard.h"
#include "BundledFonts.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QJSEngine>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

namespace {
class DutyCommunityTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void dashboardOpensTheCommunityLibrary();
    void communityBlankStatesAreCentred();
    void communityLateRepliesKeepThePlayersPlace();
    void failedFavouriteReloadLeavesFocusOnTheRow();
    void favouriteReplyRespectsFocusMovedToSearch_data();
    void favouriteReplyRespectsFocusMovedToSearch();
    void communityAuthorizationIgnoresSupersededReplies();
    void withdrawalRequiresOnePublishingAccount();
    void communityDirectorySetsTheRangeAndGroupsTheList();
    void communityTextRulesMatchThePublisher();
public:
    Q_INVOKABLE void rememberUrl(const QUrl &url) { opened << url; }
    QList<QUrl> opened;
};
} // namespace

void DutyCommunityTests::initTestCase()
{
    QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence()));
    registerSceneQmlTypes();
}

void DutyCommunityTests::withdrawalRequiresOnePublishingAccount()
{
    Scene scene;
    auto *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVariantList rows = qmlList(dialog->property("localRows"));
    QVariantList published;
    QStringList ids;
    for (int i = 0; i < 2; ++i) {
        QVariantMap row = qmlMap(rows.at(i));
        row.insert(QStringLiteral("upstream"), QVariant());
        rows[i] = row;
        ids << qmlMap(row.value(QStringLiteral("content"))).value(QStringLiteral("id")).toString();
        auto item = publicEntry(i + 1, "reminder", "Withdraw", "", 4).value(QStringLiteral("content")).toMap();
        item.insert(QStringLiteral("id"), ids.last());
        item.insert(QStringLiteral("author"), QVariantMap{{QStringLiteral("id"), 150 + i},
            {QStringLiteral("login"), i == 0 ? QStringLiteral("one") : QStringLiteral("two")}});
        published << QVariantMap{{QStringLiteral("content"), item}};
    }
    dialog->setProperty("localRows", rows);
    dialog->setProperty("publicRows", published);
    QVERIFY(QMetaObject::invokeMethod(dialog, "withdrawRows", Q_ARG(QVariant, QVariant(ids))));
    auto *consent = scene.item(QStringLiteral("dutyCommunityConsent"), true);
    QVERIFY(consent && !consent->isEnabled());
    consent->setProperty("checked", true);
    auto *send = scene.item(QStringLiteral("dutyCommunitySubmitBrowser"), true);
    QVERIFY(send && !send->isEnabled());
    QVERIFY(visibleText(scene.item(QStringLiteral("dutyCommunitySubmission"), true),
        QStringLiteral("所选条目由不同的 GitHub 账号发布（@one、@two）。请返回列表，按发布账号分别撤回。")));
}

void DutyCommunityTests::dashboardOpensTheCommunityLibrary()
{
    Scene scene;
    scene.backend.holdCommunityBrowse = true;
    scene.backend.setCommunityLibraryFetched(true);
    QVERIFY2(scene.create(QStringLiteral("harendotes"), true, true), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.mainWindow()));
    QTRY_VERIFY(scene.item(QStringLiteral("dashboardDutyCommunity"), true));
    auto *dialog = scene.root->findChild<QObject *>(QStringLiteral("dutyCommunityDialog"));
    QVERIFY(dialog);
    // Local reminders feed the float even before any of the library panes are needed.
    QTRY_VERIFY(!rowIds(dialog->property("localRows")).isEmpty());
    QVERIFY(!dialog->findChild<QObject *>(QStringLiteral("dutyCommunityEntryListPane")));
    QVERIFY(scene.click(QStringLiteral("dashboardDutyCommunity")));
    QTRY_VERIFY(dialog->property("visible").toBool());
    QCOMPARE(dialog->property("tab").toString(), QStringLiteral("local"));
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("view"));

    // Leaving the tab drops an unsaved form; opening 共享库 starts a refresh once it may go online.
    QVERIFY(QMetaObject::invokeMethod(dialog, "editNew", Q_ARG(QVariant, QStringLiteral("macro")),
                                      Q_ARG(QVariant, QVariant())));
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("edit"));
    QTRY_COMPARE(scene.backend.pendingCommunityBrowse.size(), 1);
    QVERIFY(!dialog->property("online").toBool());
    dialog->setProperty("tab", QStringLiteral("public"));
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
    // The saved networking preference arrives after the tab switch. Only refresh can fill these rows.
    scene.backend.pendingCommunityBrowse.takeFirst()->succeed({
        {QStringLiteral("status"), QStringLiteral("not_refreshed")}, {QStringLiteral("online"), true},
        {QStringLiteral("cached"), false}, {QStringLiteral("entries"), QJsonArray()}});
    QTRY_VERIFY(!rowIds(dialog->property("publicRows")).isEmpty());
    QTRY_VERIFY(!dialog->property("refreshing").toBool());

    auto *entryList = scene.item(QStringLiteral("dutyCommunityEntryListPane"), true);
    QVERIFY(entryList);
    QTRY_VERIFY(!dialog->property("currentId").toString().isEmpty());
    const QString currentId = dialog->property("currentId").toString();
    const auto normalSize = scene.mainWindow()->size();
    QTRY_COMPARE(entryList->width(), 384.0);
    scene.mainWindow()->resize(1920, 1080);
    QTRY_COMPARE(dialog->property("width").toReal(), 1560.0);
    QTRY_COMPARE(dialog->property("height").toReal(), 960.0);
    QTRY_COMPARE(entryList->width(), 474.0);
    QCOMPARE(dialog->property("tab").toString(), QStringLiteral("public"));
    scene.mainWindow()->resize(normalSize);
    QTRY_COMPARE(entryList->width(), 384.0);
    QCOMPARE(dialog->property("currentId").toString(), currentId);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

namespace {
/// A public macro of \a duty with \a stage as its BOSS / 阶段, for the directory test.
QVariantMap macroAt(int number, int duty, const char *stage, const char *region = "ALL")
{
    QVariantMap row = publicEntry(number, "macro", QByteArray("/p ") + QByteArray::number(number), "", duty);
    QVariantMap content = row.value(QStringLiteral("content")).toMap();
    content.insert(QStringLiteral("boss"), QString::fromUtf8(stage));
    content.insert(QStringLiteral("region"), QString::fromLatin1(region));
    row.insert(QStringLiteral("content"), content);
    return row;
}

/// What the list draws, as "kind label-or-id".
QStringList drawnEntries(QObject *dialog)
{
    QStringList out;
    const QVariantList entries = qmlList(dialog->property("listEntries"));
    for (const QVariant &value : entries) {
        const QVariantMap line = value.toMap();
        const QString kind = line.value(QStringLiteral("kind")).toString();
        out << kind + QLatin1Char(' ') + (kind == QLatin1String("head")
            ? line.value(QStringLiteral("label")).toString() + QLatin1Char(' ') + line.value(QStringLiteral("count")).toString()
            : line.value(QStringLiteral("row")).toMap().value(QStringLiteral("content")).toMap()
                  .value(QStringLiteral("id")).toString().right(3));
    }
    return out;
}

} // namespace

// 还没有提醒或宏 and 共享库还没有内容 sat at the left edge of their column: the
// blank state was only as wide as its widest line, so the column could not
// stretch it (owner's screenshots, 2026-11-22). The test measures where each
// line is drawn, not where its box is.
void DutyCommunityTests::communityBlankStatesAreCentred()
{
    Scene scene;
    QObject *dialog = openEmptyCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));

    // How far the drawn line sits from the middle of its column; huge when it is not shown.
    const auto offCentre = [&](const QString &column, const QString &line) -> qreal {
        constexpr qreal missing = 1e6;
        QQuickItem *frame = scene.item(column, true);
        QQuickItem *text = visibleText(frame, line);
        if (!text) return missing;
        const qreal drawn = text->property("contentWidth").toReal();
        const auto align = Qt::Alignment::fromInt(text->property("effectiveHorizontalAlignment").toInt());
        qreal left = 0;
        if (align.testFlag(Qt::AlignHCenter))
            left = (text->width() - drawn) / 2;
        else if (align.testFlag(Qt::AlignRight))
            left = text->width() - drawn;
        return qAbs(text->mapToItem(frame, QPointF(left + (drawn / 2), 0)).x() - (frame->width() / 2));
    };
    const auto onboarding = QStringLiteral("dutyCommunityOnboarding");
    const auto onboardingHeading = QString::fromUtf8("还没有提醒或宏");
    const auto onboardingBody = QString::fromUtf8("把进本要说的话、要注意的机制存在这里，进了副本一键复制。");
    QTRY_VERIFY2(offCentre(onboarding, onboardingHeading) < 1.5,
                 qPrintable(QString::number(offCentre(onboarding, onboardingHeading))));
    QVERIFY2(offCentre(onboarding, onboardingBody) < 1.5, qPrintable(QString::number(offCentre(onboarding, onboardingBody))));

    // A short sentence under a longer heading: the case in the second screenshot.
    dialog->setProperty("tab", QStringLiteral("public"));
    const auto blank = QStringLiteral("dutyCommunityPublicBlank");
    QTRY_VERIFY(scene.item(blank, true));
    QTRY_VERIFY(!dialog->property("refreshing").toBool());
    dialog->setProperty("online", true);
    dialog->setProperty("libraryStatus", QStringLiteral("not_deployed"));
    const auto heading = QString::fromUtf8("共享库还没有内容");
    const auto body = QString::fromUtf8("共享库尚未部署。");
    QTRY_VERIFY2(offCentre(blank, body) < 1.5, qPrintable(QString::number(offCentre(blank, body))));
    QVERIFY2(offCentre(blank, heading) < 1.5, qPrintable(QString::number(offCentre(blank, heading))));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunityTests::failedFavouriteReloadLeavesFocusOnTheRow()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVERIFY(activateMainWindow(scene));
    scene.backend.heldCommunityAction = QStringLiteral("list");
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityRowStarButton"), true));
    auto *star = scene.item(QStringLiteral("dutyCommunityRowStarButton"), true);
    star->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(scene.mainWindow(), Qt::Key_Space);
    QTRY_VERIFY(scene.backend.heldCommunityReply);
    QVERIFY(dialog->property("favoriteBusy").toBool());
    auto *row = scene.item(QStringLiteral("dutyCommunityRow"), true);
    QVERIFY(row);
    row->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(row->hasActiveFocus());
    scene.backend.heldCommunityReply->fail("ERR_DB_BUSY", "busy");
    QTRY_VERIFY(!dialog->property("favoriteBusy").toBool());
    QTest::qWait(80);
    QVERIFY(row->hasActiveFocus());
}

void DutyCommunityTests::favouriteReplyRespectsFocusMovedToSearch_data()
{
    QTest::addColumn<QString>("reply");
    QTest::addColumn<bool>("typedBeforeReply");
    QTest::newRow("conflict") << QStringLiteral("local_conflict") << false;
    QTest::newRow("saved") << QStringLiteral("saved") << false;
    QTest::newRow("search-in-progress") << QStringLiteral("saved") << true;
}

void DutyCommunityTests::favouriteReplyRespectsFocusMovedToSearch()
{
    QFETCH(QString, reply);
    QFETCH(bool, typedBeforeReply);
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVERIFY(activateMainWindow(scene));
    scene.backend.heldCommunityAction = QStringLiteral("save");
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityRowStarButton"), true));
    auto *star = scene.item(QStringLiteral("dutyCommunityRowStarButton"), true);
    star->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(star->hasActiveFocus());
    QTest::keyClick(scene.mainWindow(), Qt::Key_Space);
    QTRY_VERIFY(scene.backend.heldCommunityReply);
    auto *search = scene.item(QStringLiteral("dutyCommunitySearch"), true);
    QVERIFY(search);
    QTest::keyClick(scene.mainWindow(), Qt::Key_F, Qt::ControlModifier);
    QTRY_VERIFY(search->hasActiveFocus());
    if (typedBeforeReply) QTest::keyClick(scene.mainWindow(), Qt::Key_B);
    scene.backend.heldCommunityReply->succeed({{QStringLiteral("status"), reply}});
    QTRY_VERIFY(!dialog->property("favoriteBusy").toBool());
    QTest::qWait(80); // allow the deferred restore after the list has been rebuilt
    QVERIFY(search->hasActiveFocus());
    QTest::keyClick(scene.mainWindow(), Qt::Key_A);
    QCOMPARE(search->property("text").toString(), typedBeforeReply ? QStringLiteral("ba") : QStringLiteral("a"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// Answers that arrive after the player moved on leave the new place alone: 投稿进度's answer for
// a number the field no longer shows is dropped, and a save answered after a new form was opened
// does not close that form (audit 2026-11-26 R2-3, R2-5).
void DutyCommunityTests::communityLateRepliesKeepThePlayersPlace()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QObject *service = dialog->property("service").value<QObject *>();
    QVERIFY(service);
    dialog->setProperty("issueText", QStringLiteral("128"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "checkIssue"));
    const int asked = dialog->property("serial").toInt();
    // The player types another number, as onTextEdited does, before #128 is answered.
    dialog->setProperty("issueText", QStringLiteral("129"));
    dialog->setProperty("issueState", QString());
    const QVariantMap published{{QStringLiteral("status"), QStringLiteral("published")}};
    QVERIFY(QMetaObject::invokeMethod(service, "answered", Q_ARG(int, asked), Q_ARG(QVariantMap, published),
                                      Q_ARG(QString, QString())));
    QCOMPARE(dialog->property("issueState").toString(), QString());

    // Entry A saved, then 新建宏 before the save is answered: the new form stays open.
    const QVariantMap row = qmlList(dialog->property("localRows")).constFirst().toMap();
    const int revision = row.value(QStringLiteral("revision")).toInt();
    const auto firstRevision = [&] {
        return qmlList(dialog->property("localRows")).constFirst().toMap().value(QStringLiteral("revision")).toInt();
    };
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, row)));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityEditorSave"), true));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "editNew", Q_ARG(QVariant, QStringLiteral("macro")),
                                      Q_ARG(QVariant, QVariant())));
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("edit"));
    QTRY_COMPARE(firstRevision(), revision + 1);
    QTest::qWait(50);
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("edit"));
    QCOMPARE(scene.item(QStringLiteral("dutyCommunityEditorHeading"), true)->property("text").toString(),
             QString::fromUtf8("新建宏"));

    // The save answered before 新建提醒 opened, the list after it (audit 2026-11-26 RE-9): the
    // saved entry is not revealed over the new form.
    dialog->setProperty("mode", QStringLiteral("view"));
    dialog->setProperty("revealId", qmlMap(row.value(QStringLiteral("content"))).value(QStringLiteral("id")));
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadLocal"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "editNew", Q_ARG(QVariant, QStringLiteral("reminder")),
                                      Q_ARG(QVariant, QVariant())));
    QTRY_COMPARE(dialog->property("revealId").toString(), QString());
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("edit"));
    QCOMPARE(scene.item(QStringLiteral("dutyCommunityEditorHeading"), true)->property("text").toString(),
             QString::fromUtf8("新建提醒"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunityTests::communityAuthorizationIgnoresSupersededReplies()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    auto *auth = dialog->property("authorization").value<QObject *>();
    QVERIFY(submission && auth);
    QObject *service = dialog->property("service").value<QObject *>();
    QVERIFY(service);
    dialog->setProperty("mode", QStringLiteral("submit"));
    QTRY_VERIFY(submission->property("visible").toBool());
    const auto ticket = [&] { return dialog->property("serial").toInt(); };
    const auto request = [&](const QString &action) {
        return QMetaObject::invokeMethod(auth, "auth", Q_ARG(QVariant, action));
    };
    const auto reply = [&](int id, const QString &status, QVariantMap result = {}) {
        result.insert(QStringLiteral("status"), status);
        return QMetaObject::invokeMethod(service, "answered", Q_ARG(int, id), Q_ARG(QVariantMap, result),
                                         Q_ARG(QString, QString()));
    };
    const QVariantMap obsoleteAccount{{QStringLiteral("account"), QVariantMap{
        {QStringLiteral("login"), QStringLiteral("obsolete")}, {QStringLiteral("id"), 42}}}};
    const QVariantMap newGrant{{QStringLiteral("user_code"), QStringLiteral("USER-2")}, {QStringLiteral("interval"), 5}};

    QVERIFY(request(QStringLiteral("sign_in")));
    const int firstSignIn = ticket();
    QVERIFY(submission->property("authorizing").toBool());
    QVERIFY(QMetaObject::invokeMethod(auth, "cancelAuth", Q_ARG(QVariant, true)));
    const int firstCancel = ticket();
    const auto beforeLateReply = dialog->property("note");
    QVERIFY(reply(firstSignIn, QStringLiteral("signed_in"), obsoleteAccount));
    QVERIFY(qmlMap(submission->property("account")).isEmpty());
    QCOMPARE(dialog->property("note"), beforeLateReply);

    QVERIFY(request(QStringLiteral("sign_in")));
    QVERIFY(reply(ticket(), QStringLiteral("authorizing"), newGrant));
    QCOMPARE(submission->property("code").toString(), QStringLiteral("USER-2"));
    const auto authorizingNote = dialog->property("note");
    QVERIFY(reply(firstCancel, QStringLiteral("cancelled")));
    QCOMPARE(dialog->property("note"), authorizingNote);
    QCOMPARE(submission->property("code").toString(), QStringLiteral("USER-2"));

    QVERIFY(request(QStringLiteral("poll")));
    QVERIFY(reply(ticket(), QStringLiteral("temporarily_unavailable")));
    QVERIFY(submission->property("authorizing").toBool());
    QCOMPARE(submission->property("code").toString(), QStringLiteral("USER-2"));

    QVERIFY(request(QStringLiteral("poll")));
    const int poll = ticket();
    QVERIFY(request(QStringLiteral("sign_out")));
    const int signOut = ticket();
    QVERIFY(reply(poll, QStringLiteral("signed_in"), obsoleteAccount));
    QVERIFY(reply(signOut, QStringLiteral("signed_out")));
    QVERIFY(qmlMap(submission->property("account")).isEmpty());
    QVERIFY(submission->property("code").toString().isEmpty());

    QVERIFY(request(QStringLiteral("sign_in")));
    const int hiddenSignIn = ticket();
    dialog->setProperty("mode", QStringLiteral("view"));
    QVERIFY(!submission->property("authorizing").toBool());
    QCOMPARE(ticket(), hiddenSignIn + 1);
    QVERIFY(reply(hiddenSignIn, QStringLiteral("authorizing"), newGrant));
    QVERIFY(submission->property("code").toString().isEmpty());
    QCOMPARE(ticket(), hiddenSignIn + 1);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// 条目很多时 (Design artifact): the directory on the left sets the range and its numbers follow
// the filters; inside a duty the list is grouped by what BOSS / 阶段 means, however it was
// spelt; the public library opens on the player's server and says what that hides; copying a
// local entry puts it under 最近用过; the order chosen is remembered.
void DutyCommunityTests::communityDirectorySetsTheRangeAndGroupsTheList()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const auto call = [&](const char *method, const QVariant &argument) {
        return QMetaObject::invokeMethod(dialog, method, Q_ARG(QVariant, argument));
    };
    const auto drawn = [&] { return drawnEntries(dialog); };
    dialog->setProperty("tab", QStringLiteral("public"));
    dialog->setProperty("publicRows", QVariantList{
        macroAt(301, 4, "BOSS 2"), macroAt(302, 4, "\xE8\x80\x81\xE4\xBA\x8C"), macroAt(303, 4, ""), macroAt(304, 0, ""),
        macroAt(305, 4, "\xE6\xBD\xAE\xE6\xB1\x90\xE6\xB3\xA2"), macroAt(306, 4, "\xE5\xBC\x80\xE5\x9C\xBA", "GLOBAL")});
    QVERIFY(QMetaObject::invokeMethod(dialog, "showEveryPlace"));

    // 全部 folds each duty's entries under its heading, shut until opened, with 通用 open last
    // (owner, 2026-12-06); the directory counts each duty.
    QTRY_COMPARE(drawn().size(), 3);
    QVERIFY(drawn().constFirst().endsWith(QStringLiteral(" 5")) && drawn().at(1) == s("head 通用 1"));
    const QVariantMap counts = dialog->property("scopeCounts").toMap().value(QStringLiteral("duty")).toMap();
    QCOMPARE(counts.value(QStringLiteral("4")).toInt(), 5);
    QCOMPARE(counts.value(QStringLiteral("0")).toInt(), 1);
    QVERIFY(scene.item(QStringLiteral("dutyCommunityRail"), true));

    // Inside the duty: 开场, then BOSS 2 with both spellings, the spelling nobody knows as
    // written, 未标阶段 last.
    QVERIFY(call("pickScope", QStringLiteral("d:4")));
    QTRY_COMPARE(drawn(), (QStringList{s("head 开场 1"), s("row 306"), s("head BOSS 2 2"), s("row 301"), s("row 302"),
                                       s("head 潮汐波 1"), s("row 305"), s("head 未标阶段 1"), s("row 303")}));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityGroupHead"), true));
    QVERIFY(call("toggleListGroup", QStringLiteral("d:4/p:b2")));
    QTRY_COMPARE(drawn().size(), 7);
    // 全选 still takes the folded group's rows.
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySelectAll")));
    QTRY_COMPARE(qmlList(dialog->property("checkedIds")).size(), 5);
    for (const int shown : {4, 9}) {
        QVERIFY(QMetaObject::invokeMethod(dialog, "foldAll"));
        QTRY_COMPARE(drawn().size(), shown);
    }

    // A region filter hides the other server's entry and the list says so.
    QVERIFY(QMetaObject::invokeMethod(dialog, "setFilter", Q_ARG(QVariant, QStringLiteral("region")),
                                      Q_ARG(QVariant, QVariant(QVariantList{QStringLiteral("CN")}))));
    QTRY_COMPARE(dialog->property("hiddenByPlace").toInt(), 1);
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityShowEveryPlace"), true));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityShowEveryPlace")));
    QTRY_COMPARE(dialog->property("hiddenByPlace").toInt(), 0);

    // A search marks its hit in the title and the directory's numbers become hit counts.
    dialog->setProperty("query", QStringLiteral("Entry 301"));
    QTRY_COMPARE(dialog->property("scopeCounts").toMap().value(QStringLiteral("all")).toInt(), 1);
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityRowTitle"), true));
    QVERIFY(scene.item(QStringLiteral("dutyCommunityRowTitle"), true)->property("text").toString().contains(QStringLiteral("<b>Entry 301</b>")));
    dialog->setProperty("query", QString());

    // 清除筛选 drops the search and 类型 but leaves the public library's 区服 where the player
    // put it (owner, 2026-11-25); with nothing else set the button has nothing to do.
    QVERIFY(QMetaObject::invokeMethod(dialog, "setFilter", Q_ARG(QVariant, QStringLiteral("region")),
                                      Q_ARG(QVariant, QVariant(QVariantList{QStringLiteral("CN")}))));
    QVERIFY(!dialog->property("resettable").toBool());
    QTRY_VERIFY(!scene.item(QStringLiteral("dutyCommunityResetFilters"), true));
    dialog->setProperty("query", QStringLiteral("Entry"));
    QVERIFY(dialog->property("resettable").toBool());
    QVERIFY(QMetaObject::invokeMethod(dialog, "resetFilters"));
    QCOMPARE(dialog->property("query").toString(), QString());
    QCOMPARE(dialog->property("hiddenByPlace").toInt(), 1);

    // The order and the 区服 choice are preferences: both are still there after the saved view
    // is read again.
    QVERIFY(call("setSort", QStringLiteral("title")));
    dialog->setProperty("sortPublic", QStringLiteral("updated"));
    dialog->setProperty("publicPreset", true);
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadView"));
    QCOMPARE(dialog->property("sortPublic").toString(), QStringLiteral("title"));
    QCOMPARE(dialog->property("hiddenByPlace").toInt(), 1);
    QVERIFY(call("setSort", QStringLiteral("updated")));
    QVERIFY(QMetaObject::invokeMethod(dialog, "showEveryPlace"));

    // Folding a group leaves a long list where it was instead of back at the top.
    QVariantList many{macroAt(400, 4, "BOSS 1")};
    for (int number = 401; number <= 440; ++number)
        many << macroAt(number, 4, "");
    dialog->setProperty("publicRows", many);
    QTRY_COMPARE(drawn().size(), 43);
    auto *rows = scene.item(QStringLiteral("dutyCommunityRows"), true);
    QVERIFY(rows);
    const qreal top = rows->property("originY").toReal();
    rows->setProperty("contentY", top + 400);
    QVERIFY(call("toggleListGroup", QStringLiteral("d:4/p:b1")));
    QTRY_COMPARE(drawn().size(), 42);
    QTRY_VERIFY(rows->property("contentY").toReal() > rows->property("originY").toReal() + 200);

    // 最近用过 holds what was copied, on the local tab only.
    dialog->setProperty("tab", QStringLiteral("local"));
    const QString local = rowIds(dialog->property("localRows")).constFirst();
    QVERIFY(call("pickScope", QStringLiteral("recent")));
    QTRY_COMPARE(qmlList(dialog->property("listRows")).size(), 0);
    QTRY_VERIFY(visibleText(scene.mainWindow()->contentItem(), s("复制过的内容会出现在这里。")));
    QVERIFY(call("markUsed", local));
    QTRY_COMPARE(rowIds(dialog->property("scopeRows")), QStringList{local});
    dialog->setProperty("recent", QVariantMap());
    QVERIFY(QMetaObject::invokeMethod(dialog, "saveView"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// The app and the publishing workflow must call the same text the same, or the app would hold
// back what the workflow publishes. Both run tests/Fixtures/shared-calibration/
// community-text-vectors.json (the publisher in test_community_publish.py), here through the
// QML engine's own JavaScript, so the engine's string functions are what is tested.
void DutyCommunityTests::communityTextRulesMatchThePublisher()
{
    QFile script(QStringLiteral(MR_DESKTOP_QML_DIR "/dialogs/DutyCommunityMatch.js"));
    QVERIFY(script.open(QIODevice::ReadOnly));
    QString source = QString::fromUtf8(script.readAll());
    source.replace(QStringLiteral(".pragma library"), QString());
    QJSEngine engine;
    const QJSValue loaded = engine.evaluate(source);
    QVERIFY2(!loaded.isError(), qPrintable(loaded.toString()));
    QFile file(QStringLiteral(MR_SOURCE_DIR "/tests/Fixtures/shared-calibration/community-text-vectors.json"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject vectors = QJsonDocument::fromJson(file.readAll()).object();
    const auto call = [&](const char *name, const QJSValueList &args) {
        const QJSValue result = engine.globalObject().property(QString::fromLatin1(name)).call(args);
        return result;
    };
    const QJsonArray exactPairs = vectors.value(QStringLiteral("exact_text")).toArray();
    for (const auto &pair : exactPairs) {
        const QJsonArray item = pair.toArray();
        QCOMPARE(call("exactText", {item.at(0).toString()}).toString(), item.at(1).toString());
    }
    const QJsonArray loosePairs = vectors.value(QStringLiteral("loose_text")).toArray();
    for (const auto &pair : loosePairs) {
        const QJsonArray item = pair.toArray();
        QCOMPARE(call("looseText", {item.at(0).toString()}).toString(), item.at(1).toString());
    }
    const QJsonArray similarities = vectors.value(QStringLiteral("similarity")).toArray();
    for (const auto &triple : similarities) {
        const QJsonArray item = triple.toArray();
        const QJSValue first = call("looseText", {item.at(0).toString()});
        const QJSValue second = call("looseText", {item.at(1).toString()});
        const double value = call("similarity", {first, second}).toNumber();
        QVERIFY2(qAbs(value - item.at(2).toDouble()) < 1e-6,
                 qPrintable(QStringLiteral("%1 / %2: %3").arg(item.at(0).toString(), item.at(1).toString())
                                .arg(value)));
    }
    // What a submission leaves out as a repeat (audit 2026-11-26 R2-10) and what a text field may
    // hold (R1-4): the publisher and the Collector run the same cases.
    const QJsonArray repeats = vectors.value(QStringLiteral("repeats")).toArray();
    QVERIFY(!repeats.isEmpty());
    for (const auto &value : repeats) {
        const QJsonObject testCase = value.toObject();
        QVariantMap library;
        const QJsonArray libraryEntries = testCase.value(QStringLiteral("library")).toArray();
        for (const auto &entry : libraryEntries)
            library.insert(entry.toObject().value(QStringLiteral("id")).toString(), entry.toObject().toVariantMap());
        const QJSValue drafts = engine.toScriptValue(testCase.value(QStringLiteral("drafts")).toArray().toVariantList());
        const QVariantMap found = call("repeats", {drafts, engine.toScriptValue(library)}).toVariant().toMap();
        QVariantMap twins;
        for (auto twin = found.cbegin(); twin != found.cend(); ++twin)
            twins.insert(twin.key(), twin.value().toMap().value(QStringLiteral("id")));
        const QString name = testCase.value(QStringLiteral("name")).toString();
        QVERIFY2(twins == testCase.value(QStringLiteral("expected")).toObject().toVariantMap(), qPrintable(name));
    }
    const QJsonArray fields = vectors.value(QStringLiteral("field_text")).toArray();
    QVERIFY(!fields.isEmpty());
    for (const auto &value : fields) {
        const QJsonArray item = value.toArray();
        const bool accepted = call("validText", {item.at(0).toString(), item.at(1).toBool()}).toBool();
        QVERIFY2(accepted == item.at(2).toBool(),
                 qPrintable(item.at(0).toString() + (item.at(1).toBool() ? QStringLiteral(" (multi-line)")
                                                                          : QStringLiteral(" (single line)"))));
    }
    // A reminder's stored title, derived from its body as the Collector derives it
    // (CommunityContent.ReminderTitle): code points, never half an emoji (audit 2026-12-06, R2a-1).
    QFile scope(QStringLiteral(MR_DESKTOP_QML_DIR "/dialogs/DutyCommunityScope.js"));
    QVERIFY(scope.open(QIODevice::ReadOnly));
    const QString scopeSource = QString::fromUtf8(scope.readAll()).replace(QStringLiteral(".pragma library"), QString())
        .replace(QStringLiteral(".import \"DutyCommunityMatch.js\" as Match"), QStringLiteral("var Match = this;"));
    const QJSValue scoped = engine.evaluate(scopeSource);
    QVERIFY2(!scoped.isError(), qPrintable(scoped.toString()));
    const QJsonArray titles = vectors.value(QStringLiteral("reminder_title")).toArray();
    QVERIFY(!titles.isEmpty());
    for (const auto &value : titles)
        QCOMPARE(call("reminderTitle", {value.toArray().at(0).toString()}).toString(), value.toArray().at(1).toString());
}

MR_DESKTOP_TEST_SUITE(DutyCommunity)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    DutyCommunityTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DutyCommunityTests.moc"
