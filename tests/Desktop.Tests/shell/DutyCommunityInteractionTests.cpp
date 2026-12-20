// 副本提醒与导随宏: how the dialog takes the player's actions and the Collector's answers - entries
// the library cannot take named before and after the click, a retryable refusal that keeps what was
// typed, late answers that leave the player where they went, the 收藏 star and its sparks only
// after the save, the keyboard focus across a list rebuild (audit 2026-12-02, R2a / R2b), and the
// mock answering the local actions as the Collector does.
//
// The scene is the statistics float's (StatisticsSceneFixture.h), opened on Main.qml.

#include "DesktopTestRunner.h"
#include "DutyCommunitySceneFixture.h"
#include "TestCollectorGuard.h"
#include "BundledFonts.h"
#include "CollectorText.h"

#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QFile>
#include <QFont>
#include <QJsonArray>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTest>
#include <QUrl>

#include <algorithm>
#include <utility>

namespace {

const QString &submittedId()
{
    static const QString value = QStringLiteral("00000000-0000-4000-8000-000000000103");
    return value;
}

/// Every visible item under \a parent named \a name.
void collectVisible(QQuickItem *parent, const QString &name, QList<QQuickItem *> &out)
{
    if (!parent || !parent->isVisible()) return;
    if (parent->objectName() == name) out << parent;
    const QList<QQuickItem *> children = parent->childItems();
    for (auto *child : children) collectVisible(child, name, out);
}

/// One DutyCommunity request to the scene's mock, waited for.
QVariantMap askCommunity(Scene &scene, QJsonObject payload, const QString &action)
{
    payload.insert(QStringLiteral("action"), action);
    QVariantMap answer;
    bool done = false;
    QObject context;
    scene.backend.request(QStringLiteral("DutyCommunity"), payload)->whenDone(
        &context, [&](bool, const QVariantMap &result, const QString &, const QString &) { answer = result; done = true; });
    static_cast<void>(QTest::qWaitFor([&] { return done; }, 3000));
    return answer;
}

/// The local row of \a id the dialog holds, or an empty map.
QVariantMap localRow(QObject *dialog, const QString &id)
{
    const QVariantList rows = qmlList(dialog->property("localRows"));
    for (const QVariant &row : rows)
        if (qmlMap(qmlMap(row).value(QStringLiteral("content"))).value(QStringLiteral("id")).toString() == id)
            return qmlMap(row);
    return {};
}

/// The SVG an Image shows from a Lucide.js data: URL.
QString svgOf(const QQuickItem *image)
{
    if (!image) return {};
    const QString source = image->property("source").toUrl().toString();
    return QUrl::fromPercentEncoding(source.mid(source.indexOf(QLatin1Char(',')) + 1).toUtf8());
}

/// The title of the local row of \a id the dialog holds.
QString titleOf(QObject *dialog, const QString &id)
{
    return qmlMap(localRow(dialog, id).value(QStringLiteral("content"))).value(QStringLiteral("title")).toString();
}

// Every save derives the title again, also with the body as it was: a title an older version let
// its author write is not kept (audit 2026-12-06, R2b-2). A body that leaves no title, nothing
// but zero-width characters, is an empty body and is not sent (R2b-5).
void verifyEverySaveDerivesTheReminderTitle(const Scene &scene, QObject *dialog)
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    const QString older = QStringLiteral("00000000-0000-4000-8000-000000000004");
    QCOMPARE(titleOf(dialog, older), s("中途加入先问进度"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, localRow(dialog, older))));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityEditorBody"), true));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QTRY_COMPARE(titleOf(dialog, older), s("先问现在打到哪里、有没有需要说明的机制，再开怪"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, localRow(dialog, older))));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityEditorBody"), true));
    scene.item(QStringLiteral("dutyCommunityEditorBody"), true)->setProperty(
        "text", QString(QChar(0x200B)) + QLatin1Char('\n') + QChar(0x2060));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("edit"));
    QCOMPARE(scene.item(QStringLiteral("dutyCommunityEditorBodyProblem"), true)->property("text").toString(), s("请填写正文"));
    dialog->setProperty("mode", QStringLiteral("view"));
}

class DutyCommunityInteractionTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void submissionLeavesOutWhatTheLibraryCannotTake();
    void invisibleCharactersAreNamedByFieldAndRemovedOnRequest();
    void submissionShowsEachRefusedEntryAndGoesOnWithoutThem();
    void anEditedCopyIsSubmittedAsAPersonalVersion();
    void aPersonalCopyDoesNotHideTheOriginalInstall();
    void aBusyCollectorKeepsWhatWasTyped();
    void lateSavesLeaveTheSubmissionPaneAndTheTab();
    void favoriteStarIsLucideAndFilledWhenChosen();
    void theStarSparksOnlyOnceTheFavouriteIsSaved();
    void keyboardFocusSurvivesARailToggle();
    void aClickOnTheShownRangeLeavesTheSearchBoxItsKeys();
    void sentencesReadAsSentences();
    void aNewOrderSlidesTheRowsOnlyWithMotion();
    void aReminderIsNamedByItsTextAndFoldsUnderItsDuty();
    void communityMockAnswersAsTheCollectorDoes();
};

void DutyCommunityInteractionTests::initTestCase()
{
    registerSceneQmlTypes();
}

// R2b-1 / R2b-2: a macro of 16 lines and a title with a zero-width character are named before the
// click, each with its reason, and left out of what is sent; the rest goes. An edited copy of an
// entry another account published is held back only while signed in to a different account; signed
// out it is sent with a note that only its publisher's revision is taken (the Collector lets it
// through, the publisher decides), and a copy whose source names no publisher is never held back
// (RV-QML L-3). Signed in as that entry's publisher, the copy is a revision.
void DutyCommunityInteractionTests::submissionLeavesOutWhatTheLibraryCannotTake()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QVERIFY(submission);
    QVariantList rows = qmlList(dialog->property("localRows"));
    const auto contentKey = QStringLiteral("content");
    const auto idOf = [&](int index) { return qmlMap(qmlMap(rows.at(index)).value(contentKey)).value(QStringLiteral("id")).toString(); };
    const auto change = [&](int index, const char *key, const QVariant &value) {
        QVariantMap row = qmlMap(rows.at(index));
        QVariantMap content = qmlMap(row.value(contentKey));
        content.insert(QString::fromLatin1(key), value);
        row.insert(contentKey, content);
        rows.replace(index, row);
    };
    // Row 0: installed from first-author's entry (same ID), then edited.
    QVariantMap upstream = qmlMap(qmlMap(rows.at(0)).value(contentKey));
    upstream.insert(QStringLiteral("author"), QVariantMap{{QStringLiteral("login"), QStringLiteral("first-author")},
                                                          {QStringLiteral("id"), 300}});
    upstream.insert(QStringLiteral("license"), QStringLiteral("CC-BY-4.0"));
    upstream.insert(QStringLiteral("revision"), 1);
    QVariantMap installed = qmlMap(rows.at(0));
    installed.insert(QStringLiteral("upstream"), upstream);
    rows.replace(0, installed);
    change(0, "body", QStringLiteral("/p edited here"));
    // Row 3: installed from an entry that names no publisher, then edited.
    QVariantMap anonymous = qmlMap(qmlMap(rows.at(3)).value(contentKey));
    anonymous.insert(QStringLiteral("license"), QStringLiteral("CC-BY-4.0"));
    anonymous.insert(QStringLiteral("revision"), 1);
    QVariantMap installedAnonymous = qmlMap(rows.at(3));
    installedAnonymous.insert(QStringLiteral("upstream"), anonymous);
    rows.replace(3, installedAnonymous);
    change(3, "body", QStringLiteral("/p mine now"));
    QStringList sixteen;
    for (int line = 0; line < 16; ++line) sixteen << QStringLiteral("/p line %1").arg(line);
    change(2, "body", sixteen.join(u'\n'));
    change(4, "title", QStringLiteral("Hidden") + QChar(0x200B));
    dialog->setProperty("localRows", rows);

    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows",
                                      Q_ARG(QVariant, QVariant(QStringList{idOf(0), idOf(2), idOf(3), idOf(4)}))));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    const auto planned = [&](const char *part, int index) {
        return qmlMap(qmlMap(qmlMap(submission->property("plan")).value(QString::fromLatin1(part))).value(idOf(index)));
    };
    const auto kindOf = [&](int index) { return planned("problems", index).value(QStringLiteral("kind")).toString(); };
    QCOMPARE(kindOf(0), QString());
    QCOMPARE(kindOf(2), QStringLiteral("lines"));
    QCOMPARE(kindOf(4), QStringLiteral("characters"));
    // The sentence names the field that holds the character, and only that one.
    const QString characters = planned("problems", 4).value(QStringLiteral("text")).toString();
    QVERIFY2(characters.startsWith(QString::fromUtf8("标题里有")) && !characters.contains(QString::fromUtf8("正文")),
             qPrintable(characters));
    const QString note = planned("notices", 0).value(QStringLiteral("text")).toString();
    QVERIFY2(note.contains(QStringLiteral("@first-author")) && note.contains(QString::fromUtf8("登录")), qPrintable(note));
    QVERIFY(planned("notices", 3).isEmpty());
    QCOMPARE(rowIds(submission->property("submittable")), (QStringList{idOf(0), idOf(3)}));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunitySaveAsPersonal"), true));
    QVERIFY(scene.item(QStringLiteral("dutyCommunitySubmissionNotice"), true));
    QVERIFY(scene.item(QStringLiteral("dutyCommunitySubmissionProblem"), true));
    QVERIFY(scene.item(QStringLiteral("dutyCommunityRemoveRefusedCharacters"), true));

    // Signed in to another account, the copy is held back; as first-author it is that account's
    // own revision.
    auto *auth = dialog->property("authorization").value<QObject *>();
    QVERIFY(auth);
    auth->setProperty("account", QVariantMap{{QStringLiteral("id"), 301}, {QStringLiteral("login"), QStringLiteral("someone-else")}});
    QTRY_COMPARE(kindOf(0), QStringLiteral("author"));
    QVERIFY(planned("problems", 0).value(QStringLiteral("text")).toString().contains(QStringLiteral("@first-author")));
    QCOMPARE(rowIds(submission->property("submittable")), QStringList{idOf(3)});
    auth->setProperty("account", QVariantMap{{QStringLiteral("id"), 300}, {QStringLiteral("login"), QStringLiteral("first-author")}});
    QTRY_COMPARE(rowIds(submission->property("submittable")), (QStringList{idOf(0), idOf(3)}));
    QVERIFY(planned("notices", 0).isEmpty());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// RV-QML L-2: a character the library refuses in a field the form does not show (here a tag) is
// named with the field, and 删去看不见的字符 saves the entry without them; it is then sent. The
// entry is one published before the newer character rule, its title holding U+200D.
void DutyCommunityInteractionTests::invisibleCharactersAreNamedByFieldAndRemovedOnRequest()
{
    Scene scene;
    scene.backend.setCommunityLibraryFetched(true);
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QVERIFY(submission);
    const QString older = QStringLiteral("00000000-0000-4000-8000-000000000106");
    QCOMPARE(askCommunity(scene, {{QStringLiteral("id"), older}}, QStringLiteral("install")).value(QStringLiteral("status")).toString(),
             QStringLiteral("installed"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadLocal"));
    QTRY_VERIFY(!localRow(dialog, older).isEmpty());
    QVariantList rows = qmlList(dialog->property("localRows"));
    for (qsizetype index = 0; index < rows.size(); ++index) {
        QVariantMap row = qmlMap(rows.at(index));
        QVariantMap content = qmlMap(row.value(QStringLiteral("content")));
        if (content.value(QStringLiteral("id")).toString() != older) continue;
        content.insert(QStringLiteral("tags"), QStringList{QString::fromUtf8("开场") + QChar(0x200B)});
        row.insert(QStringLiteral("content"), content);
        rows.replace(index, row);
    }
    dialog->setProperty("localRows", rows);

    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QVariant(QStringList{older}))));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    const QVariantMap problem = qmlMap(qmlMap(qmlMap(submission->property("plan")).value(QStringLiteral("problems"))).value(older));
    QCOMPARE(problem.value(QStringLiteral("kind")).toString(), QStringLiteral("characters"));
    QVERIFY2(problem.value(QStringLiteral("text")).toString().startsWith(QString::fromUtf8("标题、标签里有")),
             qPrintable(problem.value(QStringLiteral("text")).toString()));
    QVERIFY(rowIds(submission->property("submittable")).isEmpty());

    QVERIFY(scene.click(QStringLiteral("dutyCommunityRemoveRefusedCharacters")));
    QTRY_COMPARE(rowIds(submission->property("submittable")), QStringList{older});
    const QVariantMap saved = qmlMap(localRow(dialog, older).value(QStringLiteral("content")));
    QVERIFY(!saved.value(QStringLiteral("title")).toString().contains(QChar(0x200D)));
    QCOMPARE(qmlList(saved.value(QStringLiteral("tags"))), QVariantList{QString::fromUtf8("开场")});
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// R2b-1 / F4: the Collector answers items_refused naming entries; each gets its sentence (from the
// catalogue key), nothing is copied, consent is withdrawn, and 不投这几项，继续投稿 leaves them out
// while the rest of the selection stays.
void DutyCommunityInteractionTests::submissionShowsEachRefusedEntryAndGoesOnWithoutThem()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QVERIFY(submission);
    const QStringList ids = rowIds(dialog->property("localRows"));
    const QString &refusedId = ids.at(3);
    const QString title = qmlMap(localRow(dialog, refusedId).value(QStringLiteral("content"))).value(QStringLiteral("title")).toString();
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QVariant(QStringList{ids.at(2), refusedId}))));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    scene.backend.holdCommunitySubmission = true;
    auto *consent = scene.item(QStringLiteral("dutyCommunityConsent"), true);
    QVERIFY(consent);
    consent->setProperty("checked", true);
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySubmitBrowser")));
    QTRY_COMPARE(scene.backend.pendingCommunitySubmissions.size(), 1);

    const QVariantMap args{{QStringLiteral("title"), title}};
    const QJsonObject ref{{QStringLiteral("key"), QStringLiteral("community.submission.entry_invalid")},
                          {QStringLiteral("args"), QJsonObject{{QStringLiteral("title"), title}}}};
    const QString fallback = QStringLiteral("fallback sentence");
    scene.backend.pendingCommunitySubmissions.first()->succeed({
        {QStringLiteral("status"), QStringLiteral("items_refused")},
        {QStringLiteral("items"), QJsonArray{QJsonObject{{QStringLiteral("id"), refusedId}, {QStringLiteral("title"), title},
                                                         {QStringLiteral("problem"), QStringLiteral("invalid_body")},
                                                         {QStringLiteral("message"), fallback},
                                                         {QStringLiteral("message_ref"), ref}}}}});
    QTRY_VERIFY(submission->property("hasRefused").toBool());
    const QString expected = mr::collector_text::knows(QStringLiteral("community.submission.entry_invalid"))
        ? mr::collector_text::chinese(mr::collector_text::textRef("community.submission.entry_invalid", args)) : fallback;
    QCOMPARE(qmlMap(submission->property("refused")).value(refusedId).toString(), expected);
    QVERIFY(visibleText(scene.item(QStringLiteral("dutyCommunitySubmission"), true), expected));
    QVERIFY(!consent->property("checked").toBool());
    QVERIFY(!submission->property("canSubmit").toBool());
    QVERIFY(!submission->property("copied").toBool());
    QCOMPARE(rowIds(submission->property("selected")), (QStringList{ids.at(2), refusedId}));

    QVERIFY(scene.click(QStringLiteral("dutyCommunityLeaveOutRefused")));
    QTRY_VERIFY(!submission->property("hasRefused").toBool());
    QCOMPARE(rowIds(submission->property("submittable")), QStringList{ids.at(2)});
    QCOMPARE(rowIds(submission->property("selected")), (QStringList{ids.at(2), refusedId}));
    consent->setProperty("checked", true);
    QTRY_VERIFY(submission->property("canSubmit").toBool());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// R2b-1: 另存个人版本 in the pane forks the edited copy and starts the submission again with the copy,
// which the library takes as a new entry.
void DutyCommunityInteractionTests::anEditedCopyIsSubmittedAsAPersonalVersion()
{
    Scene scene;
    scene.backend.setCommunityLibraryFetched(true);
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QObject *submission = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySubmission"));
    QVERIFY(submission);
    QCOMPARE(askCommunity(scene, {{QStringLiteral("id"), submittedId()}}, QStringLiteral("install")).value(QStringLiteral("status")).toString(),
             QStringLiteral("installed"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadLocal"));
    QTRY_VERIFY(!localRow(dialog, submittedId()).isEmpty());
    const QVariantMap row = localRow(dialog, submittedId());
    QJsonObject edited = QJsonObject::fromVariantMap(qmlMap(row.value(QStringLiteral("content"))));
    edited.insert(QStringLiteral("body"), QStringLiteral("/p my own words"));
    QCOMPARE(askCommunity(scene, {{QStringLiteral("content"), edited}, {QStringLiteral("revision"), row.value(QStringLiteral("revision")).toInt()},
                                  {QStringLiteral("position"), 0}, {QStringLiteral("favorite"), false}},
                          QStringLiteral("save")).value(QStringLiteral("status")).toString(), QStringLiteral("saved"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadLocal"));
    QTRY_COMPARE(localRow(dialog, submittedId()).value(QStringLiteral("revision")).toInt(), row.value(QStringLiteral("revision")).toInt() + 1);

    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QVariant(QStringList{submittedId()}))));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    // Signed out, the copy would be sent, with the note that only its publisher's revision is taken.
    QCOMPARE(rowIds(submission->property("submittable")), QStringList{submittedId()});
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunitySubmissionNotice"), true));
    QVERIFY(scene.click(QStringLiteral("dutyCommunitySaveAsPersonal")));
    QTRY_VERIFY(!rowIds(submission->property("selected")).contains(submittedId()));
    const QStringList copy = rowIds(submission->property("selected"));
    QCOMPARE(copy.size(), 1);
    QCOMPARE(rowIds(submission->property("submittable")), copy);
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunityInteractionTests::aPersonalCopyDoesNotHideTheOriginalInstall()
{
    Scene scene;
    scene.backend.setCommunityLibraryFetched(true);
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const QString fork = QStringLiteral("10000000-0000-4000-8000-000000000109");
    const QJsonObject source{{QStringLiteral("id"), submittedId()}};
    QCOMPARE(askCommunity(scene, source, QStringLiteral("install")).value("status").toString(), QStringLiteral("installed"));
    QJsonObject copy = source;
    copy.insert(QStringLiteral("local_id"), fork);
    copy.insert(QStringLiteral("revision"), 1);
    QCOMPARE(askCommunity(scene, copy, QStringLiteral("fork")).value("status").toString(), QStringLiteral("saved"));
    QJsonObject removal = source;
    removal.insert(QStringLiteral("revision"), 1);
    QCOMPARE(askCommunity(scene, removal, QStringLiteral("delete")).value("status").toString(), QStringLiteral("deleted"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadLocal"));
    QTRY_VERIFY(!localRow(dialog, fork).isEmpty());
    QVariant installed;
    QVERIFY(QMetaObject::invokeMethod(dialog, "isInstalled", Q_RETURN_ARG(QVariant, installed),
                                      Q_ARG(QVariant, QVariant(submittedId()))));
    QVERIFY(!installed.toBool());
    QVERIFY(QMetaObject::invokeMethod(dialog, "installAll", Q_ARG(QVariant, QVariant(QStringList{submittedId()}))));
    QTRY_VERIFY(!localRow(dialog, submittedId()).isEmpty());
    QVERIFY(!localRow(dialog, fork).isEmpty());
}

// ERR_DB_BUSY with ipc.same_kind_busy: the Collector did nothing. The refused save comes back to the
// form as typed, the sentence says to try again and that nothing is lost, and a GitHub sign-in in
// progress keeps polling instead of being dropped.
void DutyCommunityInteractionTests::aBusyCollectorKeepsWhatWasTyped()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QObject *service = dialog->property("service").value<QObject *>();
    QVERIFY(service);
    const QString busy = QStringLiteral("上一次同样的操作还没有完成，请稍后再试。");
    const QVariantMap busyResult{{QStringLiteral("error_code"), QStringLiteral("ERR_DB_BUSY")}};
    scene.backend.heldCommunityAction = QStringLiteral("save");
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, qmlList(dialog->property("localRows")).constFirst())));
    const auto titleField = [&] { return scene.item(QStringLiteral("dutyCommunityEditorTitle"), true); };
    QTRY_VERIFY(titleField());
    titleField()->setProperty("text", QStringLiteral("还没保存的标题"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
    QVERIFY(QMetaObject::invokeMethod(service, "answered", Q_ARG(int, dialog->property("serial").toInt()),
                                      Q_ARG(QVariantMap, busyResult), Q_ARG(QString, busy)));
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("edit"));
    QCOMPARE(titleField()->property("text").toString(), QStringLiteral("还没保存的标题"));
    QObject *editor = dialog->findChild<QObject *>(QStringLiteral("dutyCommunityEditor"));
    QVERIFY(editor);
    const QString refusal = editor->property("refusal").toString();
    QVERIFY2(refusal.startsWith(busy) && refusal.contains(QStringLiteral("都还在")), qPrintable(refusal));
    QVERIFY(dialog->property("note").toString().contains(QStringLiteral("都还在")));
    dialog->setProperty("mode", QStringLiteral("view"));

    auto *auth = dialog->property("authorization").value<QObject *>();
    QVERIFY(auth);
    auth->setProperty("authorizing", true);
    auth->setProperty("code", QStringLiteral("USER-1"));
    QVERIFY(QMetaObject::invokeMethod(auth, "auth", Q_ARG(QVariant, QStringLiteral("poll"))));
    QVERIFY(QMetaObject::invokeMethod(service, "answered", Q_ARG(int, dialog->property("serial").toInt()),
                                      Q_ARG(QVariantMap, busyResult), Q_ARG(QString, busy)));
    QVERIFY(auth->property("authorizing").toBool());
    QCOMPARE(auth->property("code").toString(), QStringLiteral("USER-1"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// R2a-1: a save answered after the player opened the submission pane, or went to 共享库, does not
// pull them back to the saved entry.
void DutyCommunityInteractionTests::lateSavesLeaveTheSubmissionPaneAndTheTab()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const QStringList ids = rowIds(dialog->property("localRows"));
    scene.backend.heldCommunityAction = QStringLiteral("save");
    const auto saveFirst = [&] {
        scene.backend.heldCommunityReply = nullptr;
        QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, qmlList(dialog->property("localRows")).constFirst())));
        QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
        QTRY_VERIFY(scene.backend.heldCommunityReply);
    };
    const QJsonObject saved{{QStringLiteral("status"), QStringLiteral("saved")}};

    saveFirst();
    QVERIFY(QMetaObject::invokeMethod(dialog, "submitRows", Q_ARG(QVariant, QVariant(QStringList{ids.at(2)}))));
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    scene.backend.heldCommunityReply->succeed(saved);
    QTest::qWait(50);
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("submit"));
    QCOMPARE(dialog->property("tab").toString(), QStringLiteral("local"));

    dialog->setProperty("mode", QStringLiteral("view"));
    saveFirst();
    dialog->setProperty("tab", QStringLiteral("public"));
    scene.backend.heldCommunityReply->succeed(saved);
    QTest::qWait(50);
    QCOMPARE(dialog->property("tab").toString(), QStringLiteral("public"));
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// 收藏 uses Lucide's star (owner, 2026-11-27), outlined until the entry is collected and then
// filled in yellow, on the row and on the detail's button, which says 收藏 / 已收藏.
void DutyCommunityInteractionTests::favoriteStarIsLucideAndFilledWhenChosen()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVariantMap first;
    const QVariantList rows = qmlList(dialog->property("localRows"));
    for (const QVariant &row : rows)
        if (first.isEmpty() && !row.toMap().value(QStringLiteral("favorite")).toBool()) first = row.toMap();
    QVERIFY(!first.isEmpty());
    const QString id = qmlMap(first.value(QStringLiteral("content"))).value(QStringLiteral("id")).toString();
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, id)));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityDetailFavorite"), true));
    QQuickItem *button = scene.item(QStringLiteral("dutyCommunityDetailFavorite"), true);
    const auto icon = [&] { return button->findChild<QQuickItem *>(QStringLiteral("buttonIcon")); };
    QCOMPARE(button->property("iconName").toString(), QStringLiteral("star"));
    QCOMPARE(button->property("text").toString(), s("收藏"));
    QVERIFY2(svgOf(icon()).contains(QStringLiteral("fill=\"none\"")), qPrintable(svgOf(icon())));
    // The row's star shows on hover, on the open row and once collected. The rows are rebuilt
    // when the list answers, so they are looked up again each time.
    const auto stars = [&](bool filled) {
        QList<QQuickItem *> found;
        collectVisible(scene.mainWindow()->contentItem(), QStringLiteral("dutyCommunityRowStarButton"), found);
        int n = 0;
        for (const QQuickItem *star : std::as_const(found)) {
            const QString svg = svgOf(star->findChild<QQuickItem *>(QStringLiteral("buttonIcon")));
            n += svg.contains(QStringLiteral("M11.525 2.295")) && svg.contains(QStringLiteral("fill=\"none\"")) != filled;
        }
        return n;
    };
    QTRY_VERIFY(stars(false) >= 1);
    const int filledBefore = stars(true);

    QVERIFY(QMetaObject::invokeMethod(dialog, "toggleFavorite", Q_ARG(QVariant, first)));
    QTRY_COMPARE(button->property("text").toString(), s("已收藏"));
    QVERIFY(button->property("iconFilled").toBool());
    const QString yellow = button->property("iconColor").value<QColor>().name(QColor::HexRgb);
    QTRY_VERIFY2(svgOf(icon()).contains(QStringLiteral("fill=\"") + yellow + u'"'), qPrintable(svgOf(icon())));
    QTRY_COMPARE(stars(true), filledBefore + 1);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// R2a-2: the star sparks once the favourite is saved and the list shows it, never at the click, and
// not at all when the save is refused.
void DutyCommunityInteractionTests::theStarSparksOnlyOnceTheFavouriteIsSaved()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QObject *burst = scene.root->findChild<QObject *>(QStringLiteral("dutyCommunityRowStarBurst"));
    QVERIFY(burst);
    const auto clickPlainStar = [&] {
        const QVariantList rows = qmlList(dialog->property("localRows"));
        for (const QVariant &row : rows) {
            if (qmlMap(row).value(QStringLiteral("favorite")).toBool()) continue;
            QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, qmlMap(qmlMap(row).value(QStringLiteral("content"))).value(QStringLiteral("id"))));
            QList<QQuickItem *> stars;
            if (!QTest::qWaitFor([&] {
                    stars.clear();
                    collectVisible(scene.mainWindow()->contentItem(), QStringLiteral("dutyCommunityRowStarButton"), stars);
                    stars.removeIf([](QQuickItem *star) { return star->property("on").toBool(); });
                    return !stars.isEmpty();
                }, 2000)) return false;
            return QMetaObject::invokeMethod(stars.first(), "click");
        }
        return false;
    };

    scene.backend.heldCommunityAction = QStringLiteral("save");
    QVERIFY(clickPlainStar());
    QTRY_VERIFY(scene.backend.heldCommunityReply);
    QCOMPARE(burst->property("bursts").toInt(), 0);
    scene.backend.heldCommunityReply->succeed({{QStringLiteral("status"), QStringLiteral("local_conflict")}});
    QTRY_VERIFY(!dialog->property("favoriteBusy").toBool());
    QTest::qWait(50);
    QCOMPARE(burst->property("bursts").toInt(), 0);

    scene.backend.heldCommunityAction.clear();
    QVERIFY(clickPlainStar());
    QTRY_COMPARE(burst->property("bursts").toInt(), 1);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// R2a-3: a category caret toggled from the keyboard rebuilds the rail; the focus stays on the
// caret of that category instead of being dropped with the destroyed row.
void DutyCommunityInteractionTests::keyboardFocusSurvivesARailToggle()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QQuickItem *caret = nullptr;
    const auto findCaret = [&] {
        caret = scene.item(QStringLiteral("dutyCommunityScopeCaret"), true);
        return caret != nullptr;
    };
    QTRY_VERIFY(findCaret());
    // Active focus and the key press need the main window to be the active one.
    QVERIFY(activateMainWindow(scene));
    QObject *alert = scene.root->findChild<QObject *>(QStringLiteral("automaticRecordingAlert"));
    caret->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(caret->hasActiveFocus());
    const QVariantMap openBefore = qmlMap(dialog->property("railOpen"));
    QTest::keyClick(scene.mainWindow(), Qt::Key_Space);
    // The category opened (the rail was rebuilt) and the keyboard is on a caret again.
    QTRY_VERIFY(qmlMap(dialog->property("railOpen")) != openBefore);
    QTRY_VERIFY(scene.mainWindow()->activeFocusItem()
                && scene.mainWindow()->activeFocusItem()->objectName() == QStringLiteral("dutyCommunityScopeCaret"));
    QVERIFY(!alert->property("visible").toBool());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// RV-QML L-1: a click on the range already shown rebuilds nothing. The focus it kept is used up
// with the click, so typing in 找副本 afterwards, which rebuilds the rail with that duty still in
// it, leaves the keys in the search box.
void DutyCommunityInteractionTests::aClickOnTheShownRangeLeavesTheSearchBoxItsKeys()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVERIFY(activateMainWindow(scene));
    // The rail's row of `key`, or of the first duty when `key` is empty.
    const auto dutyPick = [&](const QString &key) -> QQuickItem * {
        QList<QQuickItem *> picks;
        collectVisible(scene.mainWindow()->contentItem(), QStringLiteral("dutyCommunityScope"), picks);
        for (QQuickItem *pick : std::as_const(picks)) {
            const QString entryKey = pick->parentItem() ? pick->parentItem()->property("entryKey").toString() : QString();
            if (key.isEmpty() ? entryKey.startsWith(QStringLiteral("d:")) && entryKey != QStringLiteral("d:0") : entryKey == key)
                return pick;
        }
        return nullptr;
    };
    QQuickItem *pick = nullptr;
    const auto findPick = [&](const QString &pickKey) {
        pick = dutyPick(pickKey);
        return pick != nullptr;
    };
    QTRY_VERIFY(findPick(QString()));
    const QString key = pick->parentItem()->property("entryKey").toString();
    const QString label = qmlMap(pick->parentItem()->property("entry")).value(QStringLiteral("label")).toString();
    QVERIFY(!label.isEmpty());
    QVERIFY(QMetaObject::invokeMethod(dialog, "pickScope", Q_ARG(QVariant, key)));
    QTRY_COMPARE(dialog->property("activeScope").toString(), key);
    QTRY_VERIFY(findPick(key) && pick->width() > 0);
    QTest::mouseClick(scene.mainWindow(), Qt::LeftButton, Qt::NoModifier,
                      pick->mapToScene(pick->boundingRect().center()).toPoint());
    QTRY_VERIFY(pick->hasActiveFocus());
    QTest::qWait(50);

    QQuickItem *find = scene.item(QStringLiteral("dutyCommunityFindDuty"), true);
    QVERIFY(find);
    find->forceActiveFocus(Qt::MouseFocusReason);
    QTRY_VERIFY(find->hasActiveFocus());
    // What typing the duty's name does.
    dialog->setProperty("railQuery", label);
    QTest::qWait(80);
    QVERIFY(dutyPick(key));
    QQuickItem *focused = scene.mainWindow()->activeFocusItem();
    QVERIFY2(find->hasActiveFocus(), qPrintable(focused ? focused->objectName() : QString()));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// R2a-4 and R2b-2: the list's count is one plain label, not glyphs rolling one by one, and a
// refused field reads as a reason, never as a code.
void DutyCommunityInteractionTests::sentencesReadAsSentences()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QQuickItem *count = scene.item(QStringLiteral("dutyCommunityCount"), true);
    QVERIFY(count);
    QVERIFY(count->inherits("QQuickText"));
    const auto status = [&](const char *code) {
        QVariant out;
        QMetaObject::invokeMethod(dialog, "statusText", Q_RETURN_ARG(QVariant, out), Q_ARG(QVariant, QString::fromLatin1(code)));
        return out.toString();
    };
    QVERIFY(status("invalid_title").contains(QStringLiteral("特殊字符")));
    for (const char *code : {"invalid_boss", "invalid_phase", "invalid_tags", "invalid_source", "items_refused"})
        QVERIFY2(!status(code).contains(QLatin1Char('(')), code);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// R2a-7: a change of order alone slides the rows in view to their new places (MotionReorder), and
// under reduced motion nothing moves.
void DutyCommunityInteractionTests::aNewOrderSlidesTheRowsOnlyWithMotion()
{
    for (const bool reduceMotion : {false, true}) {
        Scene scene;
        QVERIFY2(scene.create(QStringLiteral("harendotes"), true, true, reduceMotion), qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.mainWindow()));
        QTRY_VERIFY(scene.item(QStringLiteral("dashboardDutyCommunity"), true));
        QVERIFY(scene.click(QStringLiteral("dashboardDutyCommunity")));
        QObject *dialog = scene.root->findChild<QObject *>(QStringLiteral("dutyCommunityDialog"));
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("visible").toBool() && rowIds(dialog->property("localRows")).size() >= 5);
        QMetaObject::invokeMethod(dialog, "pickScope", Q_ARG(QVariant, QStringLiteral("all")));
        openListGroups(dialog);
        QQuickItem *rows = scene.item(QStringLiteral("dutyCommunityRows"), true);
        QVERIFY(rows);
        // The list records that it now shows 全部 (the dialog had followed the game to 当前副本).
        // It read its range from bindings that the store's listEntriesChanged could outrun, kept
        // 当前副本 and took the re-sort below for a new list. A new range together with a new
        // order is a new list, which starts at the top rather than sliding.
        QTRY_VERIFY(rows->property("shownOrderless").toString().startsWith(QStringLiteral("local|all|"))
                    && rows->property("shownSort").toString() == QStringLiteral("updated"));
        // 全部 groups the entries by duty (owner, 2026-12-06): once used, the 通用 reminder sorts
        // above the 通用 macro by 最近用过, so rows move inside a group.
        const QStringList before = rowIds(dialog->property("scopeRows"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "markUsed",
                                          Q_ARG(QVariant, QStringLiteral("00000000-0000-4000-8000-000000000004"))));
        QVERIFY(QMetaObject::invokeMethod(dialog, "setSort", Q_ARG(QVariant, QStringLiteral("used"))));
        QTRY_VERIFY(rowIds(dialog->property("scopeRows")) != before);
        QTRY_COMPARE(rows->property("shownSort").toString(), QStringLiteral("used"));
        if (reduceMotion)
            QCOMPARE(rows->property("slidRows").toInt(), 0);
        else
            QTRY_VERIFY(rows->property("slidRows").toInt() > 0);
        QVERIFY(QMetaObject::invokeMethod(dialog, "setSort", Q_ARG(QVariant, QStringLiteral("updated"))));
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }
}

// A reminder has no title of its own (owner, 2026-12-06): 全部 folds it under its duty's heading,
// which tallies the kinds it holds; its row starts with its text, the detail is headed by where it
// applies, the form has no title field and stores the first sentence, and 从提醒生成宏 names the
// macro after that sentence. Choosing an entry opens the heading it is folded under.
void DutyCommunityInteractionTests::aReminderIsNamedByItsTextAndFoldsUnderItsDuty()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const QString reminderId = QStringLiteral("00000000-0000-4000-8000-000000000002");
    const auto heads = [&] {
        QList<QVariantMap> out;
        const QVariantList entries = qmlList(dialog->property("listEntries"));
        for (const QVariant &value : entries)
            if (value.toMap().value(QStringLiteral("kind")).toString() == QLatin1String("head")) out << value.toMap();
        return out;
    };
    // The mock duty holds one macro and one reminder, duty 4 one macro, 通用 one of each.
    QTRY_COMPARE(heads().size(), 3);
    QVERIFY(!heads().at(0).value(QStringLiteral("open")).toBool() && !heads().at(1).value(QStringLiteral("open")).toBool());
    QVERIFY(heads().at(2).value(QStringLiteral("open")).toBool());
    QVariant tally;
    QVERIFY(QMetaObject::invokeMethod(dialog, "kindCounts", Q_RETURN_ARG(QVariant, tally), Q_ARG(QVariant, 1), Q_ARG(QVariant, 1)));
    QCOMPARE(tally.toString(), s("1 个提醒 · 1 个宏"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "kindCounts", Q_RETURN_ARG(QVariant, tally), Q_ARG(QVariant, 0), Q_ARG(QVariant, 1)));
    QCOMPARE(tally.toString(), s("1 个宏"));
    QTRY_VERIFY(visibleText(scene.mainWindow()->contentItem(), s("1 个提醒 · 1 个宏")));

    const auto reminderDuty = [&] {
        const QList<QVariantMap> headRows = heads();
        for (const QVariantMap &head : headRows)
            if (head.value(QStringLiteral("key")).toString().startsWith(QLatin1String("all/d:"))
                && head.value(QStringLiteral("reminders")).toInt() == 1)
                return head;
        return QVariantMap();
    };
    QVERIFY(!reminderDuty().isEmpty() && !reminderDuty().value(QStringLiteral("open")).toBool());
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, reminderId)));
    QTRY_VERIFY(reminderDuty().value(QStringLiteral("open")).toBool());
    // A shut heading a search opened stays open once the search is cleared, so the entry chosen in
    // it keeps its row (audit 2026-12-06, R2a-2). 等动画 is duty 4's macro.
    const QString macroId = QStringLiteral("00000000-0000-4000-8000-000000000005");
    const auto listed = [&](const QString &id) {
        const QVariantList entries = qmlList(dialog->property("listEntries"));
        return std::ranges::any_of(entries, [&id](const QVariant &value) {
            return value.toMap().value(QStringLiteral("row")).toMap().value(QStringLiteral("content")).toMap()
                       .value(QStringLiteral("id")).toString() == id;
        });
    };
    QVERIFY(!listed(macroId));
    dialog->setProperty("query", s("动画"));
    QTRY_VERIFY(listed(macroId));
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, macroId)));
    dialog->setProperty("query", QString());
    QTRY_VERIFY(!dialog->property("filterActive").toBool());
    QVERIFY(listed(macroId));
    QCOMPARE(dialog->property("currentId").toString(), macroId);
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, reminderId)));
    QTRY_VERIFY(visibleText(scene.mainWindow()->contentItem(), s("转场读条时全员靠近场地中央，等分摊结束再散开。")));
    QVERIFY(!visibleText(scene.mainWindow()->contentItem(), s("尾王转场记得集合")));
    const QVariantMap content = qmlMap(localRow(dialog, reminderId).value(QStringLiteral("content")));
    QVariant heading;
    QVERIFY(QMetaObject::invokeMethod(dialog, "reminderHeading", Q_RETURN_ARG(QVariant, heading), Q_ARG(QVariant, content)));
    QVERIFY(heading.toString().endsWith(s(" · 尾王 · 转场")));
    QTRY_COMPARE(scene.item(QStringLiteral("dutyCommunityDetailTitle"), true)->property("text").toString(), heading.toString());

    // 从提醒生成宏 names the macro after the reminder's first sentence.
    QVERIFY(QMetaObject::invokeMethod(dialog, "editNew", Q_ARG(QVariant, QStringLiteral("macro")), Q_ARG(QVariant, content)));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityEditorTitle"), true));
    QCOMPARE(scene.item(QStringLiteral("dutyCommunityEditorTitle"), true)->property("text").toString(),
             s("转场读条时全员靠近场地中央，等分摊结束再散开"));

    // The reminder's form has no title field; saving stores the first sentence.
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, localRow(dialog, reminderId))));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityEditorBody"), true));
    QVERIFY(!scene.item(QStringLiteral("dutyCommunityEditorTitle"), true));
    const QString body = s("先拉到墙边！踩到会眩晕4s。\n第二行");
    scene.item(QStringLiteral("dutyCommunityEditorBody"), true)->setProperty("text", body);
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QTRY_COMPARE(qmlMap(localRow(dialog, reminderId).value(QStringLiteral("content"))).value(QStringLiteral("title")).toString(),
                 s("先拉到墙边"));

    // A status it names is drawn with the game's icon in front; the icon is never text, so a
    // copied selection is the reminder as written. Only where an icon is at hand: a build without
    // the game art (MR_BUNDLE_GAME_ICONS off) has none of its own (audit 2026-12-06, J-3a).
    const QString stun = QStringLiteral("statuses/icon_215004.png");
    QVariant marks;
    QVERIFY(QMetaObject::invokeMethod(dialog, "statusMarks", Q_RETURN_ARG(QVariant, marks),
                                      Q_ARG(QVariant, QStringLiteral("zh-Hans"))));
    const bool icons = !qmlList(marks).isEmpty();
    QQuickItem *shown = nullptr;
    const auto findShown = [&] {
        shown = scene.item(QStringLiteral("dutyCommunityReminderBody"), true);
        return shown != nullptr;
    };
    QTRY_VERIFY(findShown() && shown->property("text").toString().contains(stun) == icons);
    // The list's one line, cut with an ellipsis when long, keeps the plain text.
    QTRY_VERIFY(visibleText(scene.mainWindow()->contentItem(), s("先拉到墙边！踩到会眩晕4s。")));
    QVERIFY(activateMainWindow(scene));
    shown->forceActiveFocus();
    QVERIFY(QMetaObject::invokeMethod(shown, "selectAll"));
    QTest::keySequence(scene.mainWindow(), QKeySequence::Copy);
    QTRY_COMPARE(QGuiApplication::clipboard()->text(), body);

    // A tab or a zero-width space in the first sentence stays out of the title, which the
    // Collector would refuse there.
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, localRow(dialog, reminderId))));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityEditorBody"), true));
    scene.item(QStringLiteral("dutyCommunityEditorBody"), true)->setProperty(
        "text", s("注意\t\t分摊") + QChar(0x200B) + s("就好。第二句"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QTRY_COMPARE(titleOf(dialog, reminderId), s("注意 分摊就好"));

    verifyEverySaveDerivesTheReminderTitle(scene, dialog);
    if (QTest::currentTestFailed())
        return;

    // スタン is the status, スタンス (a tank stance) is not.
    QVariant marked;
    const QVariant japanese = QVariantMap{{QStringLiteral("language"), QStringLiteral("ja")}};
    QVERIFY(QMetaObject::invokeMethod(dialog, "reminderText", Q_RETURN_ARG(QVariant, marked),
                                      Q_ARG(QVariant, japanese),
                                      Q_ARG(QVariant, s("タンクスタンスを入れて、スタンに注意")),
                                      Q_ARG(QVariant, 13), Q_ARG(QVariant, false), Q_ARG(QVariant, false)));
    QCOMPARE(marked.toString().count(stun), icons ? 1 : 0);
    QVERIFY(marked.toString().contains(s("スタンスを")));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// The mock answers the local actions as the Collector's CommunityWorkspace does, so the dialog's
// refusal paths can be reached in these suites (audit 2026-11-26 R2-7).
void DutyCommunityInteractionTests::communityMockAnswersAsTheCollectorDoes()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    // Under `requestId` when one is given, as the Collector keys a change.
    const auto askAs = [&](QJsonObject payload, const QString &action, const QString &requestId) {
        payload.insert(QStringLiteral("action"), action);
        QVariantMap answer;
        bool done = false;
        const QString type = QStringLiteral("DutyCommunity");
        mr::BackendReply *reply = requestId.isEmpty() ? scene.backend.request(type, payload)
                                                      : scene.backend.requestWithId(type, payload, requestId);
        reply->whenDone(
            dialog, [&](bool, const QVariantMap &result, const QString &, const QString &) { answer = result; done = true; });
        if (!QTest::qWaitFor([&] { return done; }))
            return QVariantMap();
        return answer;
    };
    const auto ask = [&](const QJsonObject &payload, const QString &action) { return askAs(payload, action, QString()); };
    const auto status = [&](const QJsonObject &payload, const char *action) {
        return ask(payload, QString::fromLatin1(action)).value(QStringLiteral("status")).toString();
    };
    const auto rows = [&] { return ask({}, QStringLiteral("list")).value(QStringLiteral("items")).toList(); };
    const auto idKey = QStringLiteral("id");
    const auto contentKey = QStringLiteral("content");
    const auto revisionKey = QStringLiteral("revision");
    QCOMPARE(rows().size(), 5);
    const QVariantMap first = rows().at(0).toMap();
    QJsonObject content = QJsonObject::fromVariantMap(first.value(contentKey).toMap());
    const QString firstId = content.value(idKey).toString();
    const auto save = [&](const QJsonObject &item, int revision) {
        return QJsonObject{{contentKey, item}, {revisionKey, revision}, {QStringLiteral("position"), 0},
                           {QStringLiteral("favorite"), false}};
    };

    // save: a stale revision, a line over 180 UTF-8 bytes, a link to the same type.
    QCOMPARE(status(save(content, 7), "save"), QStringLiteral("local_conflict"));
    QJsonObject longLine = content;
    longLine.insert(QStringLiteral("body"), QStringLiteral("/p ") + QString(70, QChar(0x6C49)));
    QCOMPARE(status(save(longLine, 1), "save"), QStringLiteral("macro_length"));
    const QString otherMacro = rows().at(2).toMap().value(contentKey).toMap().value(idKey).toString();
    QJsonObject linked = content;
    linked.insert(QStringLiteral("links"), QJsonArray{otherMacro});
    QCOMPARE(status(save(linked, 1), "save"), QStringLiteral("invalid_links"));
    // The whole of CommunityContent.Validate, not only the fields the form edits (RE-4).
    const auto with = [&](const char *key, const QJsonValue &value) {
        QJsonObject changed = content;
        changed.insert(QString::fromLatin1(key), value);
        return save(changed, 1);
    };
    QCOMPARE(status(with("author", QStringLiteral("x")), "save"), QStringLiteral("invalid_content"));
    QCOMPARE(status(with("region", QStringLiteral("EU")), "save"), QStringLiteral("invalid_content"));
    QCOMPARE(status(with("content_id", 70000), "save"), QStringLiteral("invalid_content"));
    QCOMPARE(status(with("id", QStringLiteral("not-an-id")), "save"), QStringLiteral("invalid_content"));
    QCOMPARE(status(with("boss", QString(81, QLatin1Char('b'))), "save"), QStringLiteral("invalid_boss"));
    QCOMPARE(status(with("source", QString(241, QLatin1Char('s'))), "save"), QStringLiteral("invalid_source"));
    QCOMPARE(status(with("tags", QJsonArray{QStringLiteral("a"), QStringLiteral("a")}), "save"), QStringLiteral("invalid_tags"));
    QCOMPARE(status(with("links", QJsonArray{firstId}), "save"), QStringLiteral("invalid_links"));
    // A changed field is held to the character rule of audit 2026-11-26 R1-4.
    QCOMPARE(status(with("phase", QStringLiteral("a") + QChar(0x200B)), "save"), QStringLiteral("invalid_phase"));
    QCOMPARE(status(with("title", QStringLiteral("a") + QChar(0x202E)), "save"), QStringLiteral("invalid_title"));
    QJsonObject noRevision = save(content, 1);
    noRevision.remove(revisionKey);
    QCOMPARE(status(noRevision, "save"), QStringLiteral("invalid_revision"));
    QJsonObject farPosition = save(content, 1);
    farPosition.insert(QStringLiteral("position"), 10000);
    QCOMPARE(status(farPosition, "save"), QStringLiteral("invalid_position"));
    QJsonObject noFavorite = save(content, 1);
    noFavorite.remove(QStringLiteral("favorite"));
    QCOMPARE(status(noFavorite, "save"), QStringLiteral("invalid_favorite"));
    QCOMPARE(rows().at(0).toMap().value(revisionKey).toInt(), 1);

    // copy: a chat message is one /p or /a line, and the body is held to the character rule.
    const QJsonObject twoLines{{QStringLiteral("mode"), QStringLiteral("chat")}, {QStringLiteral("body"), QStringLiteral("/p a\n/p b")}};
    QCOMPARE(status(twoLines, "copy"), QStringLiteral("single_chat_required"));
    const QJsonObject reordered{{QStringLiteral("mode"), QStringLiteral("macro")},
                                {QStringLiteral("body"), QStringLiteral("/p a") + QChar(0x202E)}};
    QCOMPARE(status(reordered, "copy"), QStringLiteral("invalid_body"));
    // fork: only an entry taken from the public library, and to a valid new id.
    const QJsonObject fork{{idKey, firstId}, {QStringLiteral("local_id"), QStringLiteral("00000000-0000-4000-8000-000000000077")},
                           {revisionKey, 1}};
    QCOMPARE(status(fork, "fork"), QStringLiteral("local_conflict"));
    QCOMPARE(status({{idKey, firstId}, {revisionKey, 1}}, "fork"), QStringLiteral("invalid_local_id"));
    QCOMPARE(status({{idKey, firstId}, {QStringLiteral("local_id"), QString()}, {revisionKey, 1}}, "fork"),
             QStringLiteral("invalid_id"));

    // install: nothing before the library was read, as the Collector without a snapshot (RE-5).
    const QString published = QStringLiteral("00000000-0000-4000-8000-000000000101");
    QCOMPARE(status({{idKey, published}}, "install"), QStringLiteral("source_unavailable"));
    QCOMPARE(status({{QStringLiteral("enabled"), true}}, "online"), QStringLiteral("not_refreshed"));
    QCOMPARE(status({}, "refresh"), QStringLiteral("ready"));
    // install keeps the content alone; the published fields stay with `upstream`.
    QCOMPARE(status({{idKey, published}}, "install"), QStringLiteral("installed"));
    const QVariantMap installed = rows().at(0).toMap();
    QCOMPARE(installed.value(contentKey).toMap().size(), 15);
    QVERIFY(!installed.value(contentKey).toMap().contains(QStringLiteral("license")));
    QCOMPARE(installed.value(QStringLiteral("upstream")).toMap().value(QStringLiteral("license")).toString(),
             QStringLiteral("CC-BY-4.0"));
    // apply: there is no newer source revision to apply.
    const QJsonObject apply{{idKey, published}, {revisionKey, 1}, {QStringLiteral("source_revision"), 1},
                            {QStringLiteral("mode"), QStringLiteral("keep")}};
    QCOMPARE(status(apply, "apply"), QStringLiteral("source_changed"));

    // delete: a stale revision is refused; deleting drops the links to the entry.
    const QVariantMap reminder = rows().at(2).toMap();
    QJsonObject reminderContent = QJsonObject::fromVariantMap(reminder.value(contentKey).toMap());
    reminderContent.insert(QStringLiteral("links"), QJsonArray{firstId});
    QCOMPARE(status(save(reminderContent, reminder.value(revisionKey).toInt()), "save"), QStringLiteral("saved"));
    QCOMPARE(status({{idKey, firstId}, {revisionKey, 9}}, "delete"), QStringLiteral("local_conflict"));
    QCOMPARE(status({{idKey, firstId}, {revisionKey, 1}}, "delete"), QStringLiteral("deleted"));
    const QVariantList afterDelete = rows();
    for (const QVariant &row : afterDelete)
        QVERIFY(!row.toMap().value(contentKey).toMap().value(QStringLiteral("links")).toList().contains(firstId));

    // install brings the entry an entry links to, above it, and the copy links to it (RE-5).
    const QString linkedReminder = QStringLiteral("00000000-0000-4000-8000-000000000105");
    const QString linkedMacro = QStringLiteral("00000000-0000-4000-8000-000000000104");
    QCOMPARE(status({{idKey, linkedReminder}}, "install"), QStringLiteral("installed"));
    const QVariantList afterLinked = rows();
    QCOMPARE(afterLinked.at(0).toMap().value(contentKey).toMap().value(idKey).toString(), linkedReminder);
    QCOMPARE(afterLinked.at(1).toMap().value(contentKey).toMap().value(idKey).toString(), linkedMacro);
    QCOMPARE(afterLinked.at(0).toMap().value(contentKey).toMap().value(QStringLiteral("links")).toList(),
             QVariantList{linkedMacro});
    QCOMPARE(status({{idKey, linkedMacro}}, "install"), QStringLiteral("already_installed"));

    // Published before the newer character rule (a title holding U+200D): it installs, and its
    // copy can be edited while that title is left as it is (audit 2026-11-26 RC-1, RC-6).
    QCOMPARE(status({{idKey, QStringLiteral("00000000-0000-4000-8000-000000000106")}}, "install"),
             QStringLiteral("installed"));
    QJsonObject older = QJsonObject::fromVariantMap(rows().at(0).toMap().value(contentKey).toMap());
    QVERIFY(older.value(QStringLiteral("title")).toString().contains(QChar(0x200D)));
    older.insert(QStringLiteral("body"), QStringLiteral("/p edited"));
    QJsonObject retitled = older;
    retitled.insert(QStringLiteral("title"), QStringLiteral("b") + QChar(0x200D));
    QCOMPARE(status(save(retitled, 1), "save"), QStringLiteral("invalid_title"));
    QCOMPARE(status(save(older, 1), "save"), QStringLiteral("saved"));

    // A request_id answers once: its retry replays that answer, and another request under the
    // same id is refused (CommunityRepository.Change).
    const QString requestId = QStringLiteral("community-request-1");
    QJsonObject starred = save(older, 2);
    starred.insert(QStringLiteral("favorite"), true);
    const auto statusAs = [&](const QJsonObject &payload) {
        return askAs(payload, QStringLiteral("save"), requestId).value(QStringLiteral("status")).toString();
    };
    QCOMPARE(statusAs(starred), QStringLiteral("saved"));
    QCOMPARE(statusAs(starred), QStringLiteral("saved"));
    QCOMPARE(rows().at(0).toMap().value(revisionKey).toInt(), 3);
    QJsonObject moved = starred;
    moved.insert(QStringLiteral("position"), 5);
    QCOMPARE(statusAs(moved), QStringLiteral("request_conflict"));

    // apply keep: once the player changed a reminder's body, its title follows the merged body, not
    // the source's (CommunityWorkspace.Apply, audit 2026-12-06, R1-1); a body that leaves no title
    // is an empty body (R1-2). The maintainer's review gives the source a newer revision.
    const QString notice = QStringLiteral("00000000-0000-4000-8000-000000000102");
    QCOMPARE(status({{idKey, notice}}, "install"), QStringLiteral("installed"));
    QJsonObject mine = QJsonObject::fromVariantMap(rows().at(0).toMap().value(contentKey).toMap());
    mine.insert(QStringLiteral("body"), QString::fromUtf8("开场先拉怪。然后分散。"));
    QCOMPARE(status(save(mine, 1), "save"), QStringLiteral("saved"));
    QCOMPARE(status({{idKey, notice}, {revisionKey, 1}, {QStringLiteral("target_status"), QStringLiteral("verified")}},
                    "review_dispatch"), QStringLiteral("review_queued"));
    QCOMPARE(status({{QStringLiteral("workflow_run_id"), 5000000012.0}}, "review_run"), QStringLiteral("review_succeeded"));
    QCOMPARE(status({{idKey, notice}, {revisionKey, 2}, {QStringLiteral("source_revision"), 2},
                     {QStringLiteral("mode"), QStringLiteral("keep")}}, "apply"), QStringLiteral("updated"));
    QCOMPARE(rows().at(0).toMap().value(contentKey).toMap().value(QStringLiteral("title")).toString(),
             QString::fromUtf8("开场先拉怪"));
    mine.insert(QStringLiteral("body"), QString(QChar(0x200B)) + QLatin1Char('\n') + QChar(0x2060));
    QCOMPARE(status(save(mine, 3), "save"), QStringLiteral("empty_body"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

} // namespace

MR_DESKTOP_TEST_SUITE(DutyCommunityInteraction)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    DutyCommunityInteractionTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DutyCommunityInteractionTests.moc"
