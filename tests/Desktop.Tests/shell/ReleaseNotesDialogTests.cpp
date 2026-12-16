// The 发行说明 dialog and the 关于 tab's notes, in the shipping Main.qml: when the dialog waits
// (onboarding, another modal, a hidden window), its long text and keyboard, and how the 关于 tab
// reopens the notes. The rest of the shell's dialogs are ShellDialogTests.cpp.

#include "DesktopTestRunner.h"
#include "ShellWindowFixture.h"
#include "CollectorRefusalTestSupport.h"
#include "TestFonts.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "ReleaseNotesController.h"
#include "LanguageManager.h"
#include "Formatters.h"
#include "IBackend.h"
#include "JobCatalog.h"
#include "RoleCatalog.h"
#include "RunFormValidator.h"

#include <QDateTime>
#include <QDir>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <functional>
#include <memory>
#include <utility>

namespace {
class ReleaseNotesDialogTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerShippingQml());
    }
    void releaseNotesWaitForOnboardingAndAcknowledgeOnEscape()
    {
        Shell shell;
        mr::ReleaseNotesController notes(&shell.settings, "1.7.2", "## [1.7.2]\n- Offline notes");
        shell.releaseNotes = &notes;
        shell.firstStart = true;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        auto *guide = shell.named(QStringLiteral("baselineDialog"));
        auto *dialog = shell.named(QStringLiteral("releaseNotesDialog"));
        QVERIFY(guide && dialog);
        QTRY_VERIFY(guide->property("visible").toBool());
        QTest::qWait(450);
        QVERIFY(!dialog->property("visible").toBool());
        QVERIFY(notes.pending());
        shell.controller->completeFirstRun();
        QVERIFY(QMetaObject::invokeMethod(guide, "close"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(QTest::qWaitForWindowExposed(shell.window()));
        QTest::keyClick(shell.window(), Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!notes.pending());
        QCOMPARE(shell.settings.releaseNotesSeenVersion(), QStringLiteral("1.7.2"));
        QTest::qWait(400);
        QVERIFY(!dialog->property("visible").toBool());
    }

    void releaseNotesWaitForOtherModalAndVisibleWindow()
    {
        Shell shell;
        mr::ReleaseNotesController notes(&shell.settings, "1.7.2", "## [1.7.2]\n- Offline notes");
        shell.releaseNotes = &notes;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        auto *dialog = shell.named(QStringLiteral("releaseNotesDialog"));
        auto *disclosure = shell.named(QStringLiteral("disclosureDialog"));
        if (!dialog || !disclosure) {
            QTest::qFail("The shell has no release notes or disclosure dialog", __FILE__, __LINE__);
            return;
        }
        QVERIFY(QMetaObject::invokeMethod(disclosure, "openDialog"));
        QTest::qWait(450);
        QVERIFY(!dialog->property("visible").toBool());
        shell.window()->hide();
        QVERIFY(QMetaObject::invokeMethod(disclosure, "close"));
        QTest::qWait(450);
        QVERIFY(!dialog->property("visible").toBool());
        shell.window()->showMinimized();
        QTest::qWait(450);
        QVERIFY(!dialog->property("visible").toBool());
        shell.window()->showNormal();
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(shell.click(QStringLiteral("releaseNotesAcknowledge")));
        QTRY_VERIFY(!notes.pending());
    }

    void releaseNotesLongTextAndKeyboard_data()
    {
        QTest::addColumn<QString>("style");
        QTest::addColumn<QString>("theme");
        QTest::newRow("classic-dark") << "classic" << "dark";
        QTest::newRow("classic-light") << "classic" << "light";
        QTest::newRow("eorzea-dark") << "eorzea" << "dark";
        QTest::newRow("eorzea-light") << "eorzea" << "light";
        QTest::newRow("harendotes-dark") << "harendotes" << "dark";
        QTest::newRow("harendotes-light") << "harendotes" << "light";
    }

    void releaseNotesLongTextAndKeyboard()
    {
        QFETCH(QString, style);
        QFETCH(QString, theme);
        Shell shell;
        shell.settings.setUiStyle(style);
        const QString longNotes = QStringLiteral("## [1.7.2]\n### 改进\n")
            + QString::fromUtf8("- 更新内容支持离线阅读，较长的说明自动换行，关闭按钮始终可见。\n").repeated(65);
        mr::ReleaseNotesController notes(&shell.settings, "1.7.2", longNotes);
        shell.releaseNotes = &notes;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        shell.controller->setThemeMode(theme);
        shell.window()->resize(1100, 720);
        auto *dialog = shell.named(QStringLiteral("releaseNotesDialog"));
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *scroll = shell.item(QStringLiteral("releaseNotesScroll"));
        auto *button = shell.item(QStringLiteral("releaseNotesAcknowledge"));
        auto *detailButton = shell.item(QStringLiteral("releaseNotesDetails_0"));
        auto *text = shell.item(QStringLiteral("releaseNotesDetail_0"));
        auto *close = shell.item(QStringLiteral("releaseNotesClose"));
        QVERIFY(scroll && button && text && detailButton && close);
        QTRY_VERIFY(scroll->property("contentHeight").toReal() > scroll->height());
        const auto buttonBottom = button->mapToScene(QPointF(button->width(), button->height()));
        QVERIFY(buttonBottom.y() < shell.window()->height());
        QVERIFY(buttonBottom.x() < shell.window()->width());
        QTRY_VERIFY(button->hasActiveFocus());
        QVERIFY(QTest::qWaitForWindowExposed(shell.window()));
        QTest::keyClick(shell.window(), Qt::Key_Tab);
        QTRY_VERIFY(close->hasActiveFocus());
        QTest::keyClick(shell.window(), Qt::Key_Tab);
        QTRY_VERIFY(detailButton->hasActiveFocus());
        QTest::keyClick(shell.window(), Qt::Key_Space);
        QTRY_VERIFY(text->isVisible());
        QCOMPARE(text->property("text").toString(), notes.entries().constFirst().toMap().value("detail").toString());
        QTest::keyClick(shell.window(), Qt::Key_Tab);
        QTRY_VERIFY(text->hasActiveFocus());
        QTest::keyClick(shell.window(), Qt::Key_Backtab);
        QTRY_VERIFY(detailButton->hasActiveFocus());
        QTest::keyClick(shell.window(), Qt::Key_Return);
        QTRY_VERIFY(!text->isVisible());
        QTest::keyClick(shell.window(), Qt::Key_Backtab);
        QTRY_VERIFY(close->hasActiveFocus());
        QTest::keyClick(shell.window(), Qt::Key_Backtab);
        QTRY_VERIFY(button->hasActiveFocus());
        auto *lastDetail = shell.item(QStringLiteral("releaseNotesDetails_64"));
        QVERIFY(lastDetail);
        for (int step = 0; step < 70 && !lastDetail->hasActiveFocus(); ++step) {
            QTest::keyClick(shell.window(), Qt::Key_Tab);
            QCoreApplication::processEvents();
        }
        QTRY_VERIFY(lastDetail->hasActiveFocus());
        const auto focusTop = lastDetail->mapToItem(scroll, QPointF(0, 0));
        QVERIFY2(focusTop.y() >= -1 && focusTop.y() + lastDetail->height() <= scroll->height() + 1,
                 "Tab focus must scroll the final detail control into view");
        QVERIFY(scroll->property("contentY").toReal() > 0);
        QTest::keyClick(shell.window(), Qt::Key_Tab);
        QTRY_VERIFY(button->hasActiveFocus());
        scroll->setProperty("contentY", scroll->property("contentHeight").toReal() - scroll->height());
        QTest::qWait(100);
        QVERIFY(button->isVisible());
        const QString evidence = qEnvironmentVariable("MR_RELEASE_NOTES_EVIDENCE_DIR");
        if (!evidence.isEmpty()) {
            QDir().mkpath(evidence);
            QVERIFY(shell.window()->grabWindow().save(evidence + "/long-" + style + "-" + theme + ".png"));
        }
        QTest::keyClick(shell.window(), Qt::Key_Space);
        QTRY_VERIFY(!notes.pending());
    }

    void releaseNotesEntryTextSharesFirstBaseline_data()
    {
        releaseNotesLongTextAndKeyboard_data();
    }

    void releaseNotesEntryTextSharesFirstBaseline()
    {
        QFETCH(QString, style);
        QFETCH(QString, theme);
        Shell shell;
        shell.settings.setUiStyle(style);
        const QString version = QStringLiteral("9.0.0-beta.1");
        const QString changelog = QStringLiteral("## [9.0.0-beta.1]\n### 改进\n- 固定的排版示例。\n### 修复\n- 第二条排版示例。\n");
        mr::ReleaseNotesController notes(&shell.settings, version, changelog);
        shell.releaseNotes = &notes;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        shell.controller->setThemeMode(theme);
        shell.window()->resize(1100, 720);
        // 使用固定的可见标签，不让当前版本是否带展示注释影响布局覆盖。
        QVariantList entries = notes.entries();
        QCOMPARE(entries.size(), 2);
        for (int i = 0; i < entries.size(); ++i) {
            auto entry = entries[i].toMap();
            entry.insert(QStringLiteral("tag"), i == 0 ? QStringLiteral("改进") : QStringLiteral("修复"));
            entries[i] = entry;
        }
        const NotesPresentation presented(shell, notes, entries);
        QVERIFY2(presented.error.isEmpty(), qPrintable(presented.error));
        QObject *dialog = presented.dialog;
        QTRY_VERIFY(dialog->property("opened").toBool());

        const auto baseline = [](QQuickItem *item) {
            return item->mapToScene(QPointF(0, item->baselineOffset())).y();
        };
        for (const QVariant &value : std::as_const(entries)) {
            const QVariantMap entry = value.toMap();
            if (entry.value("highlight").toBool() || entry.value("tag").toString().isEmpty())
                continue;
            const QString id = entry.value("id").toString();
            auto *tag = shell.item("releaseNotesTag_" + id);
            auto *title = shell.item("releaseNotesTitle_" + id);
            auto *details = shell.item("releaseNotesDetails_" + id);
            QVERIFY(tag && title && details);
            QVERIFY(tag->isVisible());
            auto *buttonText = findVisualItem(details, QStringLiteral("buttonLabel"));
            QVERIFY(buttonText);
            QTRY_VERIFY(qAbs(baseline(tag) - baseline(title)) <= 0.5);
            QTRY_VERIFY(qAbs(baseline(buttonText) - baseline(title)) <= 0.5);
        }

        // A wrapped heading keeps the tag and action beside its first line.
        auto *title = shell.item(QStringLiteral("releaseNotesTitle_0"));
        auto *tag = shell.item(QStringLiteral("releaseNotesTag_0"));
        auto *details = shell.item(QStringLiteral("releaseNotesDetails_0"));
        QVERIFY(title && tag && details);
        auto *buttonText = findVisualItem(details, QStringLiteral("buttonLabel"));
        QVERIFY(buttonText);
        title->setProperty("text", QString::fromUtf8("较长的更新标题换行后，标签与详细按钮仍应对齐首行文字。").repeated(3));
        QTRY_VERIFY(title->property("lineCount").toInt() > 1);
        QTRY_VERIFY(qAbs(baseline(tag) - baseline(title)) <= 0.5);
        QTRY_VERIFY(qAbs(baseline(buttonText) - baseline(title)) <= 0.5);
        const QString evidence = qEnvironmentVariable("MR_RELEASE_NOTES_EVIDENCE_DIR");
        if (!evidence.isEmpty()) {
            QDir().mkpath(evidence);
            QVERIFY(shell.window()->grabWindow().save(evidence + "/aligned-wrapped-" + style + "-" + theme + ".png"));
        }
    }

    void releaseNotesListOnlyShownEntriesAndCompactCuratedFixes()
    {
        Shell shell;
        const QString version = QStringLiteral("9.0.0-beta.1");
        const QString changelog = QStringLiteral(
            "## [9.0.0-beta.1]\n### 新增\n- **新功能。**说明。\n### 修复\n- **修复一。**说明。\n"
            "- 修复二没有整理过的标题。\n### 构建与发布\n- 打包检查。\n");
        mr::ReleaseNotesController notes(&shell.settings, version, changelog);
        shell.releaseNotes = &notes;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        shell.window()->resize(1100, 720);
        // The fixture stands in for presentation.json: the second fix is not curated,
        // the build entry is hidden.
        QVariantList entries = notes.entries();
        QCOMPARE(entries.size(), 4);
        for (int i = 0; i < entries.size(); ++i) {
            auto entry = entries[i].toMap();
            entry.insert(QStringLiteral("curated"), i != 2);
            entry.insert(QStringLiteral("tag"), i != 2 ? QStringLiteral("标签") : QString());
            entry.insert(QStringLiteral("hidden"), i == 3);
            entries[i] = entry;
        }
        const NotesPresentation presented(shell, notes, entries);
        QVERIFY2(presented.error.isEmpty(), qPrintable(presented.error));
        QObject *dialog = presented.dialog;
        QTRY_VERIFY(dialog->property("opened").toBool());

        QVERIFY(shell.item(QStringLiteral("releaseNotesTitle_0")));
        QVERIFY(shell.item(QStringLiteral("releaseNotesTitle_1")));
        QVERIFY(shell.item(QStringLiteral("releaseNotesTitle_2")));
        QVERIFY(!shell.item(QStringLiteral("releaseNotesTitle_3")));
        const QString counts = shell.item(QStringLiteral("releaseNotesCounts"))->property("text").toString();
        QVERIFY2(counts.contains(QString::fromUtf8("新增 1 项")) && counts.contains(QString::fromUtf8("修复 2 项"))
                     && counts.contains(QString::fromUtf8("另有 1 项改动未列出"))
                     && !counts.contains(QString::fromUtf8("构建与发布")),
                 qPrintable(counts));

        // 新增 and an uncurated fix keep their one-line summary; a curated fix shows it
        // only once expanded.
        QVERIFY(shell.item(QStringLiteral("releaseNotesSummary_0"))->isVisible());
        QVERIFY(shell.item(QStringLiteral("releaseNotesSummary_2"))->isVisible());
        auto *fixSummary = shell.item(QStringLiteral("releaseNotesSummary_1"));
        QVERIFY(fixSummary && !fixSummary->isVisible());
        QVERIFY(shell.click(QStringLiteral("releaseNotesDetails_1")));
        QTRY_VERIFY(fixSummary->isVisible());
        QTRY_VERIFY(shell.item(QStringLiteral("releaseNotesDetail_1"))->isVisible());
        QCOMPARE(shell.item(QStringLiteral("releaseNotesDetail_1"))->property("text").toString(),
                 QString::fromUtf8("说明。"));
    }

    void aboutReopensReadNotesAndNavigatesToLanguageWithoutChangingIt()
    {
        Shell shell;
        shell.enableLanguage = true;
        const QString version = QStringLiteral("9.0.0-beta.1");
        const QString changelog = QStringLiteral("## [9.0.0-beta.1]\n### 新增\n- 界面语言设置。\n### 修复\n- ")
            + QStringLiteral("用于检查展开详情、滚动与重新打开的完整说明。").repeated(40);
        shell.settings.setReleaseNotesSeenVersion(version);
        mr::ReleaseNotesController notes(&shell.settings, version, changelog);
        QVERIFY(!notes.pending());
        shell.releaseNotes = &notes;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QVERIFY(QTest::qWaitForWindowExposed(shell.window()));
        // Exercise the language action even when the current release has no language entry.
        // The proxy supplies fixture presentation only; acknowledgement still uses the real controller.
        QVariantList entries = notes.entries();
        QCOMPARE(entries.size(), 2);
        auto languageEntry = entries[0].toMap();
        languageEntry.insert(QStringLiteral("highlight"), true);
        languageEntry.insert(QStringLiteral("action"), QStringLiteral("language-settings"));
        entries[0] = languageEntry;
        const NotesPresentation presented(shell, notes, entries);
        QVERIFY2(presented.error.isEmpty(), qPrintable(presented.error));
        QObject *dialog = presented.dialog;
        shell.controller->navigate(5);
        QVERIFY(shell.click(QStringLiteral("settingsTab_about")));
        QVERIFY(shell.click(QStringLiteral("aboutCurrentReleaseNotesButton")));
        auto *scroll = shell.item(QStringLiteral("releaseNotesScroll"));
        auto *detail = shell.item(QStringLiteral("releaseNotesDetail_1"));
        QVERIFY(scroll && detail);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(shell.click(QStringLiteral("releaseNotesDetails_1")));
        QTRY_VERIFY(detail->isVisible());
        const QString evidence = qEnvironmentVariable("MR_RELEASE_NOTES_EVIDENCE_DIR");
        if (!evidence.isEmpty()) {
            QTest::qWait(80);
            QDir().mkpath(evidence);
            QVERIFY(shell.window()->grabWindow().save(evidence + "/expanded-current-notes.png"));
        }
        scroll->setProperty("contentY", 120);
        QTest::keyClick(shell.window(), Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(shell.settings.releaseNotesSeenVersion(), version);
        QVERIFY(shell.click(QStringLiteral("aboutCurrentReleaseNotesButton")));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTRY_VERIFY(!detail->isVisible());
        QTRY_COMPARE(scroll->property("contentY").toReal(), 0.0);
        const QString languageBefore = shell.language->code();
        QVERIFY(shell.click(QStringLiteral("releaseNotesLanguageSettings")));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        auto *general = shell.item(QStringLiteral("settingsGeneralTab"));
        auto *choices = shell.item(QStringLiteral("uiLanguageSettingControl"));
        QVERIFY(general && choices);
        QTRY_VERIFY(general->isVisible());
        QTRY_VERIFY(choices->isAncestorOf(shell.window()->activeFocusItem()));
        // Unchosen languages stay full size and opacity: a scaled native-rendered label
        // blurs and a faded one was hard to read (owner, 2026-10-21).
        QList<QQuickItem *> options;
        std::function<void(QQuickItem *)> collect = [&](QQuickItem *at) {
            const auto children = at->childItems();
            for (QQuickItem *child : children) {
                if (child->metaObject()->indexOfProperty("resting") >= 0)
                    options.append(child);
                collect(child);
            }
        };
        collect(choices);
        QCOMPARE(options.size(), 4);
        for (QQuickItem *option : options) {
            QTRY_COMPARE(option->scale(), 1.0);
            QCOMPARE(option->opacity(), 1.0);
        }
        QCOMPARE(shell.language->code(), languageBefore);
        QCOMPARE(shell.settings.releaseNotesSeenVersion(), version);
    }

    void aboutHidesCurrentNotesWhenTheExactSectionIsMissing()
    {
        Shell shell;
        mr::ReleaseNotesController notes(&shell.settings, "1.7.3", "## [1.7.2]\n- Old");
        shell.releaseNotes = &notes;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        shell.controller->navigate(5);
        QVERIFY(shell.click(QStringLiteral("settingsTab_about")));
        QVERIFY(!shell.item(QStringLiteral("aboutCurrentReleaseNotesButton"))->isVisible());
    }

    void releaseNotesSuppressedInHarness()
    {
        Shell shell;
        mr::ReleaseNotesController notes(&shell.settings, "1.7.2", "## [1.7.2]\nOffline");
        shell.releaseNotes = &notes;
        shell.suppressReleaseNotes = true;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QTest::qWait(450);
        QVERIFY(!shell.named(QStringLiteral("releaseNotesDialog"))->property("visible").toBool());
        QVERIFY(notes.pending());
    }

};
} // namespace

MR_DESKTOP_TEST_SUITE(ReleaseNotesDialog)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    // 离屏平台不枚举 Windows 字体；显式加载系统中文字体用于长正文截图验收。
    mrtest::useWindowsFonts({"Fonts/msyh.ttc"});
    ReleaseNotesDialogTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ReleaseNotesDialogTests.moc"