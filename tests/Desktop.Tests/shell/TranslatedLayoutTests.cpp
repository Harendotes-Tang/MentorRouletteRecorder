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
#include "QmlComponentTestSupport.h"
#include "ReflectionLibraryController.h"
#include "TestCollectorGuard.h"
#include "BundledFonts.h"
#include "EvidenceSubmissionController.h"

#include <QApplication>
#include <QDir>
#include <QFont>
#include <QPointer>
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
    void translatedSettingsAndDialogsFit();
    void translatedPageLabelsFit();
    void sidebarStatusFitsAfterLanguageSwitch();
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

// A status read or language switch should update the existing rows. At minimum window size the
// capture label must fit alongside the long network recovery message.
void TranslatedLayoutTests::sidebarStatusFitsAfterLanguageSwitch()
{
    Scene scene;
    // Keep the recovery state stable across the mock backend's regular status polls.
    scene.backend.statusOverride = {{"capture", QJsonObject{
        {"state", "STARTING"}, {"ffxiv_running", true}, {"ffxiv_process_id", 8544},
        {"npcap_installed", true}, {"profile_status", "UNSUPPORTED_BUILD"},
        {"calibration", QJsonObject{{"state", "OBSERVING"}}},
        {"path_recovery", QJsonObject{{"state", "RECOVERING"}}}}}};
    QVERIFY2(scene.create(QStringLiteral("classic"), false, true), qPrintable(scene.errors));
    auto *window = scene.mainWindow();
    QVERIFY(QTest::qWaitForWindowExposed(window));
    window->resize(window->minimumSize());
    QTRY_COMPARE(window->size(), window->minimumSize());
    QTRY_VERIFY(scene.app->recording()->recovering());
    const QPointer<QQuickItem> radio = scene.item(QStringLiteral("sidebarValue_radio"), true);
    QVERIFY(radio);
    emit scene.app->statusChanged();
    QCOMPARE(scene.item(QStringLiteral("sidebarValue_radio"), true), radio.data());

    const auto fits = [window](const QQuickItem *item) {
        return item && item->isVisible() && item->width() > 0 && item->height() > 0
            && !item->property("truncated").toBool()
            && item->property("contentWidth").toReal() <= item->width() + 0.5
            && item->property("contentHeight").toReal() <= item->height() + 0.5
            && QRectF(QPointF(), window->size()).contains(boundsIn(item, window->contentItem()));
    };
    const struct { const char *code; const char *label; } languages[] = {
        {.code = "ja", .label = "キャプチャ"},
        {.code = "en", .label = "Capture"},
        {.code = "zh-TW", .label = "擷取"},
        {.code = "zh-CN", .label = "捕获"}};
    for (const auto &locale : languages) {
        const auto language = QString::fromLatin1(locale.code);
        scene.language.setLanguage(language);
        QCOMPARE(scene.language.code(), language);
        QVERIFY(saveEvidence(window, QStringLiteral("sidebar-recovery-%1").arg(language)));
        auto *feedback = scene.item(QStringLiteral("feedbackEntry"), true);
        QVERIFY(feedback);
        auto bottom = boundsIn(feedback, window->contentItem()).bottom();
        qreal valueLeft = -1;
        for (const char *icon : {"gamepad-2", "network", "radio"}) {
            auto *label = scene.item(QStringLiteral("sidebarLabel_") + QLatin1String(icon), true);
            auto *value = scene.item(QStringLiteral("sidebarValue_") + QLatin1String(icon), true);
            QVERIFY2(fits(label), qPrintable(language + QLatin1Char(' ') + QLatin1String(icon)));
            QVERIFY2(fits(value), qPrintable(language + QLatin1Char(' ') + QLatin1String(icon)));
            const auto keyRect = boundsIn(label, window->contentItem());
            const auto valueRect = boundsIn(value, window->contentItem());
            QVERIFY(keyRect.right() < valueRect.left());
            QVERIFY(qMin(keyRect.top(), valueRect.top()) >= bottom);
            bottom = qMax(keyRect.bottom(), valueRect.bottom());
            if (valueLeft >= 0) QCOMPARE(valueRect.left(), valueLeft);
            valueLeft = valueRect.left();
        }
        const auto expectedStatus = language == QLatin1String("en")
            ? QStringLiteral("Finding a network path automatically") : QCoreApplication::translate("Main", "自动寻找网络路径");
        QCOMPARE(scene.item(QStringLiteral("sidebarLabel_radio"), true)->property("text").toString(),
                 QString::fromUtf8(locale.label));
        QCOMPARE(scene.item(QStringLiteral("sidebarValue_radio"), true), radio.data());
        QCOMPARE(radio->property("text").toString(), expectedStatus);
    }
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// Walk the visual tree including rows below the scroll viewport. QObject ownership
// alone misses delegates, and a wrapped label can overflow without an ellipsis.
static QString clippedLabel(QQuickItem *item)
{
    if (!item || !item->isVisible() || item->opacity() <= 0) return {};
    // StyledComboBox shortens its value before passing it to the text renderer.
    if (item->objectName() == QLatin1String("comboValueRoll") && item->width() > 0) {
        auto *box = item->parentItem();
        while (box && !box->inherits("QQuickComboBox")) box = box->parentItem();
        if (box && item->property("text") != box->property("displayText"))
            return box->property("displayText").toString();
    }
    if (item->inherits("QQuickText") && item->width() > 0 && item->height() > 0
        && (item->property("truncated").toBool()
            || item->property("contentWidth").toReal() > item->width() + 1
            || item->property("contentHeight").toReal() > item->height() + 1)) {
        const QString text = item->property("text").toString().trimmed();
        if (!text.isEmpty()) return text;
    }
    const auto children = item->childItems();
    for (auto *child : children) {
        const QString clipped = clippedLabel(child);
        if (!clipped.isEmpty()) return clipped;
    }
    return {};
}

// Keep the failing label from the same traversal as the assertion, including retries.
static bool labelsFit(QQuickItem *root, QString &clipped)
{
    clipped = clippedLabel(root);
    return clipped.isEmpty();
}

void TranslatedLayoutTests::translatedSettingsAndDialogsFit()
{
    Scene scene;
    // Include the extra Windows settings action alongside a long installed voice name.
    const auto voice = QStringLiteral("Microsoft David Desktop (English - United States)");
    const QVariantMap entry{{"id", voice}, {"label", voice}, {"group", QStringLiteral("local")}};
    scene.engine.rootContext()->setContextProperty(QStringLiteral("Tts"), QVariantMap{
        {"available", true}, {"languageVoiceMissing", true}, {"voiceId", voice}, {"voices", QVariantList{entry}}});
    QVERIFY2(scene.create(QStringLiteral("eorzea"), false, true), qPrintable(scene.errors));
    // Mirror main.cpp so the five default templates follow each language switch.
    connect(&scene.language, &mr::LanguageManager::languageChanged, &scene.settings, &mr::AppSettings::ttsChanged);
    auto *window = scene.mainWindow();
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QVERIFY(QMetaObject::invokeMethod(scene.root.get(), "acknowledgeRecordingWarning"));
    if (auto *alert = scene.root->findChild<QObject *>(QStringLiteral("automaticRecordingAlert")))
        QMetaObject::invokeMethod(alert, "close");
    window->resize(1100, 720);
    scene.app->navigate(5);
    QTRY_VERIFY(scene.item(QStringLiteral("settingsPage"), true));
    auto *settings = scene.item(QStringLiteral("settingsPage"), true);
    auto *wizard = scene.root->findChild<QObject *>(QStringLiteral("editRunDialog"));
    auto *restore = scene.root->findChild<QObject *>(QStringLiteral("protocolRestoreDialog"));
    auto *tour = scene.root->findChild<QObject *>(QStringLiteral("pageTour"));
    QVERIFY(wizard && restore && tour);

    const struct { const char *id; const char *panel; } tabs[] = {
        {.id = "general", .panel = "settingsGeneralTab"},
        {.id = "tts", .panel = "settingsSpeechTab"},
        {.id = "goal", .panel = "settingsGoalTab"},
        {.id = "data", .panel = "settingsDataTab"},
        {.id = "about", .panel = "settingsAboutTab"}};
    for (const auto &code : {"ja", "en", "zh-TW", "zh-CN"}) {
        const auto language = QString::fromLatin1(code);
        scene.language.setLanguage(language);
        QString clipped;
        for (const auto &tab : tabs) {
            QVERIFY(settings->setProperty("currentTab", QString::fromLatin1(tab.id)));
            const auto panel = QString::fromLatin1(tab.panel);
            QTRY_VERIFY(scene.item(panel, true) && scene.item(panel, true)->width() > 0);
            QVERIFY(!window->grabWindow().isNull());
            if (panel == QLatin1String("settingsSpeechTab")) {
                QTRY_VERIFY(scene.item(QStringLiteral("openSpeechSettingsButton"), true));
                auto *combo = scene.item(QStringLiteral("ttsVoiceCombo"), true);
                QVERIFY(combo);
                QTRY_COMPARE(combo->property("displayText").toString(), voice);
                const auto inputs = scene.item(panel, true)->findChildren<QQuickItem *>();
                const QStringList defaults{scene.settings.templateMatched(), scene.settings.templateEntered(),
                                           scene.settings.templateCompleted(), scene.settings.templateAborted(),
                                           scene.settings.templateFinished()};
                for (const auto &line : defaults) {
                    QTRY_VERIFY2(std::ranges::any_of(inputs, [&line](const auto *input) {
                        return input->isVisible() && input->inherits("QQuickTextInput")
                            && input->property("text").toString() == line
                            && input->property("contentWidth").toReal() <= input->width()
                                   - input->property("leftPadding").toReal() - input->property("rightPadding").toReal() + 1;
                    }), qPrintable(line));
                }
                QVERIFY(saveEvidence(window, QStringLiteral("speech-%1").arg(language)));
            }
            QTRY_VERIFY2(labelsFit(settings, clipped),
                         qPrintable(QStringLiteral("%1 / %2: %3").arg(language, panel, clipped)));
        }

        QVERIFY(QMetaObject::invokeMethod(tour, "choose"));
        QTRY_VERIFY(tour->property("opened").toBool());
        QVERIFY(!window->grabWindow().isNull());
        auto *panel = scene.item(QStringLiteral("tourPanel"), true);
        QVERIFY(panel);
        QVERIFY(window->contentItem()->boundingRect().contains(boundsIn(panel, window->contentItem())));
        for (int page : {0, 1, 7, 2, 3, 4, 5}) {
            auto *row = scene.item(QStringLiteral("tourPage_%1").arg(page), true);
            QVERIFY(row);
            QVERIFY2(panel->boundingRect().contains(boundsIn(row, panel)), qPrintable(language + row->objectName()));
        }
        QVERIFY2(labelsFit(panel, clipped), qPrintable(clipped));
        QVERIFY(QMetaObject::invokeMethod(tour, "close"));
        QTRY_VERIFY(!tour->property("visible").toBool());

        for (auto *dialog : {wizard, restore}) {
            QVERIFY(QMetaObject::invokeMethod(dialog, dialog == wizard ? "openForCreate" : "open"));
            QTRY_VERIFY(dialog->property("opened").toBool());
            auto *body = dialog->property("contentItem").value<QQuickItem *>();
            QVERIFY(body && body->parentItem());
            for (int step = 1; step <= (dialog == wizard ? 3 : 1); ++step) {
                if (dialog == wizard) {
                    QVERIFY(wizard->setProperty("currentStep", step));
                    QTRY_VERIFY(scene.item(QStringLiteral("wizardStep%1").arg(step), true));
                }
                QVERIFY(!window->grabWindow().isNull());
                QTRY_VERIFY2(labelsFit(body->parentItem(), clipped),
                             qPrintable(QStringLiteral("%1 / %2: %3").arg(language, dialog->objectName(), clipped)));
            }
            QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
            QTRY_VERIFY(!dialog->property("visible").toBool());
        }

        QVERIFY(scene.showFloating());
        scene.floating()->resize(240, 700);
        QVERIFY(scene.floating()->setProperty("customizing", true));
        QTRY_VERIFY(scene.item(QStringLiteral("floatingCustomizationDone"), true));
        QVERIFY(!scene.floating()->grabWindow().isNull());
        QTRY_VERIFY2(labelsFit(scene.floating()->contentItem(), clipped), qPrintable(language + clipped));
        scene.floating()->setProperty("customizing", false);
        scene.overlay()->hide();
    }
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void TranslatedLayoutTests::translatedPageLabelsFit()
{
    Scene scene;
    auto *library = new mr::ReflectionLibraryController(&scene.backend, &scene.backend);
    scene.engine.rootContext()->setContextProperty(QStringLiteral("Reflections"), library);
    QVERIFY2(scene.create(QStringLiteral("eorzea"), false, true), qPrintable(scene.errors));
    library->setActive(true);
    auto *window = scene.mainWindow();
    QVERIFY(QTest::qWaitForWindowExposed(window));
    if (auto *alert = scene.root->findChild<QObject *>(QStringLiteral("automaticRecordingAlert")))
        QMetaObject::invokeMethod(alert, "close");

    // Wait for actual data on each page before measuring the translated rows.
    const struct { int page; const char *anchor; } pages[] = {
        {.page = 0, .anchor = "dashboardCurrentRunCard"},
        {.page = 1, .anchor = "historyCell_result"},
        {.page = 7, .anchor = "reflectionLibraryFullText"},
        {.page = 2, .anchor = "dungeonAttemptRow0"},
        {.page = 3, .anchor = "jobsTableRow0"}};
    for (const auto &code : {"ja", "en", "zh-TW", "zh-CN"}) {
        scene.language.setLanguage(QString::fromLatin1(code));
        for (const int width : {1100, 1600}) {
            window->resize(width, width == 1100 ? 720 : 900);
            QTRY_COMPARE(window->width(), width);
            for (const auto &page : pages) {
                scene.app->navigate(page.page);
                const auto anchor = QString::fromLatin1(page.anchor);
                QTRY_VERIFY(scene.item(anchor, true) && scene.item(anchor, true)->width() > 0);
                if (page.page == 1 && width == 1100) {
                    auto *scroll = scene.item(QStringLiteral("historyScroll"), true);
                    QVERIFY(scroll);
                    QTRY_COMPARE(scroll->property("contentWidth").toReal(), scroll->width());
                    scene.app->historyColumns()->setWidth(QStringLiteral("marks"), 60);
                    const auto marks = QStringLiteral("historyCell_marks");
                    QTRY_VERIFY(scene.item(marks, true) && scene.item(marks, true)->width() == 60);
                    QTRY_VERIFY(visibleText(window->contentItem(), QCoreApplication::translate("HistoryRunCells", "有笔记")));
                }
                if (page.page == 7) {
                    QVERIFY(scene.item(QStringLiteral("reflectionSearchField"), true));
                    if (width == 1100)
                        QVERIFY(saveEvidence(window, QStringLiteral("notes-wrap-%1").arg(QString::fromLatin1(code))));
                }
                if (page.page == 2) {
                    const auto pieName = QStringLiteral("dungeonSpecialPie");
                    // Exercise the focused caption without depending on native window activation.
                    QTest::mouseMove(window, QPoint(1, 1));
                    QTRY_VERIFY([&] {
                        auto *chart = scene.item(pieName, true);
                        auto *donut = mrtest::findShownVisualItem(chart, QStringLiteral("completionPieDonut"));
                        auto *row = mrtest::findShownVisualItem(chart, QStringLiteral("shareDonutRow0"));
                        if (!donut || !row || !donut->setProperty("focusKey", row->property("key"))) return false;
                        auto *caption = mrtest::findShownVisualItem(chart, QStringLiteral("shareDonutCaption"));
                        auto *label = mrtest::findShownVisualItem(chart, QStringLiteral("shareDonutLabel0"));
                        return caption && label && !label->property("text").toString().isEmpty()
                            && caption->property("text") == label->property("text");
                    }());
                }
                QVERIFY(!window->grabWindow().isNull());
                QString clipped;
                QTRY_VERIFY2(labelsFit(window->contentItem(), clipped), qPrintable(QStringLiteral("%1 / %2 / %3: %4")
                    .arg(QString::fromLatin1(code)).arg(width).arg(anchor, clipped)));
                if (page.page == 1 && width == 1100)
                    scene.app->historyColumns()->reset();
            }
        }
    }
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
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

    // Several translated filter summaries can fill more than one line.
    auto *filter = scene.item(QStringLiteral("dutyCommunityTypeFilter"), true);
    QVERIFY(filter && filter->parentItem());
    const auto *flow = filter->parentItem();
    const qreal initialHeight = flow->height();
    const auto selectFilter = [dialog](const QString &key, const QVariantList &values) {
        return QMetaObject::invokeMethod(dialog, "setFilter", Q_ARG(QVariant, key), Q_ARG(QVariant, values));
    };
    QVERIFY(selectFilter(QStringLiteral("type"), {QStringLiteral("macro"), QStringLiteral("reminder")}));
    QVERIFY(selectFilter(QStringLiteral("region"), {QStringLiteral("GLOBAL"), QStringLiteral("TC")}));
    QVERIFY(selectFilter(QStringLiteral("language"), {QStringLiteral("zh-Hant"), QStringLiteral("en")}));
    const QStringList filters{QStringLiteral("dutyCommunitySearch"), QStringLiteral("dutyCommunityTypeFilter"),
                              QStringLiteral("dutyCommunityJobFilter"), QStringLiteral("dutyCommunityRegionFilter"),
                              QStringLiteral("dutyCommunityLanguageFilter"), QStringLiteral("dutyCommunityResetFilters")};
    QTRY_VERIFY2(outside(scene, flow, filters).isEmpty(), qPrintable(outside(scene, flow, filters).join(u'\n')));
    auto *frame = dialog->property("contentItem").value<QQuickItem *>();
    QVERIFY(frame);
    const QStringList commands{QStringLiteral("dutyCommunityImportMenu"), QStringLiteral("dutyCommunityNewMenu")};
    QTRY_VERIFY2(outside(scene, frame, commands).isEmpty(), qPrintable(outside(scene, frame, commands).join(u'\n')));
    QTRY_VERIFY(boundsIn(flow, frame).right() <= boundsIn(scene.item(commands.first(), true), frame).left());
    auto *choices = filter->property("menu").value<QObject *>();
    QVERIFY(choices && QMetaObject::invokeMethod(choices, "open"));
    QTRY_VERIFY(choices->property("opened").toBool());
    auto *choiceContent = choices->property("contentItem").value<QQuickItem *>();
    QVERIFY(choiceContent);
    QTRY_VERIFY(scene.item(QStringLiteral("multiFilterOption_macro"), true));
    QString clipped;
    QTRY_VERIFY2(labelsFit(choiceContent, clipped), qPrintable(clipped));
    QVERIFY(QMetaObject::invokeMethod(choices, "close"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "resetFilters"));
    QTRY_COMPARE(flow->height(), initialHeight);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// Even long duty names should be readable directly in the rail, as should the insert menu's explanations.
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

    // The rail rebuilds its delegates when the new entry arrives.
    QTRY_VERIFY([&] {
        auto *label = visibleText(scene.mainWindow()->contentItem(), longName);
        auto *scope = ancestorNamed(label, QStringLiteral("dutyCommunityScope"));
        return scope && label->width() > 0 && !label->property("truncated").toBool()
            && label->property("contentWidth").toReal() <= label->width() + 1
            && label->property("contentHeight").toReal() <= label->height() + 1
            && boundsIn(label, scope).bottom() <= scope->height() + 1;
    }());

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
                 QStringLiteral("1 record doesn't count toward progress yet. Choose a character for automatic assignment."));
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
    QCOMPARE(help->property("text").toString(), QStringLiteral("Help support other regions"));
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
        "You'll be asked about 1 more character after this one.");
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
