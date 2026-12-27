// The production ImportRecordsDialog over a real controller: keyboard, focus, IME and autocomplete,
// column mapping, pages, templates, the entry-mode and region pickers and the batch after a commit.
// Split from ImportRecordsControllerTests.cpp; the dialog at its minimum size is
// ImportDialogMinimumSizeTests.cpp.

#include "DesktopTestRunner.h"
#include "ImportControllerTestSupport.h"
#include "ImportDialogSceneFixture.h"
#include "ImportThemeState.h"
#include "TestFonts.h"
#include "ImportRecordsController.h"
#include "DutyCatalog.h"
#include "GameNames.h"
#include "LanguageManager.h"

#include <QCoreApplication>
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QtTest/qtestwheel.h>
#include <utility>

namespace {
using mrtest::ImportThemeState;

/// The application object as far as the dialog's default region reads it.
class ImportAppState : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool dark MEMBER dark NOTIFY changed)
    Q_PROPERTY(QString recordRegion MEMBER recordRegion NOTIFY changed)
public:
    bool dark = false;
    QString recordRegion;
Q_SIGNALS:
    void changed();
};
} // namespace

namespace {
class ImportDialogInteractionTests : public QObject
{
    Q_OBJECT

private:
    static void verifyPagedKeyboard(mr::ImportRecordsController &controller, QObject *dialog,
                                    QQuickItem *list, QQuickItem *selectAll, QQuickItem *nextPage,
                                    QQuickItem *job, QQuickWindow *window)
    {
        QCOMPARE(dialog->property("unknownJobCount").toInt(), 0);
        QVERIFY(job->property("currentIndex").toInt() > 0);
        QCOMPARE(dialog->property("pageCount").toInt(), 21);
        QCOMPARE(dialog->property("pageRows").toList().size(), 100);
        QVERIFY(selectAll->property("text").toString().contains(QStringLiteral("整批")));
        controller.setAllImportableSelected(false);
        selectAll->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(controller.selectedCount(), 2090);
        QVERIFY(QMetaObject::invokeMethod(dialog, "selectRow", Q_ARG(QVariant, 99)));
        list->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_COMPARE(controller.currentRow(), 100);
        QTRY_COMPARE(dialog->property("reviewPage").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Up);
        QTRY_COMPARE(controller.currentRow(), 99);
        QTRY_COMPARE(dialog->property("reviewPage").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(controller.currentRow(), 100);
        QTRY_COMPARE(dialog->property("reviewPage").toInt(), 1);
        QVERIFY(QMetaObject::invokeMethod(dialog, "choosePage", Q_ARG(QVariant, 20)));
        QTRY_COMPARE(dialog->property("reviewPage").toInt(), 20);
        QCOMPARE(dialog->property("pageRows").toList().size(), 90);
        QVERIFY(!nextPage->isEnabled());
        QCOMPARE(controller.selectedCount(), 2090);
        QVERIFY(QMetaObject::invokeMethod(dialog, "selectRow", Q_ARG(QVariant, 2089)));
    }

    static void verifyAndFillColumnMapping(QQuickWindow *window, QQuickItem *mappingOpen,
                                          QObject *mappingDialog, QQuickItem *mapDuty,
                                          QQuickItem *mapEntry, QQuickItem *mappingApply)
    {
        QTRY_VERIFY(mappingOpen->isVisible() && mappingOpen->isEnabled());
        QVERIFY(!mappingDialog->property("visible").toBool());
        QVERIFY(QRect(0, 0, window->width(), window->height()).contains(itemCenter(mappingOpen)));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(mappingOpen));
        QTRY_VERIFY(mappingDialog->property("visible").toBool());
        QTRY_VERIFY(mapDuty->isVisible() && mapDuty->isEnabled());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(mapDuty));
        QTRY_VERIFY(mapDuty->hasActiveFocus());
        QGuiApplication::clipboard()->setText(QStringLiteral("活动"));
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
        QTRY_COMPARE(mapDuty->property("text").toString(), QStringLiteral("活动"));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(mapEntry));
        QTRY_VERIFY(mapEntry->hasActiveFocus());
        QGuiApplication::clipboard()->setText(QStringLiteral("入场情况"));
        QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
        QTRY_COMPARE(mapEntry->property("text").toString(), QStringLiteral("入场情况"));
        for (QQuickItem *item : {mapDuty, mapEntry, mappingApply}) {
            const auto rect = item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
            QVERIFY(rect.left() >= 0 && rect.right() <= window->width());
            QVERIFY(rect.top() >= 0 && rect.bottom() <= window->height());
        }
        const QString evidence = qEnvironmentVariable("MR_IMPORT_ENTRY_SCREENSHOTS");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(
                QStringLiteral("mapping-%1.png").arg(QString::fromLatin1(QTest::currentDataTag())))));
        }
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
#ifdef Q_OS_WIN
        // 与生产离屏入口一致，注册本机中文字体后才能检查截图与像素中的文字。
        QVERIFY2(!mrtest::useWindowsFonts({"Fonts/msyh.ttc"}).isEmpty(), "Cannot load the system CJK font for the dialog tests");
#endif
    }

    void templateDialogLayoutAndKeyboard_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<bool>("compact");
        QTest::newRow("light-normal") << false << false;
        QTest::newRow("dark-normal") << true << false;
        QTest::newRow("light-compact") << false << true;
        QTest::newRow("dark-compact") << true << true;
    }

    void templateDialogLayoutAndKeyboard()
    {
        QFETCH(bool, dark);
        QFETCH(bool, compact);
        mr::ImportRecordsController controller;
        ImportThemeState theme;
        theme.dark = dark;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.open(980, 640, "ImportTemplateProbe.qml"), qPrintable(scene.qml.errors));
        auto *window = scene.window();
        QVERIFY(window);
        if (compact)
            window->resize(680, 520);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *open = scene.find("importTemplatesOpen");
        auto *choose = scene.find("importChooseFiles");
        auto *dialog = scene.find<QObject>("importRecordsDialog");
        auto *templates = scene.find<QObject>("importTemplatesDialog");
        auto *excel = scene.find("importSaveExcelTemplate");
        auto *json = scene.find("importSaveJsonTemplate");
        auto *help = scene.find("importTemplateHelp");
        auto *scroll = scene.find("importTemplateHelpScroll");
        QVERIFY(open && choose && dialog && templates && excel && json && help && scroll);
        QTest::qWait(150);
        QVERIFY(open->isVisible() && choose->isVisible());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(open));
        QTRY_VERIFY(templates->property("opened").toBool());
        QVERIFY(excel->isVisible() && json->isVisible());
        QVERIFY(scroll->height() > 70);
        QVERIFY(help->property("text").toString().contains(QStringLiteral("JSON")));
        for (QQuickItem *item : {excel, json, scroll}) {
            const auto rect = item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
            QVERIFY(rect.left() >= 0 && rect.right() <= window->width());
            QVERIFY(rect.top() >= 0 && rect.bottom() <= window->height());
        }
        excel->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(json->hasActiveFocus());
        const QString evidence = qEnvironmentVariable("MR_IMPORT_TEMPLATE_SCREENSHOTS");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            const QString name = QStringLiteral("templates-%1-%2.png").arg(dark ? QStringLiteral("dark") : QStringLiteral("light"), compact ? QStringLiteral("compact") : QStringLiteral("normal"));
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(name)));
        }
        auto *flickable = qobject_cast<QQuickItem *>(scroll->property("contentItem").value<QObject *>());
        QVERIFY(flickable);
        QTRY_VERIFY(flickable->property("contentHeight").toReal() > flickable->height());
        for (int step = 0; step < 10; ++step) {
            QTest::wheelEvent(window, itemCenter(scroll), QPoint(0, -1200));
            QTest::qWait(100);
        }
        QTRY_VERIFY(flickable->property("contentY").toReal()
                    >= flickable->property("contentHeight").toReal() - flickable->height() - 1);
        if (!evidence.isEmpty()) {
            const QString name = QStringLiteral("templates-%1-%2-bottom.png").arg(dark ? QStringLiteral("dark") : QStringLiteral("light"), compact ? QStringLiteral("compact") : QStringLiteral("normal"));
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(name)));
        }
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!templates->property("visible").toBool());
        QVERIFY(dialog->property("visible").toBool());
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }

    void allImportedReturnsToSourceSelection_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void allImportedReturnsToSourceSelection()
    {
        QFETCH(bool, dark);
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, singleRowPreview(QJsonObject{{"duty_name", QStringLiteral("合成副本")}}));
        ImportThemeState theme;
        theme.dark = dark;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.open(980, 640, "ImportCleanupProbe.qml"), qPrintable(scene.qml.errors));
        auto *window = scene.window();
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        auto *commit = scene.find("importCommit");
        auto *choose = scene.find("importChooseFiles");
        auto *status = scene.find("importStatus");
        auto *reflection = scene.find("importReflectionText");
        QVERIFY(commit && choose && status && reflection);
        controller.setOwnRecordsConfirmed(true);
        controller.commit();
        backend.calls.last().reply->failTransport(QStringLiteral("ERR_INTERNAL"), QStringLiteral("尚未确认"));
        QVERIFY(controller.pendingCommitConfirmation());
        QCOMPARE(controller.rows().size(), 1);
        const QString id = backend.calls.last().requestId;
        const QJsonObject request = backend.calls.last().payload;
        controller.commit();
        QCOMPARE(backend.calls.last().requestId, id);
        QCOMPARE(backend.calls.last().payload, request);
        answer(backend, {{"imported_count", 1}, {"rows", QJsonArray{QJsonObject{{"row_number", 1}, {"status", "imported"}}}}});
        QVERIFY(controller.rows().isEmpty());
        QVERIFY(controller.currentCandidate().isEmpty());
        QVERIFY(controller.currentEvidence().isEmpty());
        QVERIFY(controller.sourceKind().isEmpty());
        QVERIFY(controller.sourceLabel().isEmpty());
        QCOMPARE(controller.sourceImageCount(), 0);
        QVERIFY(!controller.pendingCommitConfirmation());
        QTRY_VERIFY(!commit->isVisible());
        QTRY_VERIFY(!reflection->isVisible());
        QTRY_VERIFY(choose->isVisible() && choose->isEnabled());
        QTRY_VERIFY(status->isVisible());
        QVERIFY(status->property("text").toString().contains(QStringLiteral("已导入 1 条")));
        QTest::qWait(100);
        const QRectF bounds(QPointF(), QSizeF(window->width(), window->height()));
        QVERIFY(bounds.contains(QRectF(status->mapToScene(QPointF()), QSizeF(status->width(), status->height()))));
        QVERIFY(bounds.contains(QRectF(choose->mapToScene(QPointF()), QSizeF(choose->width(), choose->height()))));
        const QString evidence = qEnvironmentVariable("MR_IMPORT_REVIEW_EVIDENCE_DIR");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(QStringLiteral("import-cleared-%1.png").arg(dark ? "dark" : "light"))));
        }
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join('\n')));
        controller.revalidate(); // A cleared source must not resurrect imported rows.
        QCOMPARE(backend.calls.size(), 3);
        controller.importText(QStringLiteral("副本\n新批次"));
        QCOMPARE(backend.calls.last().type, QStringLiteral("PreviewRunImport"));
        QCOMPARE(backend.calls.last().payload.value("text").toString(), QStringLiteral("副本\n新批次"));
    }

    void tabSeparatesColumnsInManualPaste()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        ImportThemeState theme;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.open(980, 640, "ImportPasteTab.qml"), qPrintable(scene.qml.errors));
        auto *window = scene.window();
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        auto *dialog = scene.find<QObject>("importRecordsDialog");
        auto *open = scene.find("importManualPasteOpen");
        auto *paste = scene.find("importPastedText");
        QVERIFY(dialog && open && paste);
        QTRY_VERIFY(dialog->property("opened").toBool() && open->isVisible());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(open));
        QTRY_VERIFY(paste->isVisible());
        paste->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(paste->hasActiveFocus());
        typeAscii(window, "A");
        QTest::keyClick(window, Qt::Key_Tab);
        typeAscii(window, "B");
        QCOMPARE(paste->property("text").toString(), QStringLiteral("A\tB"));
        QVERIFY(paste->hasActiveFocus());
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join('\n')));
    }

    void tabLeavesTheReviewedNoteAndFlushesItToItsOwnRow()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, singleRowPreview(QJsonObject{{"duty_name", QStringLiteral("合成副本")}}));
        ImportThemeState theme;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.open(980, 640, "ImportNoteTab.qml"), qPrintable(scene.qml.errors));
        auto *window = scene.window();
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        auto *dialog = scene.find<QObject>("importRecordsDialog");
        auto *field = scene.find("importReflectionText");
        QVERIFY(dialog && field);
        QTRY_VERIFY(dialog->property("opened").toBool());
        field->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(field->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        typeAscii(window, "review");
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(!field->hasActiveFocus());
        QCOMPARE(field->property("text").toString(), QStringLiteral("review"));
        QCOMPARE(field->property("editingRow").toInt(), -1);
        QCOMPARE(controller.currentCandidate().value("reflection_text").toString(), QStringLiteral("review"));
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join('\n')));
    }

    // Audit 2026-10-20 I3-6: 「取消识别 / 预览」 stops the work in flight. On a batch the user has
    // already reviewed it must not also close the dialog, which empties the batch when it opens again.
    void cancellingWorkOnAReviewedBatchKeepsTheDialogOpen_data()
    {
        QTest::addColumn<bool>("keyboard");
        QTest::addColumn<bool>("closeWhileWorking");
        QTest::newRow("button") << false << false;
        QTest::newRow("escape") << true << false;
        QTest::newRow("escape-then-explicit-close") << true << true;
    }

    void cancellingWorkOnAReviewedBatchKeepsTheDialogOpen()
    {
        QFETCH(bool, keyboard);
        QFETCH(bool, closeWhileWorking);
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, preview());
        controller.updateCandidate(0, {{"reflection_text", QStringLiteral("已核对的修改")}});
        ImportThemeState theme;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.open(1240, 800, "ImportCancelProbe.qml"), qPrintable(scene.qml.errors));
        auto *window = scene.window();
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        auto *dialog = scene.find<QObject>("importRecordsDialog");
        auto *cancel = scene.find("importCancel");
        QVERIFY(dialog && cancel);
        QTRY_VERIFY(dialog->property("opened").toBool());
        controller.revalidate();
        QVERIFY(controller.busy());
        QTest::qWait(50);
        if (keyboard)
            QTest::keyClick(window, Qt::Key_Escape);
        else
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(cancel));
        QTRY_VERIFY(!controller.busy());
        QKeyEvent repeat(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, QString(), true);
        QCoreApplication::sendEvent(window, &repeat);
        QTest::qWait(100);
        QVERIFY(dialog->property("visible").toBool());
        QCOMPARE(controller.rows().size(), 3);
        QCOMPARE(controller.currentCandidate().value("reflection_text").toString(), QStringLiteral("已核对的修改"));
        // Explicit close still exits during a new preview. Otherwise the same action exits when idle.
        if (closeWhileWorking) {
            controller.revalidate();
            QVERIFY(controller.busy());
            auto *close = scene.find("importClose");
            QVERIFY(close && close->isEnabled());
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(close));
        } else if (keyboard) {
            QTest::keyClick(window, Qt::Key_Escape);
        } else {
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(cancel));
        }
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(!controller.busy());
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join('\n')));
    }

    void entryModeReviewPreservesUnknownFalseAndTrue_data()
    {
        QTest::addColumn<QJsonValue>("sourceValue");
        QTest::addColumn<QJsonValue>("normalizedValue");
        QTest::addColumn<int>("expectedIndex");
        QTest::newRow("absent") << QJsonValue(QJsonValue::Undefined) << QJsonValue(QJsonValue::Null) << 0;
        QTest::newRow("null") << QJsonValue(QJsonValue::Null) << QJsonValue(QJsonValue::Null) << 0;
        QTest::newRow("blank") << QJsonValue(QStringLiteral("  ")) << QJsonValue(QJsonValue::Null) << 0;
        QTest::newRow("false") << QJsonValue(false) << QJsonValue(false) << 1;
        QTest::newRow("true") << QJsonValue(true) << QJsonValue(true) << 2;
        QTest::newRow("normal-text") << QJsonValue(QStringLiteral("正常")) << QJsonValue(false) << 1;
        QTest::newRow("late-text") << QJsonValue(QStringLiteral("中途")) << QJsonValue(true) << 2;
        QTest::newRow("invalid-text") << QJsonValue(QStringLiteral("随意")) << QJsonValue(QJsonValue::Undefined) << -1;
    }

    void entryModeReviewPreservesUnknownFalseAndTrue()
    {
        QFETCH(QJsonValue, sourceValue);
        QFETCH(QJsonValue, normalizedValue);
        QFETCH(int, expectedIndex);
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\t进入方式\n合成副本\t正常"));
        QJsonObject candidate{{"duty_name", QStringLiteral("合成副本")}};
        if (!sourceValue.isUndefined()) candidate.insert("joined_in_progress", sourceValue);
        QJsonObject run;
        if (!normalizedValue.isUndefined()) run.insert("joined_in_progress", normalizedValue);
        answer(backend, singleRowPreview(candidate, run));
        ImportThemeState theme;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.open(1240, 900, "ImportEntryModeProbe.qml"), qPrintable(scene.qml.errors));
        auto *window = scene.window();
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        auto *entry = scene.find("importEntryMode");
        QVERIFY(entry);
        QTRY_COMPARE(entry->property("currentIndex").toInt(), expectedIndex);
        const auto bounds = entry->mapRectToScene(QRectF(0, 0, entry->width(), entry->height()));
        QVERIFY(bounds.left() >= 0 && bounds.right() <= window->width());
        QVERIFY(bounds.top() >= 0 && bounds.bottom() <= window->height());
        if (expectedIndex == -1)
            QCOMPARE(entry->property("displayText").toString(), QStringLiteral("随意"));
        controller.revalidate();
        QCOMPARE(sentRows(backend).first().toObject(), candidate);
        answer(backend, singleRowPreview(candidate, run));
        for (int index : {2, 1, 0}) {
            QVERIFY(QMetaObject::invokeMethod(entry, "activated", Q_ARG(int, index)));
            const QJsonValue expected = index == 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(index == 2);
            controller.revalidate();
            const auto sent = sentRows(backend).first().toObject();
            QVERIFY(sent.contains("joined_in_progress"));
            QCOMPARE(sent.value("joined_in_progress"), expected);
            answer(backend, singleRowPreview(sent, {{"joined_in_progress", expected}}));
            QTRY_COMPARE(entry->property("currentIndex").toInt(), index);
        }
        const QString evidence = qEnvironmentVariable("MR_IMPORT_ENTRY_SCREENSHOTS");
        if (!evidence.isEmpty() && sourceValue == QJsonValue(QStringLiteral("正常"))) {
            QVERIFY(QDir().mkpath(evidence));
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(QStringLiteral("entry-review.png"))));
        }
    }

    // Audit 2026-11-03 H1-1 (decision): the dialog hands the controller the region the
    // dashboard shows, or 国服 when it shows every region or 未知区服.
    void dialogDefaultsImportsToTheDashboardRegion()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        ImportAppState app;
        app.recordRegion = QStringLiteral("TC");
        ImportDialogScene scene(controller, app);
        QVERIFY2(scene.load(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 1240; height: 800; visible: true
    ImportRecordsDialog {}
})", "ImportRegionProbe.qml"), qPrintable(scene.qml.errors));
        QTRY_COMPARE(controller.defaultRegion(), QStringLiteral("TC"));
        for (const auto &[shown, expected] : {std::pair{QString(), QStringLiteral("CN")},
                                              std::pair{QStringLiteral("UNKNOWN"), QStringLiteral("CN")},
                                              std::pair{QStringLiteral("GLOBAL"), QStringLiteral("GLOBAL")},
                                              std::pair{QStringLiteral("CN"), QStringLiteral("CN")}}) {
            app.recordRegion = shown;
            Q_EMIT app.changed();
            QTRY_COMPARE(controller.defaultRegion(), expected);
        }
        // The start page shows that region and lets the person pick another, which then
        // holds whatever the dashboard shows afterwards.
        auto *picker = scene.find<QObject>("importDefaultRegion");
        QVERIFY(picker);
        QTRY_COMPARE(picker->property("currentIndex").toInt(), 0);
        QVERIFY(QMetaObject::invokeMethod(picker, "activated", Q_ARG(int, 2)));
        QTRY_COMPARE(controller.defaultRegion(), QStringLiteral("GLOBAL"));
        QTRY_COMPARE(picker->property("currentIndex").toInt(), 2);
        app.recordRegion = QStringLiteral("TC");
        Q_EMIT app.changed();
        QTest::qWait(50);
        QCOMPARE(controller.defaultRegion(), QStringLiteral("GLOBAL"));
    }

    void localDutyAutocompletePreservesKeyboardAndIme_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<int>("width");
        QTest::newRow("compact-light") << false << 980;
        QTest::newRow("compact-dark") << true << 980;
        QTest::newRow("wide-light") << false << 1440;
        QTest::newRow("wide-dark") << true << 1440;
    }

    void localDutyAutocompletePreservesKeyboardAndIme()
    {
        QFETCH(bool, dark);
        QFETCH(int, width);
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, singleRowPreview({{"duty_name", QStringLiteral("赤土红沙")}}));
        const auto choices = controller.dutyChoices();
        QVERIFY(!choices.isEmpty());
        const QString query = QStringLiteral("赤土红沙");
        ImportThemeState theme;
        theme.dark = dark;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.open(980, 760, "ImportAutocompleteProbe.qml"), qPrintable(scene.qml.errors));
        auto *window = scene.window();
        QVERIFY(window);
        window->setWidth(width);
        window->setHeight(width == 980 ? 640 : 760);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *field = scene.find("importDutyName");
        auto *popup = scene.find<QObject>("importDutySuggestions");
        QVERIFY(field && popup);
        auto *ambiguity = scene.find("importDutyAmbiguityWarning");
        QVERIFY(ambiguity);
        QVERIFY(ambiguity->isVisible());
        field->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_VERIFY(popup->property("visible").toBool());
        QCOMPARE(field->property("suggestionIndex").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Escape);
        // The list fades out (~200 ms) before it is gone.
        QTRY_VERIFY(!popup->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QGuiApplication::clipboard()->setText(query);
        QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
        QTRY_VERIFY(popup->property("visible").toBool());
        const QVariantList suggestions = mrtest::qmlList(field->property("suggestions"));
        QVERIFY(suggestions.size() >= 11); // Eleven same-name modes, plus any longer matching name.
        QTest::keyClick(window, Qt::Key_Down);
        QCOMPARE(field->property("suggestionIndex").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Up);
        QCOMPARE(field->property("suggestionIndex").toInt(), 0);
        auto *list = scene.find("importDutySuggestionList");
        QVERIFY(list);
        const auto selectedInView = [list] {
            auto *content = list->property("contentItem").value<QQuickItem *>();
            if (!content) return false;
            const auto children = content->childItems();
            for (auto *item : children) {
                if (!item->isVisible() || !item->property("highlighted").toBool()) continue;
                const qreal y = item->mapToItem(list, QPointF()).y();
                return y >= -0.5 && y + item->height() <= list->height() + 0.5;
            }
            return false;
        };
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!popup->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Up);
        QCOMPARE(field->property("suggestionIndex").toInt(), int(suggestions.size()) - 1);
        QTest::qWait(400);
        QTRY_VERIFY(selectedInView());
        QTest::keyClick(window, Qt::Key_Down);
        for (int i = 0; i < 9; ++i) QTest::keyClick(window, Qt::Key_Down);
        QCOMPARE(field->property("suggestionIndex").toInt(), 9);
        QTest::qWait(400); // the first eight animated rows have reached their full height
        QTRY_VERIFY(selectedInView());
        QVERIFY(popup->property("height").toReal() <= 248);
        const QString evidence = qEnvironmentVariable("MR_TEST_EVIDENCE_DIR");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(QStringLiteral("import-autocomplete-%1-%2.png").arg(width).arg(dark ? "dark" : "light"))));
        }
        const auto chosen = suggestions[9].toMap();
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_COMPARE(controller.currentCandidate().value("duty_name").toString(), chosen.value("duty_name").toString());
        QCOMPARE(controller.currentCandidate().value("content_id").toInt(), chosen.value("content_id").toInt());
        QCOMPARE(controller.currentCandidate().value("duty_category").toString(), chosen.value("duty_category").toString());
        QVERIFY(!ambiguity->isVisible());
        QVERIFY(field->hasActiveFocus());
        QTRY_VERIFY(!popup->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Tab); // With no candidates, normal traversal remains available.
        QTRY_VERIFY(!field->hasActiveFocus());
        field->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
        QTRY_VERIFY(popup->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Tab, Qt::ShiftModifier);
        QTRY_VERIFY(!field->hasActiveFocus());
        QCOMPARE(field->property("text").toString(), query); // Shift+Tab never accepts a candidate.
        QCOMPARE(controller.currentCandidate().value("duty_name").toString(), query);
        field->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
        QTRY_VERIFY(popup->property("visible").toBool());
        QInputMethodEvent composing(QStringLiteral("候选输入中"), {});
        QCoreApplication::sendEvent(field, &composing);
        QTRY_VERIFY(!popup->property("visible").toBool());
        const QString beforeIme = field->property("text").toString();
        QTest::keyClick(window, Qt::Key_Down);
        QTest::keyClick(window, Qt::Key_Tab);
        QCOMPARE(field->property("text").toString(), beforeIme); // Tab never fills during composition.
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join('\n')));
    }

    void sameNamePreviewUsesResolvedIdentityAndRequiresAnExplicitChoiceForOtherModes()
    {
        for (const char *code : {"zh-CN", "zh-TW", "en", "ja"}) {
            mr::LanguageManager language(nullptr);
            language.initialize(QString::fromLatin1(code));
            ImportBackend backend;
            mr::ImportRecordsController controller;
            controller.setBackend(&backend);
            controller.importText(QStringLiteral("副本\n阿修罗歼灭战"));
            answer(backend, singleRowPreview(
                {{"duty_name", QStringLiteral("阿修罗歼灭战")}}, {{"content_id", 944}}));
            ImportThemeState theme;
            ImportDialogScene scene(controller, theme);
            language.attachEngine(&scene.qml.engine);
            scene.qml.engine.rootContext()->setContextProperty("Lang", &language);
            scene.qml.engine.rootContext()->setContextProperty("Names", mr::GameNames::shared());
            QVERIFY2(scene.open(980, 640, "ImportSameNameProbe.qml"), qPrintable(scene.qml.errors));
            auto *dialog = scene.find<QObject>("importRecordsDialog");
            QVERIFY(dialog);
            QVERIFY(dialog->property("candidateDutyLabel").toString().endsWith(QStringLiteral("944")));
            QVERIFY(!dialog->property("ambiguousDutyName").toBool());
            const auto resolve = [&](const QString &text) {
                QVariant result;
                if (!QMetaObject::invokeMethod(dialog, "catalogueDutyShownAs", Q_RETURN_ARG(QVariant, result),
                                               Q_ARG(QVariant, text)))
                    return QVariantMap();
                return mrtest::qmlMap(result);
            };
            const auto duty = mr::DutyCatalog::shared()->lookup(967);
            const QString recorded = duty.value("duty_name").toString();
            const QString shown = mr::GameNames::shared()->duty(967, recorded);
            QVERIFY(resolve(recorded).isEmpty());
            QVERIFY(resolve(shown).isEmpty());
            const QString label = shown + QStringLiteral(" · ") + QCoreApplication::translate("Theme", "编号 %1").arg(967);
            QCOMPARE(resolve(label).value("content_id").toInt(), 967);
            QCOMPARE(resolve(QStringLiteral("阿修罗歼灭战")).value("content_id").toInt(), 944);
        }
    }

    void pagedDialogPreservesWholeBatchAndKeyboard_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<bool>("narrow");
        QTest::newRow("light") << false << false;
        QTest::newRow("dark") << true << false;
        QTest::newRow("narrow") << false << true;
    }

    void pagedDialogPreservesWholeBatchAndKeyboard()
    {
        QFETCH(bool, dark);
        QFETCH(bool, narrow);
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.setBaselineLoaded(true); // The paged batch adds to the progress.
        controller.importText(QStringLiteral("副本\n合成副本"));
        QJsonObject all = pagedPreview(2090, 1, 2090);
        all.remove("page_info"); // UI projection test; transport pages are exercised separately above.
        answer(backend, all);
        controller.setOwnRecordsConfirmed(true);
        ImportThemeState theme;
        theme.dark = dark;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.open(1240, 800, "ImportPagingProbe.qml"), qPrintable(scene.qml.errors));
        auto *window = scene.window();
        QVERIFY(window);
        if (narrow) window->resize(980, 640);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *dialog = scene.find<QObject>("importRecordsDialog");
        auto *list = scene.find("importCandidates");
        auto *selectAll = scene.find("importSelectAll");
        auto *previousPage = scene.find("importPreviousPage");
        auto *nextPage = scene.find("importNextPage");
        auto *pageLabel = scene.find("importPageLabel");
        auto *commit = scene.find("importCommit");
        auto *job = scene.find("importJob");
        QVERIFY(dialog && list && selectAll && previousPage && nextPage && pageLabel && commit && job);
        verifyPagedKeyboard(controller, dialog, list, selectAll, nextPage, job, window);
        if (QTest::currentTestFailed()) return;

        controller.updateCandidate(2089, {{"reflection_text", QStringLiteral("末页编辑保留")}});
        controller.revalidate();
        const auto edited = sentRows(backend);
        QJsonObject reviewed = previewCandidates(edited);
        auto reviewedRows = reviewed.value("rows").toArray();
        const auto referenceRows = all.value("rows").toArray();
        for (int i = 0; i < reviewedRows.size(); ++i) {
            auto row = reviewedRows[i].toObject(); row.insert("run", referenceRows[i].toObject().value("run")); reviewedRows[i] = row;
        }
        reviewed.insert("rows", reviewedRows);
        answer(backend, reviewed);
        QTRY_COMPARE(controller.selectedCount(), 2090);
        QCOMPARE(controller.currentCandidate().value("reflection_text").toString(), QStringLiteral("末页编辑保留"));
        QTRY_COMPARE(dialog->property("reviewPage").toInt(), 20);
        QTest::qWait(150);
        for (QQuickItem *item : {previousPage, nextPage, pageLabel, commit}) {
            QVERIFY(item->isVisible());
            const auto rect = item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
            QVERIFY2(rect.left() >= 0 && rect.right() <= window->width() && rect.top() >= 0 && rect.bottom() <= window->height(), qPrintable(item->objectName()));
        }
        previousPage->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(window->activeFocusItem() && window->activeFocusItem() != previousPage);
        const QString evidence = qEnvironmentVariable("MR_IMPORT_PAGING_SCREENSHOTS");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            const char *themeName = dark ? "dark" : "light";
            const QString name = QStringLiteral("paging-%1.png").arg(narrow ? "narrow" : themeName);
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(name)));
        }
        controller.commit();
        QJsonArray imported;
        for (int i = 1; i <= 2000; ++i) imported.append(QJsonObject{{"row_number", i}, {"status", "imported"}});
        answer(backend, {{"imported_count", 2000}, {"rows", imported}});
        QTRY_COMPARE(controller.rows().size(), 90);
        QTRY_COMPARE(dialog->property("reviewPage").toInt(), 0);
        QCOMPARE(dialog->property("pageRows").toList().size(), 90);
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }

    void columnMappingRecoversUnrecognizedHeadersBeforeRowsExist_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<bool>("csvSource");
        QTest::addColumn<bool>("compact");
        QTest::newRow("dark-paste") << true << false << false;
        QTest::newRow("light-paste") << false << false << false;
        QTest::newRow("dark-csv") << true << true << false;
        QTest::newRow("light-csv") << false << true << false;
        QTest::newRow("dark-compact") << true << false << true;
        QTest::newRow("light-compact") << false << false << true;
    }

    void columnMappingRecoversUnrecognizedHeadersBeforeRowsExist()
    {
        QFETCH(bool, dark);
        QFETCH(bool, csvSource);
        QFETCH(bool, compact);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        const QString pastedSource = QStringLiteral("活动\t说明\t入场情况\n第一副本\t合成正文\t正常\n第二副本\t另一行\t中途");
        const QString fileSource = directory.filePath(QStringLiteral("unrecognized-headers.csv"));
        if (csvSource) {
            createFile(fileSource, QStringLiteral("活动,说明,入场情况\n第一副本,合成正文,正常\n第二副本,另一行,中途").toUtf8());
            controller.importFiles({fileSource});
        } else {
            controller.importText(pastedSource);
        }
        QCOMPARE(backend.calls.size(), 1);
        backend.calls.last().reply->fail("ERR_VALIDATION", QStringLiteral("没有识别出表格列名，请点「列映射」指定副本、职业等内容所在的列。"));
        QVERIFY(controller.rows().isEmpty());
        QVERIFY(!controller.previewValid());
        QCOMPARE(controller.sourceKind(), csvSource ? QStringLiteral("CSV") : QStringLiteral("PASTE"));

        ImportThemeState theme;
        theme.dark = dark;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.open(compact ? 800 : 980, compact ? 600 : 640, "ImportMappingProbe.qml"), qPrintable(scene.qml.errors));
        auto *window = scene.window();
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *mappingOpen = scene.find("importMappingOpen");
        auto *mappingDialog = scene.find<QObject>("importMappingDialog");
        auto *mapDuty = scene.find("importMapDuty");
        auto *mapEntry = scene.find("importMapEntryMode");
        auto *mappingApply = scene.find("importMappingApply");
        auto *recordList = scene.find("importCandidates");
        auto *duty = scene.find("importDutyName");
        QVERIFY(mappingOpen && mappingDialog && mapDuty && mapEntry && mappingApply && recordList && duty);
        verifyAndFillColumnMapping(window, mappingOpen, mappingDialog, mapDuty, mapEntry, mappingApply);
        if (QTest::currentTestFailed()) return;

        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(mappingApply));
        QTRY_COMPARE(backend.calls.size(), 2);
        QCOMPARE(backend.calls.last().type, QStringLiteral("PreviewRunImport"));
        const QJsonObject request = backend.calls.last().payload;
        const QJsonObject expectedMapping{{QStringLiteral("活动"), "duty_name"},
                                         {QStringLiteral("入场情况"), "joined_in_progress"}};
        QCOMPARE(request.value("column_mapping").toObject(), expectedMapping);
        QCOMPARE(request.value("source_kind").toString(), csvSource ? QStringLiteral("CSV") : QStringLiteral("PASTE"));
        if (csvSource)
            QCOMPARE(request.value("file_path").toString(), fileSource);
        else
            QCOMPARE(request.value("text").toString(), pastedSource);
        QVERIFY(!request.contains("rows"));
        answer(backend, previewCandidates(QJsonArray{
            QJsonObject{{"duty_name", QStringLiteral("第一副本")}},
            QJsonObject{{"duty_name", QStringLiteral("第二副本")}}}, "mapping-recovered"));
        QTRY_VERIFY(!mappingDialog->property("visible").toBool());
        QTRY_VERIFY(recordList->isVisible());
        QCOMPARE(controller.rows().size(), 2);
        QCOMPARE(controller.rows().at(0).toMap().value("row_number").toInt(), 1);
        QCOMPARE(controller.rows().at(1).toMap().value("row_number").toInt(), 2);
        QQuickItem *secondRow = nullptr;
        const auto locateSecondRow = [&] {
            secondRow = mrtest::findVisualItem(recordList, QStringLiteral("importRecordRow1"));
            return secondRow != nullptr;
        };
        // The mapping dialog has just closed and the workspace has grown to
        // show its preview. Wait for the new layout before clicking row two.
        QSignalSpy frames(window, &QQuickWindow::frameSwapped);
        window->requestUpdate();
        QTRY_VERIFY(!frames.isEmpty());
        QTRY_VERIFY(locateSecondRow() && secondRow->isVisible() && secondRow->width() > 0 &&
                    secondRow->height() > 0);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(secondRow));
        QTRY_COMPARE(controller.currentRow(), 1);
        QCOMPARE(controller.currentCandidate().value("duty_name").toString(), QStringLiteral("第二副本"));
        QCOMPARE(duty->property("text").toString(), QStringLiteral("第二副本"));
        QCOMPARE(controller.rows().at(0).toMap().value("candidate").toMap().value("duty_name").toString(), QStringLiteral("第一副本"));
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ImportDialogInteraction)
{
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication application(argc, argv);
    ImportDialogInteractionTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ImportDialogInteractionTests.moc"
