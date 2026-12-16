// The production ImportRecordsDialog at its minimum size, light and dark, step by step: opening focus,
// native text editing, duty, category and time-zone edits, the theme's pixels, an uncertain commit
// and the paste placeholder (ImportDialogStage), with the oracle its pixel checks use. Split from
// ImportRecordsControllerTests.cpp; the dialog's other behaviour is ImportDialogInteractionTests.cpp.

#include "DesktopTestRunner.h"
#include "ImportControllerTestSupport.h"
#include "ImportDialogSceneFixture.h"
#include "ImportThemeState.h"
#include "TestFonts.h"
#include "ImportRecordsController.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>
#include <QtMath>
#include <algorithm>

namespace {

using mrtest::ImportThemeState;

int matchingAntialiasedForegroundPixels(const QImage &image, const QRectF &sceneRect, qreal ratio,
                                       const QColor &foreground, const QColor &background)
{
    const QRect pixels(qFloor(sceneRect.x() * ratio), qFloor(sceneRect.y() * ratio),
                       qCeil(sceneRect.width() * ratio), qCeil(sceneRect.height() * ratio));
    const QRect clipped = pixels.intersected(image.rect());
    const qreal dr = foreground.red() - background.red();
    const qreal dg = foreground.green() - background.green();
    const qreal db = foreground.blue() - background.blue();
    const qreal lengthSquared = (dr * dr) + (dg * dg) + (db * db);
    if (lengthSquared == 0)
        return 0;
    int matched = 0;
    for (int y = clipped.top(); y <= clipped.bottom(); ++y)
        for (int x = clipped.left(); x <= clipped.right(); ++x) {
            const QColor color = image.pixelColor(x, y);
            // Small CJK glyphs can have no opaque core pixel. Test the captured
            // RGB blend direction instead of requiring the exact text RGB.
            // This is a coverage proxy, not gamma-correct physical coverage;
            // it permits rounding while rejecting a different foreground hue.
            const qreal coverage = (((color.red() - background.red()) * dr)
                + ((color.green() - background.green()) * dg)
                + ((color.blue() - background.blue()) * db)) / lengthSquared;
            if (coverage < 0.25 || coverage > 1.02)
                continue;
            const qreal error = std::max({qAbs(color.red() - background.red() - coverage * dr),
                qAbs(color.green() - background.green() - coverage * dg),
                qAbs(color.blue() - background.blue() - coverage * db)});
            matched += error < 3;
        }
    return matched;
}

/// productionDialogLoadsAndActionsRemainVisibleAtMinimumSize, step by step: the dialog's
/// controls, and what one step leaves for the next.
struct ImportDialogStage
{
    ImportDialogStage(ImportBackend &testBackend, mr::ImportRecordsController &testController,
                      const QJsonObject &preview)
        : backend(testBackend), controller(testController), initialPreview(preview)
    {
    }

    /// Finds the window and the dialog's controls under \a scene by objectName; false when one is missing.
    bool resolve(QObject *scene)
    {
        root = scene;
        window = qobject_cast<QQuickWindow *>(scene);
        const auto item = [scene](const char *name) { return scene->findChild<QQuickItem *>(QLatin1String(name)); };
        commit = item("importCommit");
        revalidate = item("importRevalidate");
        cancel = item("importCancel");
        duty = item("importDutyName");
        category = item("importDutyCategory");
        jobWarning = item("importJobCandidateWarning");
        job = item("importJob");
        result = item("importResult");
        own = item("importOwnRecordsConfirmed");
        gameFacts = item("importShowGameFacts");
        paste = item("importPastedText");
        reflection = item("importReflectionText");
        choose = item("importChooseFiles");
        content = item("importContent");
        zonePreset = item("importTimeZonePreset");
        customZone = item("importTimeZone");
        recordList = item("importCandidates");
        manualPasteOpen = item("importManualPasteOpen");
        manualPasteDialog = scene->findChild<QObject *>(QStringLiteral("importManualPasteDialog"));
        dialog = scene->findChild<QObject *>(QStringLiteral("importRecordsDialog"));
        return window && commit && revalidate && cancel && duty && category && jobWarning && job && result && own
            && gameFacts && paste && reflection && choose && content && zonePreset && customZone && recordList
            && manualPasteOpen && manualPasteDialog && dialog;
    }

    void verifyImportOpeningFocus()
    {
        QVERIFY(!category->property("readOnly").toBool());
        QCOMPARE(category->property("text").toString(), QStringLiteral("四人迷宫"));
        QVERIFY(!jobWarning->isVisible()); // A native table has no screenshot candidate evidence.
        QTRY_VERIFY(content->hasActiveFocus());
        QVERIFY(!choose->hasActiveFocus());
        QVERIFY(!choose->property("keyboardFocusVisible").toBool());
        auto *chooseBackground = choose->property("background").value<QQuickItem *>();
        QVERIFY(chooseBackground);
        QCOMPARE(QQmlProperty(chooseBackground, "border.width").read().toInt(), 1);
        // Opening has neutral focus, but real keyboard traversal keeps the
        // existing AppButton marker. Never invoke the native file picker here.
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(choose->hasActiveFocus());
        QVERIFY(choose->property("keyboardFocusVisible").toBool());
        QCOMPARE(QQmlProperty(chooseBackground, "border.width").read().toInt(), 3);
        QTest::keyClick(window, Qt::Key_Tab, Qt::ShiftModifier);
        auto *previous = window->activeFocusItem();
        QVERIFY(previous && previous != choose && previous->hasActiveFocus());
        QVERIFY(previous->property("keyboardFocusVisible").toBool());
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(choose->hasActiveFocus());

        // The list retains focus so two ordinary Space presses can select and
        // deselect the same row without another click between them.
        beforeListKeys = backend.calls.size();
        QCOMPARE(controller.selectedCount(), 1);
        recordList->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(controller.selectedCount(), 0);
        QTRY_VERIFY(recordList->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(controller.selectedCount(), 1);
        QTRY_VERIFY(recordList->hasActiveFocus());
        QCOMPARE(controller.currentRow(), 0);
        QCOMPARE(backend.calls.size(), beforeListKeys);

    }

    void verifyImportNativeTextEditing()
    {
        // Ctrl+V and ordinary editing keys inside the reflection editor keep
        // native text behavior rather than importing a new source or moving rows.
        const QString originalReflectionText = reflection->property("text").toString();
        reflection->forceActiveFocus(Qt::MouseFocusReason);
        QGuiApplication::clipboard()->setText(QStringLiteral("Native clipboard text"));
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
        QTRY_COMPARE(reflection->property("text").toString(), QStringLiteral("Native clipboard text"));
        QTest::keyClick(window, Qt::Key_Return);
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(reflection->property("text").toString(), QStringLiteral("Native clipboard text\n "));
        QCOMPARE(controller.currentRow(), 0);
        QCOMPARE(backend.calls.size(), beforeListKeys);
        QVERIFY(controller.previewValid());
        QVERIFY(reflection->hasActiveFocus());
        QGuiApplication::clipboard()->setText(originalReflectionText);
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
        QTRY_COMPARE(reflection->property("text").toString(), originalReflectionText);
        const QRect windowBounds(0, 0, window->width(), window->height());
        QVERIFY(windowBounds.contains(itemCenter(duty)));
        QVERIFY(windowBounds.contains(itemCenter(category)));
        QVERIFY(windowBounds.contains(itemCenter(revalidate)));
        QVERIFY(windowBounds.contains(itemCenter(commit)));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(category));
        QTRY_VERIFY(category->hasActiveFocus());
        QVERIFY(controller.previewValid());
        const qsizetype beforeCategoryBlur = backend.calls.size();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(revalidate));
        QTRY_COMPARE(backend.calls.size(), beforeCategoryBlur + 1);
        const QJsonObject categoryUnchanged = sentRows(backend).first().toObject();
        QVERIFY(!categoryUnchanged.contains("duty_category"));
        QCOMPARE(categoryUnchanged.value("content_id").toInt(), 100);
        QCOMPARE(categoryUnchanged.value("territory_id").toInt(), 200);
        answer(backend, initialPreview);
    }

    void verifyImportDutyRevalidation()
    {
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(duty));
        QTRY_VERIFY(duty->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        typeAscii(window, "MouseEditedDuty");
        QCOMPARE(duty->property("text").toString(), QStringLiteral("MouseEditedDuty"));
        QCOMPARE(controller.currentCandidate().value("duty_name").toString(), QStringLiteral("合成副本"));
        QVERIFY(controller.previewValid()); // Text is still in the active editor.
        const qsizetype beforeMousePreview = backend.calls.size();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(revalidate));
        QTRY_COMPARE(backend.calls.size(), beforeMousePreview + 1);
        QCOMPARE(backend.calls.last().type, QStringLiteral("PreviewRunImport"));
        const QJsonObject mouseEdited = sentRows(backend).first().toObject();
        QCOMPARE(mouseEdited.value("duty_name").toString(), QStringLiteral("MouseEditedDuty"));
        for (const QString &key : {QStringLiteral("content_id"), QStringLiteral("territory_id"),
                                  QStringLiteral("duty_category"), QStringLiteral("duty_source")})
            QVERIFY2(!mouseEdited.contains(key), qPrintable(key));
        QVERIFY(!duty->hasActiveFocus());
        answer(backend, singleRowPreview(mouseEdited));
        controller.setOwnRecordsConfirmed(true);
        QTRY_VERIFY(commit->isEnabled());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(duty));
        QTRY_VERIFY(duty->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        typeAscii(window, "MouseUnvalidatedDuty");
        QCOMPARE(duty->property("text").toString(), QStringLiteral("MouseUnvalidatedDuty"));
        QCOMPARE(controller.currentCandidate().value("duty_name").toString(), QStringLiteral("MouseEditedDuty"));
        QVERIFY(controller.previewValid());
        QVERIFY(commit->isEnabled());
        const qsizetype beforeMouseCommit = backend.calls.size();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(commit));
        QCOMPARE(backend.calls.size(), beforeMouseCommit); // Editor blur must block the stale commit.
        QVERIFY(!controller.previewValid());
        QCOMPARE(controller.selectedCount(), 0);
        QCOMPARE(controller.currentCandidate().value("duty_name").toString(), QStringLiteral("MouseUnvalidatedDuty"));
        QVERIFY(!duty->hasActiveFocus());
        QVERIFY(!controller.committing());
        controller.setOwnRecordsConfirmed(false);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(revalidate));
        QTRY_COMPARE(backend.calls.size(), beforeMouseCommit + 1);
        const QJsonObject unvalidatedDuty = sentRows(backend).first().toObject();
        QCOMPARE(unvalidatedDuty.value("duty_name").toString(), QStringLiteral("MouseUnvalidatedDuty"));
        answer(backend, singleRowPreview(unvalidatedDuty,
            QJsonObject{{"duty_category", QStringLiteral("四人迷宫")}}));
    }

    void verifyImportCategoryEditing() const
    {
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(category));
        QTRY_VERIFY(category->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        typeAscii(window, "InvalidCategory");
        const qsizetype beforeCategoryEdit = backend.calls.size();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(revalidate));
        QTRY_COMPARE(backend.calls.size(), beforeCategoryEdit + 1);
        const QJsonObject explicitCategory = sentRows(backend).first().toObject();
        QCOMPARE(explicitCategory.value("duty_category").toString(), QStringLiteral("InvalidCategory"));
        QVERIFY(!controller.rows().constFirst().toMap().value("run").toMap().contains("duty_category"));
        answer(backend, singleRowPreview(explicitCategory,
            QJsonObject{{"duty_category", QStringLiteral("四人迷宫")}}));
        QCOMPARE(category->property("text").toString(), QStringLiteral("InvalidCategory"));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(category));
        QTRY_VERIFY(category->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_Backspace);
        const qsizetype beforeCategoryClear = backend.calls.size();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(revalidate));
        QTRY_COMPARE(backend.calls.size(), beforeCategoryClear + 1);
        const QJsonObject clearedCategory = sentRows(backend).first().toObject();
        QVERIFY(clearedCategory.contains("duty_category"));
        QVERIFY(clearedCategory.value("duty_category").isNull());
        QVERIFY(!controller.rows().constFirst().toMap().value("run").toMap().contains("duty_category"));
        QVERIFY(controller.currentCandidate().value("duty_category").toString().isEmpty());
        answer(backend, singleRowPreview(clearedCategory));
        QCOMPARE(category->property("text").toString(), QString());

    }

    void verifyImportTimeZoneEditing()
    {
        QCOMPARE(controller.timeZone(), QStringLiteral("+08:00"));
        QVERIFY(zonePreset->property("currentText").toString().contains(QStringLiteral("北京时间")));
        QVERIFY(!customZone->isVisible());
        const qsizetype beforeZoneSelection = backend.calls.size();
        zonePreset->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_COMPARE(controller.timeZone(), QStringLiteral("+09:00"));
        QVERIFY(zonePreset->property("currentText").toString().contains(QStringLiteral("日本")));
        QVERIFY(!controller.previewValid());
        QCOMPARE(controller.selectedCount(), 0);
        QCOMPARE(backend.calls.size(), beforeZoneSelection);
        controller.revalidate();
        QCOMPARE(backend.calls.last().payload.value("time_zone").toString(), QStringLiteral("+09:00"));
        answer(backend, preview(QStringLiteral("japan-preview")));

        // Loading an existing non-preset offset reveals it without replacing it.
        controller.setTimeZone(QStringLiteral("+05:30"));
        QTRY_VERIFY(customZone->isVisible());
        QCOMPARE(customZone->property("text").toString(), QStringLiteral("+05:30"));
        QCOMPARE(controller.timeZone(), QStringLiteral("+05:30"));
        QVERIFY(zonePreset->property("currentText").toString().contains(QStringLiteral("自定义")));
        QTest::qWait(50); // Let the additional custom row participate in layout.
        const QPointF customFooterPosition = commit->mapToScene(QPointF());
        QVERIFY(customFooterPosition.x() + commit->width() <= window->width() + 1);
        QVERIFY(customFooterPosition.y() + commit->height() <= window->height() + 1);
        controller.setTimeZone(QStringLiteral("+09:00"));
        QTRY_VERIFY(!customZone->isVisible());
        zonePreset->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Down); // UTC preset.
        QTRY_COMPARE(controller.timeZone(), QStringLiteral("+00:00"));
        QTest::keyClick(window, Qt::Key_Down); // Custom is an editing mode, not an empty zone.
        QTRY_VERIFY(customZone->isVisible());
        QCOMPARE(controller.timeZone(), QStringLiteral("+00:00"));
        customZone->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        typeAscii(window, "+05:30");
        QCOMPARE(controller.timeZone(), QStringLiteral("+00:00"));
        QVERIFY(customZone->hasActiveFocus());
        const qsizetype beforeCustomZonePreview = backend.calls.size();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(revalidate));
        QTRY_COMPARE(backend.calls.size(), beforeCustomZonePreview + 1);
        QTRY_COMPARE(controller.timeZone(), QStringLiteral("+05:30"));
        QCOMPARE(customZone->property("text").toString(), QStringLiteral("+05:30"));
        QCOMPARE(backend.calls.last().type, QStringLiteral("PreviewRunImport"));
        QCOMPARE(backend.calls.last().payload.value("time_zone").toString(), QStringLiteral("+05:30"));
        QVERIFY(!customZone->hasActiveFocus());
        answer(backend, preview(QStringLiteral("custom-zone-mouse-preview")));
        zonePreset->forceActiveFocus(Qt::TabFocusReason);
        for (int i = 0; i < 3; ++i)
            QTest::keyClick(window, Qt::Key_Up);
        QTRY_COMPARE(controller.timeZone(), QStringLiteral("+08:00"));
        QTRY_VERIFY(!customZone->isVisible());
        controller.revalidate();
        answer(backend, preview(QStringLiteral("restored-preview")));

    }

    void verifyImportRowSwitchFlushesText()
    {
        reflection->forceActiveFocus(Qt::MouseFocusReason);
        reflection->setProperty("text", QStringLiteral("逐行切换前编辑的合成全文"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "selectRow", Q_ARG(QVariant, QVariant(1))));
        QTRY_VERIFY(content->hasActiveFocus());
        QVERIFY(!choose->hasActiveFocus());
        QVERIFY(!choose->property("keyboardFocusVisible").toBool());
        QCOMPARE(controller.rows().at(0).toMap().value("candidate").toMap().value("reflection_text").toString(),
                 QStringLiteral("逐行切换前编辑的合成全文"));
        QCOMPARE(controller.rows().at(1).toMap().value("candidate").toMap().value("reflection_text").toString(),
                 QStringLiteral("合成正文"));
        controller.revalidate();
        QJsonObject editedPreview = preview(QStringLiteral("row-edited-preview"));
        QJsonArray editedRows = editedPreview.value("rows").toArray();
        const QJsonArray editedCandidates = sentRows(backend);
        for (int i = 0; i < editedRows.size(); ++i) {
            QJsonObject row = editedRows[i].toObject();
            row.insert("candidate", editedCandidates[i]);
            editedRows[i] = row;
        }
        editedPreview.insert("rows", editedRows);
        answer(backend, editedPreview);
        controller.setCurrentRow(0);
    }

    void verifyImportThemePixelsAndFooter()
    {
        for (auto *check : {own, gameFacts}) {
            auto *label = check->property("contentItem").value<QQuickItem *>();
            auto *indicator = check->property("indicator").value<QQuickItem *>();
            QVERIFY(label && indicator);
            QCOMPARE(label->property("color").value<QColor>(), root->property("expectedLabelColor").value<QColor>());
            QCOMPARE(indicator->property("color").value<QColor>(), root->property("expectedIndicatorColor").value<QColor>());
            check->forceActiveFocus(Qt::TabFocusReason);
            QTRY_VERIFY(check->property("visualFocus").toBool());
            QCOMPARE(QQmlProperty(indicator, "border.color").read().value<QColor>(), root->property("expectedFocusColor").value<QColor>());
            QCOMPARE(QQmlProperty(indicator, "border.width").read().toInt(), 2);
        }
        QCOMPARE(paste->property("placeholderTextColor").value<QColor>(), root->property("expectedHintColor").value<QColor>());
        QCOMPARE(reflection->property("placeholderTextColor").value<QColor>(), root->property("expectedHintColor").value<QColor>());
        own->forceActiveFocus(Qt::TabFocusReason);
        QTest::qWait(50);
        const QImage checkedFrame = window->grabWindow();
        QVERIFY(!checkedFrame.isNull());
        evidenceDirectory = qEnvironmentVariable("MR_TEST_EVIDENCE_DIR");
        if (!evidenceDirectory.isEmpty()) {
            QVERIFY(QDir().mkpath(evidenceDirectory));
            QVERIFY(checkedFrame.save(QDir(evidenceDirectory).filePath(QStringLiteral("import-minimum-checked-%1.png").arg(dark ? "dark" : "light"))));
        }
        pixelRatio = static_cast<qreal>(checkedFrame.width()) / window->width();
        auto *ownLabel = own->property("contentItem").value<QQuickItem *>();
        auto *ownIndicator = own->property("indicator").value<QQuickItem *>();
        const qreal labelPadding = ownLabel->property("leftPadding").toReal();
        const QRectF labelRect(ownLabel->mapToScene(QPointF(labelPadding, 0)),
                              QSizeF(ownLabel->width() - labelPadding, ownLabel->height()));
        const int foregroundPixels = matchingAntialiasedForegroundPixels(checkedFrame, labelRect, pixelRatio,
                                        root->property("expectedLabelColor").value<QColor>(),
                                        root->property("expectedLabelBackground").value<QColor>());
        QVERIFY2(foregroundPixels > 10, qPrintable(QStringLiteral("Own-record label foreground pixels=%1, scene rect=[%2,%3,%4,%5], target=%6")
            .arg(foregroundPixels).arg(labelRect.x()).arg(labelRect.y()).arg(labelRect.width()).arg(labelRect.height())
            .arg(root->property("expectedLabelColor").value<QColor>().name())));
        const QPointF indicatorCenter = ownIndicator->mapToScene(QPointF(ownIndicator->width() / 2, ownIndicator->height() / 2));
        QCOMPARE(checkedFrame.pixelColor(qRound(indicatorCenter.x() * pixelRatio), qRound(indicatorCenter.y() * pixelRatio)),
                 root->property("expectedIndicatorColor").value<QColor>());
        QCOMPARE(result->property("currentIndex").toInt(), 1); // User-approved default COMPLETED.
        const QPointF position = commit->mapToScene(QPointF());
        QVERIFY(position.x() >= 0);
        QVERIFY(position.y() >= 0);
        QVERIFY(position.x() + commit->width() <= window->width() + 1);
        QVERIFY(position.y() + commit->height() <= window->height() + 1);
        QVERIFY(!commit->isEnabled());
        controller.setOwnRecordsConfirmed(true);
        QTRY_VERIFY(commit->isEnabled());
    }

    void verifyImportUncertainCommitLifecycle()
    {
        controller.commit();
        const QString commitId = backend.calls.last().requestId;
        const QJsonObject commitPayload = backend.calls.last().payload;
        backend.calls.last().reply->failTransport(QStringLiteral("ERR_INTERNAL"), QStringLiteral("尚未确认"));
        QTRY_VERIFY(commit->isEnabled());
        QVERIFY(!cancel->isEnabled());
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(dialog->property("visible").toBool());
        // An external owner may close the popup: reopening must retain the
        // uncertain operation even though the normal close action is disabled.
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog"));
        QVERIFY(controller.pendingCommitConfirmation());
        controller.commit();
        QCOMPARE(backend.calls.last().requestId, commitId);
        QCOMPARE(backend.calls.last().payload, commitPayload);
        answer(backend, {{"imported_count", 1}});
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, preview());
        controller.updateCandidate(0, {{"duty_name", QStringLiteral("已编辑合成副本")}});
        QTRY_VERIFY(!commit->isEnabled());
        controller.reset();
        QTest::qWait(50);
    }

    void verifyImportPlaceholderAndExternalJob()
    {
        QTRY_VERIFY(manualPasteOpen->isVisible());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(manualPasteOpen));
        QTRY_VERIFY(manualPasteDialog->property("visible").toBool());
        auto *pasteHint = root->findChild<QQuickItem *>(QStringLiteral("importPastePlaceholder"));
        QTRY_VERIFY(pasteHint && pasteHint->isVisible());
        QTest::qWait(50); // Let the popup and text glyphs render before the pixel assertion.
        const QImage emptyFrame = window->grabWindow();
        QVERIFY(!emptyFrame.isNull());
        if (!evidenceDirectory.isEmpty())
            QVERIFY(emptyFrame.save(QDir(evidenceDirectory).filePath(QStringLiteral("import-minimum-placeholder-%1.png").arg(dark ? "dark" : "light"))));
        const QRectF hintRect(pasteHint->mapToScene(QPointF()), QSizeF(pasteHint->width(), pasteHint->height()));
        QVERIFY2(matchingAntialiasedForegroundPixels(emptyFrame, hintRect, pixelRatio,
                                        root->property("expectedHintColor").value<QColor>(),
                                        root->property("expectedLabelBackground").value<QColor>()) > 10,
                 "Rendered paste hint must contain the theme muted foreground, not a black style fallback");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!manualPasteDialog->property("visible").toBool());
        QVERIFY(dialog->property("visible").toBool());
        QTemporaryDir externalSource;
        QVERIFY(externalSource.isValid());
        const QString externalJson = externalSource.filePath(QStringLiteral("external-jobs.json"));
        createFile(externalJson, "[]");
        controller.importFiles({externalJson});
        QCOMPARE(backend.calls.last().payload.value("source_kind").toString(), QStringLiteral("JSON"));
        const QJsonObject externalJob{{"duty_name", QStringLiteral("合成副本")}, {"job_id", 8},
                                      {"job_name", QStringLiteral("刻木匠")}};
        answer(backend, singleRowPreview(externalJob));
        QTRY_COMPARE(job->property("currentIndex").toInt(), -1);
        QCOMPARE(job->property("displayText").toString(), QStringLiteral("刻木匠（来源职业）"));
        QTRY_VERIFY(jobWarning->isVisible());
        QVERIFY(jobWarning->property("text").toString().contains(QStringLiteral("请核对")));
        const QVariantList jobChoices = controller.jobChoices();
        for (const QVariant &choice : jobChoices)
            QVERIFY(choice.toMap().value("job_id").toInt() != 8);
        const qsizetype beforeExternalJobPreview = backend.calls.size();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(revalidate));
        QTRY_COMPARE(backend.calls.size(), beforeExternalJobPreview + 1);
        const QJsonObject preservedJob = sentRows(backend).first().toObject();
        QCOMPARE(preservedJob.value("job_id").toInt(), 8);
        QCOMPARE(preservedJob.value("job_name").toString(), QStringLiteral("刻木匠"));
        answer(backend, singleRowPreview(preservedJob));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
    }

    ImportBackend &backend;
    mr::ImportRecordsController &controller;
    QObject *root = nullptr;
    QQuickWindow *window = nullptr;
    const QJsonObject &initialPreview;
    bool dark = false;
    QQuickItem *commit = nullptr;
    QQuickItem *revalidate = nullptr;
    QQuickItem *cancel = nullptr;
    QQuickItem *duty = nullptr;
    QQuickItem *category = nullptr;
    QQuickItem *jobWarning = nullptr;
    QQuickItem *job = nullptr;
    QQuickItem *result = nullptr;
    QQuickItem *own = nullptr;
    QQuickItem *gameFacts = nullptr;
    QQuickItem *paste = nullptr;
    QQuickItem *reflection = nullptr;
    QQuickItem *choose = nullptr;
    QQuickItem *content = nullptr;
    QQuickItem *zonePreset = nullptr;
    QQuickItem *customZone = nullptr;
    QQuickItem *recordList = nullptr;
    QQuickItem *manualPasteOpen = nullptr;
    QObject *manualPasteDialog = nullptr;
    QObject *dialog = nullptr;
    qsizetype beforeListKeys = 0;
    QString evidenceDirectory = {};
    qreal pixelRatio = 0;
};

class ImportDialogMinimumSizeTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void antialiasedForegroundOracleRejectsBlackFallback()
    {
        for (bool dark : {false, true}) for (bool muted : {false, true}) {
            const QColor foreground = [muted, dark] {
                if (muted) return QColor(dark ? "#7b8494" : "#8a93a1");
                return QColor(dark ? "#e8ecf2" : "#1c2430");
            }();
            const QColor background(dark ? "#1b212c" : "#ffffff");
            QImage correct(30, 10, QImage::Format_RGB32);
            QImage blackFallback(30, 10, QImage::Format_RGB32);
            correct.fill(background);
            blackFallback.fill(background);
            for (int x = 0; x < 30; ++x) {
                qreal opacity = 0.8;
                if (x < 10) opacity = 0.3;
                else if (x < 20) opacity = 0.5;
                const auto blend = [background, opacity](const QColor &ink) {
                    return QColor(qRound(background.red() + (opacity * (ink.red() - background.red()))),
                                  qRound(background.green() + (opacity * (ink.green() - background.green()))),
                                  qRound(background.blue() + (opacity * (ink.blue() - background.blue()))));
                };
                for (int y = 0; y < 10; ++y) {
                    correct.setPixelColor(x, y, blend(foreground));
                    blackFallback.setPixelColor(x, y, blend(Qt::black));
                }
            }
            const QRectF bounds(0, 0, 30, 10);
            QCOMPARE(matchingAntialiasedForegroundPixels(correct, bounds, 1, foreground, background), 300);
            QCOMPARE(matchingAntialiasedForegroundPixels(blackFallback, bounds, 1, foreground, background), 0);
            correct.fill(background);
            QCOMPARE(matchingAntialiasedForegroundPixels(correct, bounds, 1, foreground, background), 0);
        }
    }

    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
#ifdef Q_OS_WIN
        // 与生产离屏入口一致，注册本机中文字体后才能检查截图与像素中的文字。
        QVERIFY2(!mrtest::useWindowsFonts({"Fonts/msyh.ttc"}).isEmpty(), "Cannot load the system CJK font for the dialog tests");
#endif
    }

    void productionDialogLoadsAndActionsRemainVisibleAtMinimumSize_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("dark") << true;
        QTest::newRow("light") << false;
    }

    void productionDialogLoadsAndActionsRemainVisibleAtMinimumSize()
    {
        QFETCH(bool, dark);
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        const QJsonObject initialPreview = withRow(preview(), 0, [](QJsonObject &row) {
            QJsonObject candidate = row.value("candidate").toObject();
            candidate.insert("content_id", 100);
            candidate.insert("territory_id", 200);
            candidate.insert("duty_source", "catalog");
            row.insert("candidate", candidate);
            row.insert("run", QJsonObject{{"content_id", 100}, {"territory_id", 200},
                                          {"duty_category", QStringLiteral("四人迷宫")}, {"duty_source", "catalog"}});
        });
        answer(backend, initialPreview);
        ImportThemeState theme;
        theme.dark = dark;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.load(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 980; height: 640; visible: true
    property color expectedLabelColor: Theme.textPrimary
    property color expectedLabelBackground: Theme.surface
    property color expectedHintColor: Theme.textMuted
    property color expectedIndicatorColor: Theme.insetBackground
    property color expectedFocusColor: Theme.accent
    ImportRecordsDialog { id: importDialog; Component.onCompleted: open() }
})", "ImportDialogProbe.qml"), qPrintable(scene.qml.errors));
        QVERIFY(scene.window());
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        QTest::qWait(100);
        ImportDialogStage stage{backend, controller, initialPreview};
        stage.dark = dark;
        QVERIFY(stage.resolve(scene.qml.root.get()));
        stage.verifyImportOpeningFocus();
        if (QTest::currentTestFailed()) return;

        stage.verifyImportNativeTextEditing();
        if (QTest::currentTestFailed()) return;

        stage.verifyImportDutyRevalidation();
        if (QTest::currentTestFailed()) return;

        stage.verifyImportCategoryEditing();
        if (QTest::currentTestFailed()) return;

        stage.verifyImportTimeZoneEditing();
        if (QTest::currentTestFailed()) return;

        stage.verifyImportRowSwitchFlushesText();
        if (QTest::currentTestFailed()) return;

        stage.verifyImportThemePixelsAndFooter();
        if (QTest::currentTestFailed()) return;

        stage.verifyImportUncertainCommitLifecycle();
        if (QTest::currentTestFailed()) return;

        stage.verifyImportPlaceholderAndExternalJob();
        if (QTest::currentTestFailed()) return;

        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ImportDialogMinimumSize)
{
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication application(argc, argv);
    ImportDialogMinimumSizeTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ImportDialogMinimumSizeTests.moc"
