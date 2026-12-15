// Submission through the shipping duty-community dialog opened from the dashboard.
#include "DesktopTestRunner.h"
#include "DutyCommunitySceneFixture.h"
#include "TestCollectorGuard.h"
#include "BundledFonts.h"

#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFont>
#include <QJsonArray>
#include <QQuickStyle>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <QUrlQuery>

namespace {
class DutyCommunitySubmissionTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void communityDetailActionsTakeTheTickedEntries();
    void communityDeleteNamesTheOpenEntryOnly();
    void communitySubmissionLeavesOutWhatIsAlreadyPublic();
    void communityBrowserSubmissionWaitsForThePaste();
    void communitySubmissionUsesAdoptedOrConfirmedRevision();
    void communitySubmissionComparesAgainstTheWholeBatch();
    void communitySubmissionRestoresRejectedRevisionText();
    void communitySubmissionWaitsForCurrentPublicSnapshot();
    void communitySubmissionIgnoresLatePreparation();
    void communitySubmissionShowsEverythingItPublishes();
    void communityLinksAndSourceUpdatesReadPlainly();
    void communityRefusedSaveIsOfferedBack();
    void communityAuthorWithdrawsPublishedEntries();
    void aMacroCountsItsLinesAsTheCollectorDoes();
public:
    Q_INVOKABLE void rememberUrl(const QUrl &url) { opened << url; }
    QList<QUrl> opened;
};

QVariantMap asPublished(QVariantMap content, int issue, int revision = 1)
{
    content.insert(QStringLiteral("author"), QVariantMap{{QStringLiteral("login"), QStringLiteral("player")},
                                                         {QStringLiteral("id"), 75}});
    content.insert(QStringLiteral("status"), QStringLiteral("community"));
    content.insert(QStringLiteral("license"), QStringLiteral("CC-BY-4.0"));
    content.insert(QStringLiteral("revision"), revision);
    content.insert(QStringLiteral("issue"), issue);
    content.insert(QStringLiteral("updated_at"), QStringLiteral("2026-11-23T10:00:00Z"));
    return {{QStringLiteral("content"), content}};
}
} // namespace

void DutyCommunitySubmissionTests::initTestCase()
{
    QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence()));
    registerSceneQmlTypes();
}

// 「我勾选 2 个点投稿只给了一个」(owner, 2026-11-23): with two entries ticked, the 投稿 under the
// open entry sent that entry alone. While entries are ticked, 导出 and 投稿 there take the
// ticked entries and say how many; with none ticked they take the open entry.
void DutyCommunitySubmissionTests::communityDetailActionsTakeTheTickedEntries()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    const auto ids = [](const QVariant &value) { return rowIds(value); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const QStringList shown = ids(dialog->property("filtered"));
    QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QVERIFY(submission);
    const auto submitButton = [&] { return scene.item(QStringLiteral("dutyCommunitySubmit"), true); };
    const auto exportButton = [&] { return scene.item(QStringLiteral("dutyCommunityExport"), true); };

    // Nothing ticked: the open entry alone.
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, shown.at(0))));
    QTRY_VERIFY(submitButton());
    QCOMPARE(submitButton()->property("text").toString(), s("投稿"));
    QCOMPARE(exportButton()->property("text").toString(), s("导出"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmit")));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    QCOMPARE(ids(submission->property("selected")), QStringList{shown.at(0)});
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmissionCancel")));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("view"));

    // Two others ticked while the first is open: both of them, and only them.
    QVERIFY(QMetaObject::invokeMethod(dialog, "toggleChecked", Q_ARG(QVariant, shown.at(1))));
    QVERIFY(QMetaObject::invokeMethod(dialog, "toggleChecked", Q_ARG(QVariant, shown.at(2))));
    QCOMPARE(dialog->property("currentId").toString(), shown.at(0));
    QTRY_COMPARE(submitButton()->property("text").toString(), s("投稿 2 项"));
    QCOMPARE(exportButton()->property("text").toString(), s("导出 2 项"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmit")));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    QCOMPARE(ids(submission->property("selected")), (QStringList{shown.at(1), shown.at(2)}));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunitySubmitBrowser"), true));
    QCOMPARE(scene.item(QStringLiteral("dutyCommunitySubmitBrowser"), true)->property("text").toString(),
             s("点此复制（2 项）并粘贴到 GitHub 当中"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// 删除 takes only the open entry, beside 导出 N 项 and 投稿 N 项 that take the ticked ones: while
// entries are ticked it is not offered and says why, its question names the entry, and 确定删除
// goes once - the question stays, turning, until the list is read again, so a second press of a
// double click lands on nothing, not on the 投稿 that takes its place (review 2026-12-14, #12).
void DutyCommunitySubmissionTests::communityDeleteNamesTheOpenEntryOnly()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const QStringList shown = rowIds(dialog->property("filtered"));
    QVERIFY(shown.size() >= 2);
    const auto deleteButton = [&] { return scene.item(QStringLiteral("dutyCommunityDelete"), true); };
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, shown.at(0))));
    QTRY_VERIFY(deleteButton() && deleteButton()->isEnabled());

    // Another entry ticked: 导出 / 投稿 take it, 删除 would not, so it waits.
    QVERIFY(QMetaObject::invokeMethod(dialog, "toggleChecked", Q_ARG(QVariant, shown.at(1))));
    QTRY_COMPARE(scene.item(QStringLiteral("dutyCommunitySubmit"), true)->property("text").toString(), s("投稿 1 项"));
    QTRY_VERIFY(!deleteButton()->isEnabled());
    QCOMPARE(deleteButton()->property("tip").toString(), s("取消勾选后可删除当前条目"));
    QTest::mouseMove(scene.mainWindow(), deleteButton()->mapToScene(deleteButton()->boundingRect().center()).toPoint());
    QTRY_VERIFY(deleteButton()->property("hovered").toBool()); // so its tip can show
    QVERIFY(QMetaObject::invokeMethod(dialog, "toggleChecked", Q_ARG(QVariant, shown.at(1))));
    QTRY_VERIFY(deleteButton()->isEnabled());
    QCOMPARE(deleteButton()->property("tip").toString(), QString());

    // The question names the entry the detail shows.
    const QString title = scene.item(QStringLiteral("dutyCommunityDetailTitle"), true)->property("text").toString();
    QVERIFY(!title.isEmpty());
    QVERIFY(scene.click(QStringLiteral("dutyCommunityDelete")));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityDeletePrompt"), true));
    QCOMPARE(scene.item(QStringLiteral("dutyCommunityDeletePrompt"), true)->property("text").toString(),
             s("删除「%1」后不能恢复，确定删除？").arg(title));

    scene.backend.setReplyDelay(300, QStringLiteral("DutyCommunity"));
    const int before = dialog->property("serial").toInt();
    QQuickItem *confirm = scene.item(QStringLiteral("dutyCommunityConfirmDelete"), true);
    QVERIFY(confirm);
    const QPoint pressed = confirm->mapToScene(confirm->boundingRect().center()).toPoint();
    QTest::mouseClick(scene.mainWindow(), Qt::LeftButton, Qt::NoModifier, pressed);
    QVERIFY(dialog->property("deleting").toBool());
    QVERIFY(dialog->property("confirmingDelete").toBool());
    QVERIFY(confirm->isVisible() && !confirm->isEnabled() && confirm->property("busy").toBool());
    QTest::mouseClick(scene.mainWindow(), Qt::LeftButton, Qt::NoModifier, pressed);
    QCOMPARE(dialog->property("serial").toInt(), before + 1);
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
    QTRY_VERIFY(!rowIds(dialog->property("localRows")).contains(shown.at(0)));
    QTRY_VERIFY(!dialog->property("deleting").toBool());
    QVERIFY(!dialog->property("confirmingDelete").toBool());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// 「如果宏的内容一致……告诉提交者」(owner, 2026-11-23): what the public library already holds is
// left out before anything is sent, said why, and a link to it points at the public entry. The
// licence reads as what others may do, not as a code.
void DutyCommunitySubmissionTests::communitySubmissionLeavesOutWhatIsAlreadyPublic()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVariantList local = qmlList(dialog->property("localRows"));
    const auto contentOf = [&](int index) { return local.at(index).toMap().value(QStringLiteral("content")).toMap(); };
    const auto idOf = [&](int index) { return contentOf(index).value(QStringLiteral("id")).toString(); };
    // Row 1 (a reminder) links row 2 (a macro); row 4 is a macro that is itself published.
    QVariantMap reminder = local.at(1).toMap();
    QVariantMap reminderContent = contentOf(1);
    reminderContent.insert(QStringLiteral("links"), QVariantList{idOf(2)});
    reminder.insert(QStringLiteral("content"), reminderContent);
    local.replace(1, reminder);
    dialog->setProperty("localRows", local);

    QVariantMap sameText = publicEntry(900, "macro", "", "", 0);
    QVariantMap sameTextContent = sameText.value(QStringLiteral("content")).toMap();
    sameTextContent.insert(QStringLiteral("body"), contentOf(2).value(QStringLiteral("body")).toString() + QStringLiteral("  \n"));
    sameText.insert(QStringLiteral("content"), sameTextContent);
    dialog->setProperty("publicRows", QVariantList{sameText, asPublished(contentOf(4), 901)});

    const QVariant chosen = QStringList{idOf(1), idOf(4)};
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, chosen)));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QVERIFY(submission);
    QCOMPARE(rowIds(submission->property("selected")), (QStringList{idOf(1), idOf(4), idOf(2)}));
    QCOMPARE(rowIds(submission->property("submittable")), QStringList{idOf(1)});
    const QVariantMap twins = qmlMap(submission->property("twins"));
    QCOMPARE(twins.value(idOf(2)).toMap().value(QStringLiteral("kind")).toString(), QStringLiteral("same_text"));
    QCOMPARE(twins.value(idOf(4)).toMap().value(QStringLiteral("kind")).toString(), QStringLiteral("unchanged"));
    const auto drafts = qmlMap(submission->property("plan")).value(QStringLiteral("items")).toList();
    QCOMPARE(drafts.size(), 1);
    QCOMPARE(drafts.at(0).toMap().value(QStringLiteral("links")).toStringList(),
             QStringList{sameTextContent.value(QStringLiteral("id")).toString()});
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunitySubmitBrowser"), true));
    QCOMPARE(scene.item(QStringLiteral("dutyCommunitySubmitBrowser"), true)->property("text").toString(),
             s("点此复制（1 项）并粘贴到 GitHub 当中"));
    QVERIFY(visibleText(scene.item(QStringLiteral("dutyCommunitySubmission"), true),
                        s("共享库已有相同内容「Entry 900」（first-author），不再投稿")));

    // The licence names what others may do; the code it sends stays the same.
    QQuickItem *license = scene.item(QStringLiteral("dutyCommunityLicense"), true);
    QVERIFY(license);
    QCOMPARE(license->property("displayText").toString(), s("注明作者即可转载、改编（CC BY 4.0）"));
    QCOMPARE(license->property("currentValue").toString(), QStringLiteral("CC-BY-4.0"));

    // Only repeats chosen: nothing to send.
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmissionCancel")));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QStringList{idOf(4)})));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    scene.item(QStringLiteral("dutyCommunityConsent"), true)->setProperty("checked", true);
    QTRY_VERIFY(!scene.item(QStringLiteral("dutyCommunitySubmitBrowser"), true)->property("enabled").toBool());

    // An edit of one's own published entry that keeps its text goes out even when an older
    // entry shares that text - the publisher takes it as a title change, not a repeat.
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmissionCancel")));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
    QVariantMap oldTitle = contentOf(0);
    oldTitle.insert(QStringLiteral("title"), QStringLiteral("Old title"));
    QVariantMap olderTwin = publicEntry(902, "macro", "", "", 0);
    QVariantMap olderTwinContent = olderTwin.value(QStringLiteral("content")).toMap();
    olderTwinContent.insert(QStringLiteral("body"), contentOf(0).value(QStringLiteral("body")));
    olderTwin.insert(QStringLiteral("content"), olderTwinContent);
    dialog->setProperty("publicRows", QVariantList{asPublished(oldTitle, 903), olderTwin});
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QVariant(QStringList{idOf(0)}))));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    QCOMPARE(rowIds(submission->property("submittable")), QStringList{idOf(0)});
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// 「点了后……ta 会再次复制宏」(owner, 2026-11-23): after 点此复制并粘贴到 GitHub 当中 the paste steps stay,
// 再次复制 puts the submission back, and 回到粘贴步骤 returns to them from another entry until 完成.
void DutyCommunitySubmissionTests::communityBrowserSubmissionWaitsForThePaste()
{
    opened.clear();
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QDesktopServices::setUrlHandler(QStringLiteral("https"), this, "rememberUrl");
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QVariant(rowIds(dialog->property("filtered")).mid(0, 1)))));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    scene.item(QStringLiteral("dutyCommunityConsent"), true)->setProperty("checked", true);
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmitBrowser")));
    QTRY_VERIFY(submission && submission->property("copied").toBool());
    QVERIFY(scene.item(QStringLiteral("dutyCommunityPasteWarning"), true));
    QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("mock submission"));
    QVERIFY(opened.size() == 1 && opened.at(0).path().endsWith(QStringLiteral("/issues/new")));
    QGuiApplication::clipboard()->setText(QStringLiteral("/p 123123123"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityCopyAgain")));
    QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("mock submission"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, rowIds(dialog->property("filtered")).at(1))));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityBackToPaste")));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityPasteWarning"), true));
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmissionDone")));
    QVERIFY(!submission->property("copied").toBool() && dialog->property("mode").toString() == QStringLiteral("view"));
    QDesktopServices::unsetUrlHandler(QStringLiteral("https"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunitySubmissionTests::communitySubmissionUsesAdoptedOrConfirmedRevision()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QVERIFY(submission);
    QVariantMap row = qmlList(dialog->property("localRows")).constFirst().toMap();
    const auto idKey = QStringLiteral("id");
    const auto contentKey = QStringLiteral("content");
    const auto basesKey = QStringLiteral("base_revisions");
    QVariantMap draft = row.value(contentKey).toMap();
    const QString id = draft.value(idKey).toString();
    const QVariant chosen = QStringList{id};
    row.insert(QStringLiteral("upstream"), asPublished(draft, 901).value(contentKey));
    QVariantMap latest = draft;
    latest.insert(QStringLiteral("title"), QStringLiteral("Title on the other device"));
    draft.insert(QStringLiteral("role"), QStringLiteral("PLD"));
    row.insert(contentKey, draft);
    dialog->setProperty("localRows", QVariantList{row});
    dialog->setProperty("publicRows", QVariantList{asPublished(latest, 901, 2)});
    // Signed in as the publisher: an edited copy of another account's entry is held back (R2b-1).
    dialog->property("authorization").value<QObject *>()->setProperty(
        "account", QVariantMap{{idKey, 75}, {QStringLiteral("login"), QStringLiteral("player")}});
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, chosen)));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityOutdatedBase"), true));
    const auto browser = [&] { return scene.item(QStringLiteral("dutyCommunitySubmitBrowser"), true); };
    auto *consent = scene.item(QStringLiteral("dutyCommunityConsent"), true);
    QVERIFY(browser() && consent);
    consent->setProperty("checked", true);
    QVERIFY(!browser()->property("enabled").toBool());
    QVERIFY(QMetaObject::invokeMethod(submission, "submit", Q_ARG(QVariant, false)));
    QVERIFY(scene.backend.lastCommunitySubmission.isEmpty());

    // No cached entry: the real adopted revision still goes into the browser payload.
    QDesktopServices::setUrlHandler(QStringLiteral("https"), this, "rememberUrl");
    const auto urlGuard = qScopeGuard([] { QDesktopServices::unsetUrlHandler(QStringLiteral("https")); });
    dialog->setProperty("publicRows", QVariantList{});
    consent->setProperty("checked", true);
    QTRY_VERIFY(browser()->property("enabled").toBool());
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmitBrowser")));
    QTRY_VERIFY(submission->property("copied").toBool());
    QCOMPARE(scene.backend.lastCommunitySubmission.value(basesKey).toObject().value(id).toInt(), 1);
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmissionDone")));

    // An authored draft without an adopted source must be compared and confirmed for this revision.
    row.remove(QStringLiteral("upstream"));
    dialog->setProperty("localRows", QVariantList{row});
    dialog->setProperty("publicRows", QVariantList{asPublished(latest, 901, 2)});
    dialog->setProperty("configured", true);
    auto *auth = dialog->property("authorization").value<QObject *>();
    QVERIFY(auth);
    auth->setProperty("account", QVariantMap{{idKey, 75}, {QStringLiteral("login"), QStringLiteral("player")}});
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, chosen)));
    auto *compare = scene.item(QStringLiteral("dutyCommunityCompareRevision"), true);
    auto *confirm = scene.item(QStringLiteral("dutyCommunityConfirmRevision"), true);
    auto *native = scene.item(QStringLiteral("dutyCommunitySubmitNative"), true);
    QVERIFY(compare && confirm && native);
    QVERIFY(!confirm->property("enabled").toBool());
    QVERIFY(!native->property("enabled").toBool());
    QVERIFY(QMetaObject::invokeMethod(compare, "click"));
    auto *difference = scene.item(QStringLiteral("dutyCommunityRevisionComparison"), true);
    QVERIFY(difference);
    const QString text = difference->property("text").toString();
    QVERIFY(text.contains(QStringLiteral("Title on the other device")));
    // Stored codes read as the dialog shows them elsewhere (audit 2026-11-26 RE-6): PLD by its name.
    const auto shown = [dialog](const char *helper, const QString &code) {
        QVariant out;
        QMetaObject::invokeMethod(dialog, helper, Q_RETURN_ARG(QVariant, out), Q_ARG(QVariant, code));
        return out.toString();
    };
    const QString paladin = shown("jobsLabel", QStringLiteral("PLD"));
    QVERIFY2(!paladin.isEmpty() && paladin != QStringLiteral("PLD"), qPrintable(paladin));
    QVERIFY2(text.contains(QString::fromUtf8("职业\n")) && text.contains(paladin), qPrintable(text));
    QVERIFY(QMetaObject::invokeMethod(confirm, "click"));
    QTRY_VERIFY(confirm->property("checked").toBool());
    consent->setProperty("checked", true);
    QTRY_VERIFY(native->property("enabled").toBool());
    latest.insert(QStringLiteral("title"), QStringLiteral("Third revision"));
    dialog->setProperty("publicRows", QVariantList{asPublished(latest, 901, 3)});
    QTRY_VERIFY(!confirm->property("checked").toBool() && !native->property("enabled").toBool());
    QVERIFY(!consent->property("checked").toBool());

    QVERIFY(QMetaObject::invokeMethod(compare, "click"));
    QVERIFY(QMetaObject::invokeMethod(confirm, "click"));
    QTRY_VERIFY(confirm->property("checked").toBool());
    auto *license = scene.item(QStringLiteral("dutyCommunityLicense"), true);
    QVERIFY(license);
    license->setProperty("currentIndex", 1);
    QTRY_VERIFY(!confirm->property("checked").toBool());
    QVERIFY(QMetaObject::invokeMethod(compare, "click"));
    difference = scene.item(QStringLiteral("dutyCommunityRevisionComparison"), true);
    QVERIFY(difference && difference->property("text").toString().contains(shown("licenseLabel", QStringLiteral("CC-BY-SA-4.0"))));
    QVERIFY(QMetaObject::invokeMethod(confirm, "click"));
    consent->setProperty("checked", true);
    QTRY_VERIFY(native->property("enabled").toBool());
    QVERIFY(QMetaObject::invokeMethod(native, "click"));
    QCOMPARE(scene.backend.lastCommunitySubmission.value(QStringLiteral("action")).toString(), QStringLiteral("submit"));
    QCOMPARE(scene.backend.lastCommunitySubmission.value(basesKey).toObject().value(id).toInt(), 3);
    QCOMPARE(scene.backend.lastCommunitySubmission.value(QStringLiteral("items")).toArray().first().toObject(),
             QJsonObject::fromVariantMap(draft));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunitySubmissionTests::communitySubmissionComparesAgainstTheWholeBatch()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const auto idKey = QStringLiteral("id");
    const auto bodyKey = QStringLiteral("body");
    const auto contentKey = QStringLiteral("content");
    const auto linksKey = QStringLiteral("links");
    QVariantList rows = qmlList(dialog->property("localRows"));
    auto revised = rows.at(0).toMap();
    auto reminder = rows.at(1).toMap();
    auto fresh = rows.at(2).toMap();
    auto revisedDraft = revised.value(contentKey).toMap();
    auto reminderDraft = reminder.value(contentKey).toMap();
    auto freshDraft = fresh.value(contentKey).toMap();
    const auto published = asPublished(revisedDraft, 901);
    const QString revisedId = revisedDraft.value(idKey).toString();
    const QString reminderId = reminderDraft.value(idKey).toString();
    const QString freshId = freshDraft.value(idKey).toString();
    auto repeatDraft = freshDraft;
    const auto repeatId = QStringLiteral("00000000-0000-4000-8000-000000000006");
    repeatDraft.insert(idKey, repeatId);
    repeatDraft.insert(bodyKey, revisedDraft.value(bodyKey));
    freshDraft.insert(bodyKey, revisedDraft.value(bodyKey));
    revisedDraft.insert(bodyKey, QStringLiteral("/p New body for the published macro"));
    reminderDraft.insert(linksKey, QVariantList{freshId, repeatId});
    revised.insert(contentKey, revisedDraft);
    revised.insert(QStringLiteral("upstream"), published.value(contentKey));
    reminder.insert(contentKey, reminderDraft);
    fresh.insert(contentKey, freshDraft);
    auto repeat = fresh;
    repeat.insert(contentKey, repeatDraft);
    dialog->setProperty("publicRows", QVariantList{published});
    dialog->setProperty("localRows", QVariantList{revised, reminder, fresh, repeat});
    // The publisher's own revision: signed in as that account (R2b-1).
    dialog->property("authorization").value<QObject *>()->setProperty(
        "account", QVariantMap{{idKey, 75}, {QStringLiteral("login"), QStringLiteral("player")}});
    QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QVERIFY(submission);
    QDesktopServices::setUrlHandler(QStringLiteral("https"), this, "rememberUrl");
    const auto urlGuard = qScopeGuard([] { QDesktopServices::unsetUrlHandler(QStringLiteral("https")); });
    for (const QStringList &order : {QStringList{revisedId, freshId, reminderId},
                                      QStringList{freshId, revisedId, reminderId}}) {
        QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QVariant(order))));
        QCOMPARE(rowIds(submission->property("submittable")), order);
        scene.item(QStringLiteral("dutyCommunityConsent"), true)->setProperty("checked", true);
        QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmitBrowser")));
        QTRY_VERIFY(submission->property("copied").toBool());
        const auto sent = scene.backend.lastCommunitySubmission.value(QStringLiteral("items")).toArray();
        QCOMPARE(sent.size(), 3);
        for (qsizetype i = 0; i < sent.size(); ++i)
            QCOMPARE(sent.at(i).toObject().value(idKey).toString(), order.at(i));
        QCOMPARE(sent.last().toObject().value(linksKey).toArray(), QJsonArray{freshId});
        QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmissionDone")));
    }
    // Redirecting the new duplicate back to the existing link makes this revision unchanged.
    auto publicReminder = reminderDraft;
    publicReminder.insert(linksKey, QVariantList{revisedId});
    reminderDraft.insert(linksKey, QVariantList{freshId});
    reminder.insert(contentKey, reminderDraft);
    const auto unrelated = rows.at(3).toMap();
    const QString unrelatedId = unrelated.value(contentKey).toMap().value(idKey).toString();
    dialog->setProperty("publicRows", QVariantList{published, asPublished(publicReminder, 902)});
    dialog->setProperty("localRows", QVariantList{reminder, fresh, unrelated});
    const QVariant chosen = QStringList{reminderId, unrelatedId};
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, chosen)));
    QCOMPARE(rowIds(submission->property("submittable")), QStringList{unrelatedId});
    scene.item(QStringLiteral("dutyCommunityConsent"), true)->setProperty("checked", true);
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunitySubmitBrowser"), true)->property("enabled").toBool());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunitySubmissionTests::communitySubmissionWaitsForCurrentPublicSnapshot()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    auto *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QVERIFY(submission);
    const auto row = qmlList(dialog->property("localRows")).constFirst().toMap();
    auto existing = row.value(QStringLiteral("content")).toMap();
    const QVariant chosen = QStringList{existing.value(QStringLiteral("id")).toString()};
    existing.insert(QStringLiteral("title"), QStringLiteral("Published title"));
    scene.backend.holdCommunityBrowse = true;
    scene.backend.failCommunityList = true;
    QVERIFY(QMetaObject::invokeMethod(dialog, "reload"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "reload"));
    QCOMPARE(scene.backend.pendingCommunityBrowse.size(), 2);
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, chosen)));
    auto *consent = scene.item(QStringLiteral("dutyCommunityConsent"), true);
    auto *browser = scene.item(QStringLiteral("dutyCommunitySubmitBrowser"), true);
    QVERIFY(consent && browser);
    consent->setProperty("checked", true);
    QTRY_COMPARE(dialog->property("note").toString(), QStringLiteral("Fixture list failure"));
    auto first = QJsonObject{{QStringLiteral("status"), QStringLiteral("ready")},
                             {QStringLiteral("entries"), QJsonArray{}}, {QStringLiteral("online"), true},
                             {QStringLiteral("generation"), 6}, {QStringLiteral("next"), 24}};
    scene.backend.pendingCommunityBrowse.at(1)->succeed(first);
    QTRY_COMPARE(scene.backend.pendingCommunityBrowse.size(), 3);
    first.insert(QStringLiteral("next"), QJsonValue::Null);
    scene.backend.pendingCommunityBrowse.at(0)->fail(QStringLiteral("test_old_browse"),
                                                     QStringLiteral("Superseded browse failure"));
    QVERIFY(dialog->property("refreshing").toBool());
    QVERIFY(!browser->property("enabled").toBool());
    QCOMPARE(dialog->property("note").toString(), QStringLiteral("Fixture list failure"));
    QVERIFY(QMetaObject::invokeMethod(submission, "submit", Q_ARG(QVariant, false)));
    QVERIFY(scene.backend.lastCommunitySubmission.isEmpty());
    const auto published = asPublished(existing, 901, 2).value(QStringLiteral("content")).toMap();
    first.insert(QStringLiteral("entries"), QJsonArray{QJsonObject::fromVariantMap(published)});
    scene.backend.pendingCommunityBrowse.at(2)->succeed(first);
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityCompareRevision"), true));
    QVERIFY(!dialog->property("refreshing").toBool());
    QVERIFY(!consent->property("checked").toBool());
    QVERIFY(!browser->property("enabled").toBool());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunitySubmissionTests::communitySubmissionRestoresRejectedRevisionText()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const auto rows = qmlList(dialog->property("localRows"));
    const auto ids = rowIds(dialog->property("localRows"));
    const auto bodyKey = QStringLiteral("body");
    const auto contentKey = QStringLiteral("content");
    const auto first = rows.at(0).toMap().value(contentKey).toMap();
    const auto second = rows.at(2).toMap().value(contentKey).toMap();
    const auto third = rows.at(4).toMap().value(contentKey).toMap();
    const auto firstPublished = asPublished(first, 901);
    const auto secondPublished = asPublished(second, 902);
    auto editFirst = rows.at(0).toMap();
    auto editSecond = rows.at(2).toMap();
    auto fresh = rows.at(4).toMap();
    auto firstDraft = first;
    auto secondDraft = second;
    auto freshDraft = third;
    const auto freshId = QStringLiteral("00000000-0000-4000-8000-000000000006");
    firstDraft.insert(bodyKey, second.value(bodyKey));
    secondDraft.insert(bodyKey, third.value(bodyKey));
    freshDraft.insert(bodyKey, first.value(bodyKey));
    freshDraft.insert(QStringLiteral("id"), freshId);
    editFirst.insert(contentKey, firstDraft);
    editFirst.insert(QStringLiteral("upstream"), firstPublished.value(contentKey));
    editSecond.insert(contentKey, secondDraft);
    editSecond.insert(QStringLiteral("upstream"), secondPublished.value(contentKey));
    fresh.insert(contentKey, freshDraft);
    dialog->setProperty("publicRows", QVariantList{firstPublished, secondPublished, asPublished(third, 903)});
    dialog->setProperty("localRows", QVariantList{editFirst, editSecond, fresh});
    const QVariant chosen = QStringList{freshId, ids.at(2), ids.at(0)};
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, chosen)));
    auto *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QVERIFY(submission);
    // C rejects the B edit, restoring B's text. Then B rejects the A edit. The new draft
    // is checked only after A's original text has also returned to the public view.
    QCOMPARE(rowIds(submission->property("submittable")), QStringList{});
    const auto twins = qmlMap(submission->property("twins"));
    const auto twinId = [&](const QString &id) {
        return twins.value(id).toMap().value(QStringLiteral("entry")).toMap().value(QStringLiteral("id")).toString();
    };
    QCOMPARE(twinId(ids.at(2)), ids.at(4));
    QCOMPARE(twinId(ids.at(0)), ids.at(2));
    QCOMPARE(twinId(freshId), ids.at(0));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunitySubmissionTests::communitySubmissionIgnoresLatePreparation()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    auto *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QVERIFY(submission);
    const auto rows = qmlList(dialog->property("localRows"));
    const auto ids = rowIds(dialog->property("localRows"));
    const QVariant first = QStringList{ids.at(0)};
    const QVariant second = QStringList{ids.at(1)};
    scene.backend.holdCommunitySubmission = true;
    opened.clear();
    QDesktopServices::setUrlHandler(QStringLiteral("https"), this, "rememberUrl");
    const auto urlGuard = qScopeGuard([] { QDesktopServices::unsetUrlHandler(QStringLiteral("https")); });
    const QString clipboard = QStringLiteral("text from another action");
    QGuiApplication::clipboard()->setText(clipboard);

    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, first)));
    auto *consent = scene.item(QStringLiteral("dutyCommunityConsent"), true);
    QVERIFY(consent);
    consent->setProperty("checked", true);
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmitBrowser")));
    QTRY_COMPARE(scene.backend.pendingCommunitySubmissions.size(), 1);
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, ids.at(1))));
    dialog->setProperty("basket", second);
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, second)));
    consent->setProperty("checked", true);
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmitBrowser")));
    QTRY_COMPARE(scene.backend.pendingCommunitySubmissions.size(), 2);

    const QJsonObject prepared{{QStringLiteral("status"), QStringLiteral("prepared")},
                               {QStringLiteral("body"), QStringLiteral("obsolete submission")}};
    scene.backend.pendingCommunitySubmissions.at(0)->succeed(prepared);
    QVERIFY(submission->property("posting").toBool());
    QVERIFY(!submission->property("copied").toBool());
    QCOMPARE(qmlList(dialog->property("basket")), QVariantList{ids.at(1)});
    QCOMPARE(QGuiApplication::clipboard()->text(), clipboard);
    QVERIFY(opened.isEmpty());

    auto published = rows.at(1).toMap().value(QStringLiteral("content")).toMap();
    published.insert(QStringLiteral("title"), QStringLiteral("New public revision"));
    dialog->setProperty("publicRows", QVariantList{asPublished(published, 902, 2)});
    scene.backend.pendingCommunitySubmissions.at(1)->succeed(prepared);
    QTRY_VERIFY(!submission->property("posting").toBool());
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityCompareRevision"), true));
    QVERIFY(!submission->property("copied").toBool());
    QCOMPARE(qmlList(dialog->property("basket")), QVariantList{ids.at(1)});
    QCOMPARE(QGuiApplication::clipboard()->text(), clipboard);
    QVERIFY(opened.isEmpty());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// Everything a submission makes public is named before it is sent: 来源 and 标签, which the form
// does not edit, are shown in the local detail and in the submission, and the summary lists every
// field. A 来源 the attribution pushes past 240 characters stops the submission with a reason. A
// build without a GitHub App offers the browser route alone and says nothing of setting one up
// (audit 2026-11-26 R2-2, R2-6, Q-5).
void DutyCommunitySubmissionTests::communitySubmissionShowsEverythingItPublishes()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVariantList local = qmlList(dialog->property("localRows"));
    QVariantMap row = local.at(0).toMap();
    QVariantMap content = row.value(QStringLiteral("content")).toMap();
    const QString id = content.value(QStringLiteral("id")).toString();
    content.insert(QStringLiteral("source"), s("群友 张三"));
    content.insert(QStringLiteral("tags"), QVariantList{s("开荒")});
    row.insert(QStringLiteral("content"), content);
    local.replace(0, row);
    dialog->setProperty("localRows", local);
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, id)));
    QTRY_VERIFY(visibleText(scene.mainWindow()->contentItem(), s("群友 张三")));
    QVERIFY(visibleText(scene.mainWindow()->contentItem(), s("开荒")));

    const QVariant chosen = QStringList{id};
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, chosen)));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    QQuickItem *pane = scene.item(QStringLiteral("dutyCommunitySubmission"), true);
    QVERIFY(pane);
    QTRY_VERIFY(visibleText(pane, s("来源：群友 张三")));
    QVERIFY(visibleText(pane, s("标签：开荒")));
    QVERIFY(visibleText(pane, s("会公开这 1 项的类型、标题、正文、副本、BOSS / 阶段、职业、游戏版本、区服、语言、标签、来源和关联项，"
                                "以及所选许可。只投稿你有权分享的文字，避免包含个人信息。")));
    // No GitHub App: no sign-in, no native button, no sentence about one not being set up.
    QVERIFY(!dialog->property("configured").toBool());
    QVERIFY(!scene.item(QStringLiteral("dutyCommunitySubmitNative"), true));
    QVERIFY(!visibleText(pane, s("开始设备授权")));
    QVERIFY(!visibleText(pane, s("原生投稿尚未配置 GitHub App，可使用浏览器投稿。")));
    QVERIFY(scene.item(QStringLiteral("dutyCommunitySubmitBrowser"), true));
    // An answer that says so turns the native route off even without the flag beside it.
    dialog->setProperty("configured", true);
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunitySubmitNative"), true));
    QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QObject *service = dialog->property("service").value<QObject *>();
    auto *auth = dialog->property("authorization").value<QObject *>();
    QVERIFY(submission && service && auth);
    QVERIFY(QMetaObject::invokeMethod(auth, "auth", Q_ARG(QVariant, QStringLiteral("sign_in"))));
    const int ticket = dialog->property("serial").toInt();
    const QVariantMap refused{{QStringLiteral("status"), QStringLiteral("app_not_configured")}};
    QVERIFY(QMetaObject::invokeMethod(service, "answered", Q_ARG(int, ticket), Q_ARG(QVariantMap, refused),
                                      Q_ARG(QString, QString())));
    QVERIFY(!dialog->property("configured").toBool());
    QTRY_VERIFY(!scene.item(QStringLiteral("dutyCommunitySubmitNative"), true));

    // A personal version of a public entry: the attribution added to 来源 passes 240 characters.
    content.insert(QStringLiteral("source"), QString(200, QLatin1Char('x')));
    row.insert(QStringLiteral("content"), content);
    row.insert(QStringLiteral("upstream"), publicEntry(905, "macro", "/p upstream", "", 0).value(QStringLiteral("content")));
    local.replace(0, row);
    dialog->setProperty("localRows", local);
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, chosen)));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityLongSource"), true));
    scene.item(QStringLiteral("dutyCommunityConsent"), true)->setProperty("checked", true);
    QVERIFY(!scene.item(QStringLiteral("dutyCommunitySubmitBrowser"), true)->property("enabled").toBool());
    // The long 来源 alone holds the submission back (audit 2026-11-26 RE-9): nothing to review,
    // no outdated base, consent given.
    QVERIFY(pane->property("hasLongSource").toBool());
    QVERIFY(!pane->property("needsReview").toBool());
    QVERIFY(!pane->property("hasOutdatedBase").toBool());
    QVERIFY(!pane->property("canSubmit").toBool());

    // The local detail shows the whole 来源, wrapped rather than cut at the column's width (RE-8).
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmissionCancel")));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, id)));
    QQuickItem *longSource = nullptr;
    const auto findLongSource = [&] {
        longSource = visibleText(scene.mainWindow()->contentItem(), QString(200, QLatin1Char('x')));
        return longSource != nullptr;
    };
    QTRY_VERIFY(findLongSource());
    QVERIFY(!longSource->property("truncated").toBool());
    QVERIFY(longSource->property("lineCount").toInt() > 1);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// 关联项 opens the linked entry even when the directory's range does not hold it, and 来源更新对比
// names what changed in words, content fields and the licence only (audit 2026-11-26 R2-4, R2-8).
void DutyCommunitySubmissionTests::communityLinksAndSourceUpdatesReadPlainly()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    const auto contentKey = QStringLiteral("content");
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVariantList local = qmlList(dialog->property("localRows"));
    // A starred reminder links 打完道谢, which is not starred.
    QVariantMap reminder = local.at(1).toMap();
    QVariantMap reminderContent = reminder.value(contentKey).toMap();
    const QString reminderId = reminderContent.value(QStringLiteral("id")).toString();
    const QString macroId = local.at(2).toMap().value(contentKey).toMap().value(QStringLiteral("id")).toString();
    reminderContent.insert(QStringLiteral("links"), QVariantList{macroId});
    reminder.insert(contentKey, reminderContent);
    reminder.insert(QStringLiteral("favorite"), true);
    local.replace(1, reminder);
    dialog->setProperty("localRows", local);
    QVERIFY(QMetaObject::invokeMethod(dialog, "pickScope", Q_ARG(QVariant, QStringLiteral("fav"))));
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, reminderId)));
    QTRY_COMPARE(dialog->property("currentId").toString(), reminderId);
    QQuickItem *link = nullptr;
    const auto findLink = [&] {
        link = visibleText(scene.mainWindow()->contentItem(), s("关联项 · 打完道谢"));
        return link != nullptr;
    };
    QTRY_VERIFY(findLink());
    // The row of links is laid out a frame after its text appears: click once it has its place.
    QQuickItem *linkRow = link;
    while (linkRow && !linkRow->inherits("QQuickFlow"))
        linkRow = linkRow->parentItem();
    QVERIFY(linkRow);
    QTRY_VERIFY(linkRow->height() >= link->height());
    QTest::mouseClick(scene.mainWindow(), Qt::LeftButton, {},
                      link->mapToScene(QPointF(link->width() / 2, link->height() / 2)).toPoint());
    QTRY_COMPARE(dialog->property("currentId").toString(), macroId);

    // A copy of public entry 910, which has since been revised.
    const QVariantMap upstream = publicEntry(910, "macro", "/p old", "", 0).value(contentKey).toMap();
    QVariantMap newer = upstream;
    newer.insert(QStringLiteral("title"), QStringLiteral("Entry 910 v2"));
    newer.insert(QStringLiteral("tags"), QVariantList{s("开荒")});
    newer.insert(QStringLiteral("region"), QStringLiteral("CN"));
    newer.insert(QStringLiteral("language"), QStringLiteral("en"));
    newer.insert(QStringLiteral("revision"), 2);
    newer.insert(QStringLiteral("updated_at"), QStringLiteral("2026-11-25T10:00:00Z"));
    QVariantMap copy = local.at(4).toMap();
    copy.insert(QStringLiteral("upstream"), upstream);
    local.replace(4, copy);
    dialog->setProperty("localRows", local);
    dialog->setProperty("publicRows", QVariantList{QVariantMap{{contentKey, newer}}});
    QVERIFY(QMetaObject::invokeMethod(dialog, "pickScope", Q_ARG(QVariant, QStringLiteral("all"))));
    QVERIFY(QMetaObject::invokeMethod(dialog, "select",
                                      Q_ARG(QVariant, copy.value(contentKey).toMap().value(QStringLiteral("id")))));
    QTRY_VERIFY(!dialog->property("sourceChanges").toString().isEmpty());
    const QString changes = dialog->property("sourceChanges").toString();
    QVERIFY2(changes.contains(s("标题\n− Entry 910\n+ Entry 910 v2")), qPrintable(changes));
    QVERIFY2(changes.contains(s("标签\n− （空）\n+ 开荒")), qPrintable(changes));
    // Stored codes read as the dialog shows them elsewhere (audit 2026-11-26 RE-6).
    QVERIFY2(changes.contains(s("区服\n− 全部区服\n+ 国服 CN")), qPrintable(changes));
    QVERIFY2(changes.contains(s("语言\n− 简体中文\n+ English")), qPrintable(changes));
    QVERIFY2(!changes.contains(s("− ALL")) && !changes.contains(s("zh-Hans")), qPrintable(changes));
    for (const char *raw : {"updated_at", "revision", "title", "[", "\""})
        QVERIFY2(!changes.contains(QString::fromLatin1(raw)), raw);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// A save the Collector refuses after the player opened another form is not dropped: the dialog
// says which entry was not saved and why, and offers it back once that form is left (audit
// 2026-11-26 RE-7). An entry holding a character refused only since then can be edited without
// retyping that field (RC-6), and two refusals say only what happened (RC-4, RC-5).
void DutyCommunitySubmissionTests::communityRefusedSaveIsOfferedBack()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    const auto contentKey = QStringLiteral("content");
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const auto field = [&](const char *name) { return scene.item(QString::fromLatin1(name), true); };
    const auto textOf = [&](const char *name) {
        QQuickItem *shown = field(name);
        return shown ? shown->property("text").toString() : QStringLiteral("<not shown>");
    };
    // Read at another revision than the one the mock holds: it answers local_conflict.
    QVariantMap row = qmlList(dialog->property("localRows")).constFirst().toMap();
    const QString title = qmlMap(row.value(contentKey)).value(QStringLiteral("title")).toString();
    row.insert(QStringLiteral("revision"), row.value(QStringLiteral("revision")).toInt() + 1);
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, row)));
    QTRY_VERIFY(field("dutyCommunityEditorSave"));
    // The mock answers on the next event-loop turn, which the click already spins: hold the
    // answer back so that 新建宏 really comes before the refusal arrives.
    const auto communityType = QStringLiteral("DutyCommunity");
    scene.backend.setReplyDelay(400, communityType);
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QVERIFY(!dialog->property("refusedSave").isValid() || dialog->property("refusedSave").isNull());
    QVERIFY(QMetaObject::invokeMethod(dialog, "editNew", Q_ARG(QVariant, QStringLiteral("macro")),
                                      Q_ARG(QVariant, QVariant())));
    QTRY_VERIFY(field("dutyCommunityRefusedSave"));
    scene.backend.setReplyDelay(0, communityType);
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("edit"));
    QCOMPARE(textOf("dutyCommunityEditorHeading"), s("新建宏"));
    QCOMPARE(textOf("dutyCommunityRefusedSaveText"),
             s("「") + title + s("」没有保存：本地有同一条目或更新的修改，请重新加载。 保存或取消当前表单后可以恢复。"));
    QQuickItem *restore = field("dutyCommunityRestoreRefused");
    QVERIFY(restore);
    QVERIFY(!restore->property("enabled").toBool());
    // The new form is left: the refused one comes back with its reason.
    dialog->setProperty("mode", QStringLiteral("view"));
    QTRY_VERIFY(restore->property("enabled").toBool());
    QVERIFY(QMetaObject::invokeMethod(dialog, "restoreRefused"));
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("edit"));
    QTRY_COMPARE(textOf("dutyCommunityEditorRefusal"), s("本地有同一条目或更新的修改，请重新加载。"));
    QCOMPARE(textOf("dutyCommunityEditorTitle"), title);
    QVERIFY(!field("dutyCommunityRefusedSave"));

    // A macro saved by an older version with U+200B in its title: the body changes, the title
    // stays as it was and is not refused (a reminder's title is derived from its body instead,
    // audit 2026-12-06 R2b-4). 打完道谢 is a macro.
    QVariantMap older = qmlList(dialog->property("localRows")).at(2).toMap();
    QVariantMap olderContent = qmlMap(older.value(contentKey));
    QCOMPARE(olderContent.value(QStringLiteral("type")).toString(), QStringLiteral("macro"));
    const QString hidden = QStringLiteral("a") + QChar(0x200B) + QStringLiteral("b");
    olderContent.insert(QStringLiteral("title"), hidden);
    older.insert(contentKey, olderContent);
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, older)));
    QQuickItem *editor = field("dutyCommunityEditor");
    QQuickItem *body = field("dutyCommunityEditorBody");
    QVERIFY(editor && body);
    QCOMPARE(textOf("dutyCommunityEditorTitle"), hidden);
    QSignalSpy saved(editor, SIGNAL(saved(QVariant)));
    body->setProperty("text", QStringLiteral("/p edited body"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QCOMPARE(saved.count(), 1);
    QVERIFY(!field("dutyCommunityEditorTitleProblem"));
    QCOMPARE(qmlMap(qmlMap(saved.at(0).at(0)).value(contentKey)).value(QStringLiteral("title")).toString(), hidden);

    QVariant sentence;
    QVERIFY(QMetaObject::invokeMethod(dialog, "statusText", Q_RETURN_ARG(QVariant, sentence),
                                      Q_ARG(QVariant, QStringLiteral("source_unavailable"))));
    QCOMPARE(sentence.toString(), s("这条内容已从共享库撤回或不再提供，请刷新共享库后再试。"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "statusText", Q_RETURN_ARG(QVariant, sentence),
                                      Q_ARG(QVariant, QStringLiteral("submit_not_sent"))));
    QCOMPARE(sentence.toString(), s("投稿没有发出，什么都没有提交，请稍后再试。"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// 「提醒与宏 增加发布后回撤的功能」(owner, 2026-11-26): an entry published from this library is
// withdrawn with a block pasted into the same GitHub form. An installed copy of someone's entry,
// or one already withdrawn, offers nothing, and a withdrawn entry is not submitted again.
void DutyCommunitySubmissionTests::communityAuthorWithdrawsPublishedEntries()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    const auto contentKey = QStringLiteral("content");
    opened.clear();
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVariantList local = qmlList(dialog->property("localRows"));
    const auto contentOf = [&](int index) { return qmlMap(local.at(index).toMap().value(contentKey)); };
    const auto idOf = [&](int index) { return contentOf(index).value(QStringLiteral("id")).toString(); };
    // Rows 0 and 1 were written and published here; rows 2 and 3 are installed copies. 1 and 2 are
    // withdrawn since; row 3's entry has left the library (purged 30 days after its withdrawal).
    QVariantList published;
    for (int index = 0; index < 4; ++index) {
        QVariantMap row = local.at(index).toMap();
        QVariantMap content = contentOf(index);
        content.insert(QStringLiteral("links"), QVariantList());
        QVariantMap copy = asPublished(content, 960 + index).value(contentKey).toMap();
        copy.insert(QStringLiteral("status"), index > 0 ? QStringLiteral("withdrawn") : QStringLiteral("community"));
        row.insert(contentKey, content);
        row.insert(QStringLiteral("upstream"), index >= 2 ? QVariant(copy) : QVariant());
        local.replace(index, row);
        if (index < 3) published << QVariantMap{{contentKey, copy}};
    }
    dialog->setProperty("localRows", local);
    dialog->setProperty("publicSnapshotCached", true);
    dialog->setProperty("publicRows", published);
    // The public library lists only what can still be imported: the two withdrawn entries are hidden.
    QCOMPARE(rowIds(dialog->property("listedPublicRows")), QStringList{idOf(0)});
    const auto withdrawButton = [&] { return scene.item(QStringLiteral("dutyCommunityWithdraw"), true); };
    const auto shows = [&](const char *name, const char *line) { return visibleText(scene.item(QString::fromLatin1(name), true), s(line)); };
    for (int index : {3, 2, 1}) {
        QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, idOf(index))));
        QTRY_VERIFY2(dialog->property("currentId").toString() == idOf(index) && !withdrawButton(), qPrintable(idOf(index)));
        QVERIFY2(shows("dutyCommunityDetail", index == 3 ? "已移除" : "已撤回"), qPrintable(idOf(index)));
    }
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, idOf(0))));
    QTRY_VERIFY(withdrawButton());
    QCOMPARE(withdrawButton()->property("text").toString(), s("从共享库撤回"));
    QVERIFY(shows("dutyCommunityDetail", "已发布"));
    // Ticked together with the installed copy: only what was published here is withdrawn.
    QVERIFY(QMetaObject::invokeMethod(dialog, "toggleChecked", Q_ARG(QVariant, idOf(0))));
    QVERIFY(QMetaObject::invokeMethod(dialog, "toggleChecked", Q_ARG(QVariant, idOf(2))));
    QTRY_COMPARE(withdrawButton()->property("text").toString(), s("从共享库撤回 1 项"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityWithdraw")));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QVERIFY(submission);
    QCOMPARE(submission->property("kind").toString(), QStringLiteral("withdraw"));
    QCOMPARE(rowIds(submission->property("selected")), QStringList{idOf(0)});
    QQuickItem *send = scene.item(QStringLiteral("dutyCommunitySubmitBrowser"), true);
    QVERIFY(send);
    QCOMPARE(send->property("text").toString(), s("点此复制撤回请求（1 项）并粘贴到 GitHub 当中"));
    QVERIFY(!send->property("enabled").toBool());
    QVERIFY(shows("dutyCommunitySubmission", "只有发布时的 GitHub 账号能撤回：@player。用别的账号提交会处理失败。"));
    QVERIFY(!scene.item(QStringLiteral("dutyCommunityLicense"), true));
    scene.item(QStringLiteral("dutyCommunityConsent"), true)->setProperty("checked", true);
    QTRY_VERIFY(send->property("enabled").toBool());
    QDesktopServices::setUrlHandler(QStringLiteral("https"), this, "rememberUrl");
    const auto unsetHandler = qScopeGuard([] { QDesktopServices::unsetUrlHandler(QStringLiteral("https")); });
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmitBrowser")));
    QTRY_VERIFY(submission->property("copied").toBool());
    QCOMPARE(scene.backend.lastCommunitySubmission.value(QStringLiteral("withdraw")).toArray(), QJsonArray{idOf(0)});
    QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("mock withdrawal ") + idOf(0));
    QVERIFY(opened.size() == 1 && QUrlQuery(opened.at(0)).queryItemValue(QStringLiteral("title"))
                                      == QStringLiteral("MentorRecorder community withdrawal"));
    QCOMPARE(dialog->property("note").toString(), s("撤回请求已复制，请粘贴到浏览器表单并提交。"));
    QCOMPARE(scene.item(QStringLiteral("dutyCommunityCopyAgain"), true)->property("text").toString(), s("再次复制撤回请求"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmissionDone")));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("view"));

    // A withdrawn entry is not submitted again under its ID.
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QVariant(QStringList{idOf(1)}))));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    QCOMPARE(submission->property("kind").toString(), QStringLiteral("submit"));
    QVERIFY(rowIds(submission->property("submittable")).isEmpty());
    QCOMPARE(qmlMap(submission->property("twins")).value(idOf(1)).toMap().value(QStringLiteral("kind")).toString(),
             QStringLiteral("withdrawn"));
    QVERIFY(shows("dutyCommunitySubmission", "选中的内容都已从共享库撤回，不能再投稿。"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// R2b-1 (audit 2026-12-06): a macro's lines are counted as the Collector counts them when it copies
// or publishes one, every line. An edited macro is saved without the empty lines after its last
// line, so 15 lines typed with a final line break read 「15 / 15 行」, copy and are submitted. One
// saved earlier with that break reads 16 lines, as 投稿 says, and a one-line /p message followed by
// a break is not offered as a chat message, which the Collector would refuse.
void DutyCommunitySubmissionTests::aMacroCountsItsLinesAsTheCollectorDoes()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    const auto contentKey = QStringLiteral("content");
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QVERIFY(submission);
    const auto textOf = [&](const char *name) {
        QQuickItem *shown = scene.item(QString::fromLatin1(name), true);
        return shown ? shown->property("text").toString() : QStringLiteral("<not shown>");
    };
    const auto rowOf = [&](const QString &id) {
        const QVariantList rows = qmlList(dialog->property("localRows"));
        for (const QVariant &row : rows)
            if (qmlMap(qmlMap(row).value(contentKey)).value(QStringLiteral("id")).toString() == id) return qmlMap(row);
        return QVariantMap();
    };
    QStringList fifteen;
    for (int line = 1; line <= 15; ++line) fifteen << QStringLiteral("/p line %1").arg(line);
    const QString macro = fifteen.join(u'\n');
    const QVariantMap thanks = qmlList(dialog->property("localRows")).at(2).toMap();
    const QString id = qmlMap(thanks.value(contentKey)).value(QStringLiteral("id")).toString();
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, thanks)));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityEditorBody"), true));
    scene.item(QStringLiteral("dutyCommunityEditorBody"), true)->setProperty("text", macro + QStringLiteral("\n\n"));
    QTRY_COMPARE(textOf("dutyCommunityEditorLines"), s("15 / 15 行"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QTRY_COMPARE(qmlMap(rowOf(id).value(contentKey)).value(QStringLiteral("body")).toString(), macro);
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, id)));
    QTRY_COMPARE(textOf("dutyCommunityLineCount"), s("15 / 15 行"));
    auto *clipboard = QGuiApplication::clipboard();
    const QString savedText = clipboard->text();
    const auto restoreClipboard = qScopeGuard([&] { clipboard->setText(savedText); });
    QVERIFY(scene.click(QStringLiteral("dutyCommunityCopy")));
    QTRY_COMPARE(dialog->property("copiedKey").toString(), id + QStringLiteral("macro"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QVariant(QStringList{id}))));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    QCOMPARE(rowIds(submission->property("submittable")), QStringList{id});

    // Saved by an older version with the break, and a one-line message with one.
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmissionCancel")));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
    QVariantList rows = qmlList(dialog->property("localRows"));
    const auto withBody = [&](const QString &entry, const QString &body) {
        for (qsizetype index = 0; index < rows.size(); ++index) {
            QVariantMap row = qmlMap(rows.at(index));
            QVariantMap content = qmlMap(row.value(contentKey));
            if (content.value(QStringLiteral("id")).toString() != entry) continue;
            content.insert(QStringLiteral("body"), body);
            row.insert(contentKey, content);
            rows.replace(index, row);
        }
    };
    const QString hello = QStringLiteral("00000000-0000-4000-8000-000000000005"); // 等动画, a macro of duty 4
    withBody(id, macro + QLatin1Char('\n'));
    withBody(hello, s("/p 大家好\n"));
    dialog->setProperty("localRows", rows);
    QVERIFY(QMetaObject::invokeMethod(dialog, "pickScope", Q_ARG(QVariant, QStringLiteral("all"))));
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, id)));
    QTRY_COMPARE(textOf("dutyCommunityLineCount"), s("16 / 15 行"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, hello)));
    QTRY_COMPARE(textOf("dutyCommunityLineCount"), s("2 / 15 行"));
    QVERIFY(!scene.item(QStringLiteral("dutyCommunityCopyChat"), true));
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QVariant(QStringList{id}))));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    QCOMPARE(qmlMap(qmlMap(qmlMap(submission->property("plan")).value(QStringLiteral("problems"))).value(id))
                 .value(QStringLiteral("kind")).toString(), QStringLiteral("lines"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

MR_DESKTOP_TEST_SUITE(DutyCommunitySubmission)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    DutyCommunitySubmissionTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DutyCommunitySubmissionTests.moc"
