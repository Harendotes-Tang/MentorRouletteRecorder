// The shipping window in its longer translations - English above all, and 日本語 / 繁體中文 beside
// it: nothing a translation lengthens may push a pane past its edge or cut a sentence short, and
// a count reads in the grammatical number it has. These are the problems the 1.10.0 English
// video showed (2026-11-28): 提醒与宏's detail actions widening the pane past the dialog, its rail
// and 插入 menu eliding, the overview's achievement title and its character question, 捕获诊断's
// tool names, "1 records". The float's period tabs are OverlayAttemptPeriodsTests.
//
// The scene is the statistics float's (StatisticsSceneFixture.h), opened on Main.qml.

#include "DesktopTestRunner.h"
#include "DutyCommunitySceneFixture.h"
#include "TestCollectorGuard.h"
#include "BundledFonts.h"
#include "EvidenceSubmissionController.h"

#include <QApplication>
#include <QDir>
#include <QFont>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

namespace {

const QString &kLayoutEvidence()
{
    static const QString value = QStringLiteral("/artifacts/translated-layout");
    return value;
}

QString entryId(int number)
{
    return QStringLiteral("00000000-0000-4000-8000-%1").arg(number, 12, 10, QLatin1Char('0'));
}

/// \a item's rectangle in \a frame's coordinates.
QRectF boundsIn(const QQuickItem *item, const QQuickItem *frame)
{
    return item->mapRectToItem(frame, QRectF(QPointF(), item->size()));
}

/// The names in \a names whose items are missing or reach past \a frame's left or right edge.
QStringList outside(const Scene &scene, const QQuickItem *frame, const QStringList &names)
{
    QStringList result;
    for (const QString &name : names) {
        auto *item = scene.item(name, true);
        if (!item || item->width() <= 0) {
            result << name + QStringLiteral(" (missing)");
            continue;
        }
        const QRectF bounds = boundsIn(item, frame);
        if (bounds.left() < -0.5 || bounds.right() > frame->width() + 0.5)
            result << QStringLiteral("%1 %2..%3 of %4").arg(name).arg(bounds.left()).arg(bounds.right()).arg(frame->width());
    }
    return result;
}

/// The nearest ancestor of \a item named \a name.
QQuickItem *ancestorNamed(QQuickItem *item, const QString &name)
{
    for (auto *parent = item; parent; parent = parent->parentItem())
        if (parent->objectName() == name) return parent;
    return nullptr;
}

/// The tool tip \a owner carries (AppToolTip is a ToolTip, an object rather than a child item).
QObject *toolTipOf(const QQuickItem *owner)
{
    for (QObject *child : owner->children())
        if (child->inherits("QQuickToolTip")) return child;
    return nullptr;
}

/// Opens the community dialog on a window \a width wide, in \a language.
QObject *openCommunityAt(Scene &scene, int width, const QString &language)
{
    QObject *dialog = openCommunityDialog(scene);
    if (!dialog) return nullptr;
    scene.mainWindow()->resize(width, 900);
    scene.language.setLanguage(language);
    if (!QTest::qWaitFor([&] { return qAbs(scene.mainWindow()->width() - width) <= 1; })) return nullptr;
    return dialog;
}

bool saveEvidence(QQuickWindow *window, const QString &name)
{
    const QString folder = QString::fromUtf8(MR_SOURCE_DIR) + kLayoutEvidence();
    QTest::qWait(80);
    return QDir().mkpath(folder) && window->grabWindow().save(folder + QLatin1Char('/') + name + QStringLiteral(".png"));
}

class TranslatedLayoutTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void communityDetailActionsStayInsideThePane_data();
    void communityDetailActionsStayInsideThePane();
    void communityNamesAndExplanationsStayReadable();
    void communityStagePresetsStoreOneSpelling();
    void overviewAchievementCardStaysCompact_data();
    void overviewAchievementCardStaysCompact();
    void captureToolNamesWrap();
    void countsReadInTheirNumber_data();
    void countsReadInTheirNumber();
};
} // namespace

void TranslatedLayoutTests::initTestCase()
{
    QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence()));
    registerSceneQmlTypes();
}

void TranslatedLayoutTests::communityDetailActionsStayInsideThePane_data()
{
    QTest::addColumn<QString>("language");
    QTest::addColumn<int>("width");
    for (const char *language : {"en", "ja", "zh-TW", "zh-CN"})
        for (int width : {1100, 1600})
            QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(QLatin1String(language)).arg(width)))
                << QString::fromLatin1(language) << width;
}

// A macro of one /p line offers 复制队聊／团聊消息 beside 复制. In English the actions no longer
// fitted one line, and the row's width forced the whole detail pane wider than the dialog: its
// 收藏 and "1 / 15 lines" were cut off at the right. The actions now wrap inside the pane.
void TranslatedLayoutTests::communityDetailActionsStayInsideThePane()
{
    QFETCH(QString, language);
    QFETCH(int, width);
    Scene scene;
    QObject *dialog = openCommunityAt(scene, width, language);
    QVERIFY2(dialog, qPrintable(scene.errors));
    // 打完道谢: "/p 辛苦了，谢谢大家！<se.3>".
    QVERIFY(QMetaObject::invokeMethod(dialog, "select", Q_ARG(QVariant, entryId(3))));
    QTRY_COMPARE(dialog->property("currentId").toString(), entryId(3));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityCopyChat"), true));
    auto *detail = scene.item(QStringLiteral("dutyCommunityDetail"), true);
    auto *actions = scene.item(QStringLiteral("dutyCommunityActions"), true);
    auto *leading = scene.item(QStringLiteral("dutyCommunityLeadingActions"), true);
    auto *trailing = scene.item(QStringLiteral("dutyCommunityTrailingActions"), true);
    QVERIFY(detail && actions && leading && trailing);
    const auto paneRight = [&] { return boundsIn(detail, scene.mainWindow()->contentItem()).right(); };
    QTRY_VERIFY2(paneRight() <= scene.mainWindow()->width() + 0.5,
                 qPrintable(QStringLiteral("pane ends at %1 in a window %2 wide").arg(paneRight()).arg(scene.mainWindow()->width())));

    const QStringList names{
        QStringLiteral("dutyCommunityDetailTitle"), QStringLiteral("dutyCommunityDetailFavorite"),
        QStringLiteral("dutyCommunityLineCount"), QStringLiteral("dutyCommunityBody"),
        QStringLiteral("dutyCommunityCopy"), QStringLiteral("dutyCommunityCopyChat"),
        QStringLiteral("dutyCommunityEdit"), QStringLiteral("dutyCommunityExport"),
        QStringLiteral("dutyCommunitySubmit"), QStringLiteral("dutyCommunityDelete")};
    QTRY_VERIFY2(outside(scene, detail, names).isEmpty(), qPrintable(outside(scene, detail, names).join(u'\n')));

    // One line where everything fits (日本語's longer labels wrap even at 1600); at the
    // narrowest window the trailing actions take a line of their own, on the right.
    if (width == 1600 && language != QLatin1String("ja"))
        QTRY_VERIFY2(actions->property("oneLine").toBool(),
                     qPrintable(QStringLiteral("actions %1 wide, leading %2, trailing %3").arg(actions->width())
                                    .arg(leading->implicitWidth()).arg(trailing->implicitWidth())));
    if (width == 1100) {
        QTRY_VERIFY(!actions->property("oneLine").toBool());
        QTRY_VERIFY(boundsIn(trailing, actions).top() >= boundsIn(leading, actions).bottom());
        QTRY_VERIFY(qAbs(boundsIn(trailing, actions).right() - actions->width()) <= 1);
    }
    QTRY_VERIFY(boundsIn(actions, detail).bottom() <= detail->height() + 0.5);
    QVERIFY(saveEvidence(scene.mainWindow(), QStringLiteral("community-detail-%1-%2").arg(language).arg(width)));

    // The delete confirmation takes the trailing group's place and stays inside too.
    QVERIFY(scene.click(QStringLiteral("dutyCommunityDelete")));
    const QStringList confirming{QStringLiteral("dutyCommunityConfirmDelete"), QStringLiteral("dutyCommunityCopy")};
    QTRY_VERIFY2(outside(scene, detail, confirming).isEmpty(), qPrintable(outside(scene, detail, confirming).join(u'\n')));
    dialog->setProperty("confirmingDelete", false);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// A duty name the rail has to cut short is shown whole on hover, and the 插入 menu's
// explanations wrap instead of ending in "…".
void TranslatedLayoutTests::communityNamesAndExplanationsStayReadable()
{
    Scene scene;
    QObject *dialog = openCommunityAt(scene, 1100, QStringLiteral("en"));
    QVERIFY2(dialog, qPrintable(scene.errors));
    const QString longName = QStringLiteral("The Aetherochemical Research Facility");
    QVariantMap row = qmlMap(qmlList(dialog->property("localRows")).at(4));
    QVariantMap content = qmlMap(row.value(QStringLiteral("content")));
    content.insert(QStringLiteral("content_id"), 38);
    row.insert(QStringLiteral("content"), content);
    // Saved through the backend, as the editor does: the dialog reloads its rows from there.
    QVERIFY(QMetaObject::invokeMethod(dialog, "mutate", Q_ARG(QVariant, QStringLiteral("save")),
                                      Q_ARG(QVariant, QVariant(row)), Q_ARG(QVariant, QVariant())));
    QTRY_VERIFY(std::ranges::any_of(qmlList(dialog->property("localRows")), [](const QVariant &saved) {
        return qmlMap(qmlMap(saved).value(QStringLiteral("content"))).value(QStringLiteral("content_id")).toInt() == 38;
    }));

    // The rail rebuilds its rows whenever its entries change, so each attempt finds the row anew
    // and moves the pointer onto it (Qt drops a move to where the pointer already is).
    QPointer<QQuickItem> name;
    QPointer<QObject> tip;
    bool nudge = false;
    QString why;
    const auto tipShowsTheWholeName = [&] {
        name = visibleText(scene.mainWindow()->contentItem(), longName);
        why = !name ? QStringLiteral("no name") : QStringLiteral("not truncated");
        if (!name || !name->property("truncated").toBool()) return false;
        QQuickItem *scope = ancestorNamed(name, QStringLiteral("dutyCommunityScope"));
        tip = scope ? toolTipOf(scope) : nullptr;
        why = QStringLiteral("no tip");
        if (!tip) return false;
        why = QStringLiteral("hidden, hovered %1, hover enabled %2, tip text '%3'").arg(scope->property("hovered").toBool())
                  .arg(scope->property("hoverEnabled").toBool()).arg(tip->property("text").toString());
        if (!tip->property("visible").toBool()) {
            nudge = !nudge;
            QTest::mouseMove(scene.mainWindow(), scope->mapToScene(QPointF((scope->width() / 2) + (nudge ? 1 : 0),
                                                                           scope->height() / 2)).toPoint());
            return false;
        }
        return tip->property("text").toString() == longName;
    };
    QTRY_VERIFY2(tipShowsTheWholeName(), qPrintable(why));
    QCOMPARE(name->objectName(), QStringLiteral("dutyCommunityScopeName"));
    QTest::mouseMove(scene.mainWindow(), QPoint(5, 5));

    QVERIFY(QMetaObject::invokeMethod(dialog, "editNew", Q_ARG(QVariant, QStringLiteral("macro")), Q_ARG(QVariant, QVariant())));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorInsert")));
    auto *insert = scene.item(QStringLiteral("dutyCommunityEditorInsert"), true);
    QVERIFY(insert);
    auto *menu = insert->property("menu").value<QObject *>();
    QVERIFY(menu);
    QTRY_VERIFY(menu->property("opened").toBool());
    auto *menuFrame = menu->property("contentItem").value<QQuickItem *>();
    QVERIFY(menuFrame);
    for (const char *key : {"party", "echo", "sound", "wait", "target"}) {
        auto *sub = scene.item(QStringLiteral("actionMenuSub_") + QLatin1String(key), true);
        QVERIFY2(sub, key);
        QVERIFY2(!sub->property("truncated").toBool(), key);
        QTRY_VERIFY2(sub->height() + 0.5 >= sub->property("contentHeight").toReal(), key);
        QTRY_VERIFY2(boundsIn(sub, menuFrame).right() <= menuFrame->width() + 0.5, key);
    }
    // "Change the number (1–16) for a different sound" no longer fits one line of the menu.
    QVERIFY(scene.item(QStringLiteral("actionMenuSub_sound"), true)->property("lineCount").toInt() >= 2);
    QVERIFY(saveEvidence(scene.mainWindow(), QStringLiteral("community-insert-en")));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// The BOSS / 阶段 presets read in the interface language, but what is saved is one spelling for
// every language: an entry written under English publishes 「BOSS 2」, not "Boss 2" (audit
// 2026-12-02, R2b-3).
void TranslatedLayoutTests::communityStagePresetsStoreOneSpelling()
{
    Scene scene;
    QObject *dialog = openCommunityAt(scene, 1600, QStringLiteral("en"));
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, qmlList(dialog->property("localRows")).at(4))));
    QObject *editor = dialog->findChild<QObject *>(QStringLiteral("dutyCommunityEditor"));
    QVERIFY(editor);
    // 不限, 自定义, then 小怪 1, BOSS 1, 小怪 2, BOSS 2, ...
    const QVariantMap bossTwo = qmlMap(qmlList(editor->property("stageChoices")).at(5));
    const QVariantMap trashOne = qmlMap(qmlList(editor->property("stageChoices")).at(2));
    QCOMPARE(bossTwo.value(QStringLiteral("label")).toString(), QStringLiteral("Boss 2"));
    // Nothing reaches the backend: only what the form hands over is checked.
    scene.backend.heldCommunityAction = QStringLiteral("save");
    QSignalSpy saved(editor, SIGNAL(saved(QVariant)));
    for (const auto &[choice, stored] : {std::pair{bossTwo, QStringLiteral("BOSS 2")},
                                         std::pair{trashOne, QString::fromUtf8("小怪 1")}}) {
        editor->setProperty("stageChoice", choice.value(QStringLiteral("key")));
        QVERIFY(QMetaObject::invokeMethod(editor, "save"));
        QVERIFY(!saved.isEmpty());
        const QVariantMap value = qmlMap(saved.takeLast().constFirst());
        QCOMPARE(qmlMap(value.value(QStringLiteral("content"))).value(QStringLiteral("boss")).toString(), stored);
    }
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void TranslatedLayoutTests::overviewAchievementCardStaysCompact_data()
{
    QTest::addColumn<QString>("language");
    for (const char *language : {"en", "ja", "zh-TW", "zh-CN"})
        QTest::newRow(language) << QString::fromLatin1(language);
}

// The overview's achievement card at the 1600 px window of the video: its title is whole, and
// the question about a character it has not seen takes no more lines than in Chinese
// (English took six and pushed the trend chart down).
void TranslatedLayoutTests::overviewAchievementCardStaysCompact()
{
    QFETCH(QString, language);
    Scene scene;
    QVERIFY(scene.backend.addCharacterIdentity(QStringLiteral("CN"), QStringLiteral("PENDING"), 1) > 0);
    QVERIFY2(scene.create(QStringLiteral("classic"), false, true), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.mainWindow()));
    if (QObject *alert = scene.root->findChild<QObject *>(QStringLiteral("automaticRecordingAlert")))
        QMetaObject::invokeMethod(alert, "close");
    scene.mainWindow()->resize(1600, 900);
    scene.app->navigate(0);
    scene.language.setLanguage(language);

    QQuickItem *title = nullptr;
    const auto findTitle = [&] {
        title = scene.item(QStringLiteral("achievementKicker_CNLabel"), true);
        return title != nullptr;
    };
    QTRY_VERIFY(findTitle());
    QTRY_VERIFY(title->width() > 0 && !title->property("text").toString().isEmpty());
    QTRY_VERIFY2(!title->property("truncated").toBool() && title->property("lineCount").toInt() == 1,
                 qPrintable(QStringLiteral("%1: %2 lines in %3 px").arg(title->property("text").toString())
                                .arg(title->property("lineCount").toInt()).arg(title->width())));

    QQuickItem *body = nullptr;
    const auto findBody = [&] {
        body = scene.item(QStringLiteral("characterIdentityBody_CN"), true);
        return body != nullptr;
    };
    QTRY_VERIFY(findBody());
    // 日本語 keeps its longer sentence (five lines); it was not part of the English round.
    const int lines = language == QLatin1String("ja") ? 5 : 3;
    QTRY_VERIFY2(body->width() > 0 && body->property("lineCount").toInt() <= lines,
                 qPrintable(QStringLiteral("%1: %2 lines").arg(body->property("text").toString())
                                .arg(body->property("lineCount").toInt())));
    auto *unassigned = scene.item(QStringLiteral("achievementUnassigned_CN"), true);
    QVERIFY(unassigned);
    if (language == QLatin1String("en")) {
        QCOMPARE(title->property("text").toString(), QStringLiteral("China (CN) · Achievement goal 2000"));
        QCOMPARE(body->property("text").toString(),
                 QStringLiteral("Its 1 record counts toward no character yet. Once you choose, they move to that character automatically."));
        QVERIFY2(unassigned->property("text").toString().startsWith(
                     QStringLiteral("1 more record belongs to no character and counts toward nobody's progress.")),
                 qPrintable(unassigned->property("text").toString()));
    }
    QVERIFY(saveEvidence(scene.mainWindow(), QStringLiteral("overview-character-question-%1").arg(language)));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// 捕获诊断's tools sit in a narrow column beside their buttons: a name longer than the column
// wraps instead of ending in "…" ("Help support other server…" in the English video).
void TranslatedLayoutTests::captureToolNamesWrap()
{
    Scene scene;
    // The calibration evidence tools show only where the application provides their controller.
    mr::EvidenceSubmissionController evidence(&scene.backend);
    scene.engine.rootContext()->setContextProperty(QStringLiteral("CalibrationEvidence"), &evidence);
    QVERIFY2(scene.create(QStringLiteral("classic"), false, true), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.mainWindow()));
    if (QObject *alert = scene.root->findChild<QObject *>(QStringLiteral("automaticRecordingAlert")))
        QMetaObject::invokeMethod(alert, "close");
    scene.mainWindow()->resize(1600, 900);
    scene.language.setLanguage(QStringLiteral("en"));
    scene.app->navigate(4);
    QTRY_VERIFY(scene.item(QStringLiteral("captureToolsPanel"), true));
    for (const char *row : {"calibrationEvidenceRow", "templateObservationGuideRow", "identityEvidenceRow",
                            "exportDiagnosticsRow"}) {
        QQuickItem *label = nullptr;
        const auto findLabel = [&] {
            label = scene.item(QLatin1String(row) + QStringLiteral("Label"), true);
            return label != nullptr;
        };
        QTRY_VERIFY2(findLabel(), row);
        QTRY_VERIFY2(label->width() > 0, row);
        QVERIFY2(!label->property("truncated").toBool(), row);
        QTRY_VERIFY2(label->height() + 0.5 >= label->property("contentHeight").toReal(), row);
    }
    auto *help = scene.item(QStringLiteral("templateObservationGuideRowLabel"), true);
    QCOMPARE(help->property("text").toString(), QStringLiteral("Help support other server regions"));
    QVERIFY(saveEvidence(scene.mainWindow(), QStringLiteral("capture-tools-en")));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void TranslatedLayoutTests::countsReadInTheirNumber_data()
{
    QTest::addColumn<QString>("language");
    QTest::addColumn<QString>("context");
    QTest::addColumn<QString>("source");
    QTest::addColumn<int>("count");
    QTest::addColumn<QString>("expected");
    const auto row = [](const char *tag, const char *language, const char *context, const char *source,
                        int count, const char *expected) {
        QTest::newRow(tag) << QString::fromLatin1(language) << QString::fromLatin1(context)
                           << QString::fromUtf8(source) << count << QString::fromUtf8(expected);
    };
    const char *records = "%Ln 条";
    const char *items = "%Ln 项";
    const char *elsewhere = "另有 %Ln 项是其它区服或语言的";
    row("en one record", "en", "DashboardPage", records, 1, "1 record");
    row("en records", "en", "DashboardPage", records, 13, "13 records");
    row("en grouped", "en", "DashboardPage", records, 1200, "1,200 records");
    row("en one item", "en", "DutyCommunityList", items, 1, "1 item");
    row("en items", "en", "DutyCommunityList", items, 13, "13 items");
    row("en one elsewhere", "en", "DutyCommunityList", elsewhere, 1, "1 more is for another region or language");
    row("en elsewhere", "en", "DutyCommunityList", elsewhere, 3, "3 more are for other regions or languages");
    row("en one waiting", "en", "CharacterIdentityPrompt", "另外还有 %Ln 个角色等待说明，回答完这一个再问下一个。", 1,
        "1 more character is waiting and is asked about after this one.");
    // Records are 筆 throughout 繁體中文.
    row("zh-TW records", "zh-TW", "DashboardPage", records, 95, "95 筆");
    row("ja records", "ja", "DashboardPage", records, 1, "1 件");
    row("zh-CN records", "zh-CN", "DashboardPage", records, 1, "1 条");
}

// The catalogues carry the plural forms Qt picks by number; the source text reads as it did.
void TranslatedLayoutTests::countsReadInTheirNumber()
{
    QFETCH(QString, language);
    QFETCH(QString, context);
    QFETCH(QString, source);
    QFETCH(int, count);
    QFETCH(QString, expected);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
    mr::LanguageManager languages(&settings);
    languages.initialize(language);
    QCOMPARE(QCoreApplication::translate(context.toUtf8().constData(), source.toUtf8().constData(), nullptr, count),
             expected);
}

MR_DESKTOP_TEST_SUITE(TranslatedLayout)
{
    mrtest::disableCollectorLaunch();
    // The offscreen platform reports no hover; the rail's ItemDelegate follows the platform default.
    qputenv("QT_QUICK_CONTROLS_HOVER_ENABLED", "1");
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    TranslatedLayoutTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "TranslatedLayoutTests.moc"
