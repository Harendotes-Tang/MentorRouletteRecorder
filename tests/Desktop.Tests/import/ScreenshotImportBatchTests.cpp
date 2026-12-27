// Screenshot imports through the controller, with this executable as the OCR engine: adding
// screenshots to a batch, the evidence files kept for it, unreadable or empty screenshots, the
// default region, the batch's size budget, a recognised job waiting for review, and the dialog's
// card numbers and pending-job filter. Split from ImportRecordsControllerTests.cpp.

#include "DesktopTestRunner.h"
#include "ImportControllerTestSupport.h"
#include "ImportDialogSceneFixture.h"
#include "ImportThemeState.h"
#include "TestFonts.h"
#include "ImportRecordsController.h"
#include "IpcFraming.h"
#include "JobCatalog.h"
#include "JobIconClassifier.h"
#include "OcrComponentJob.h"
#include "OfflineOcrEngine.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPainter>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <utility>

namespace {

using mrtest::ImportThemeState;

class ScreenshotImportBatchTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
#ifdef Q_OS_WIN
        // 与生产离屏入口一致，注册本机中文字体后才能检查截图与像素中的文字。
        QVERIFY2(!mrtest::useWindowsFonts({"Fonts/msyh.ttc"}).isEmpty(), "Cannot load the system CJK font for the dialog tests");
#endif
    }

    void screenshotAppendPreservesEditsAndRollsBackFailureOrCancellation()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        const QString firstImage = bench.screenshot(QStringLiteral("first.png"));
        const QString secondImage = bench.screenshot(QStringLiteral("second.png"));
        QVERIFY(!firstImage.isEmpty() && !secondImage.isEmpty());
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        bench.attach(controller);
        controller.importFiles({firstImage});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 1, 10000);
        echo(backend, "initial-image");
        QCOMPARE(controller.sourceImageCount(), 1);
        QCOMPARE(controller.selectedCount(), 0);
        controller.setRowSelected(0, true);
        controller.setOwnRecordsConfirmed(true);
        controller.updateCandidate(0, {{"reflection_text", "preserved edit"}});
        controller.revalidate();
        echo(backend, "edited-image");
        QCOMPARE(controller.selectedCount(), 1);
        const QVariantList original = controller.rows();
        const QVariantMap originalSummary = controller.summary();
        const QString sourceName = controller.sourceLabel();
        const QString firstSnapshot = controller.currentEvidence().value("source_url").toUrl().toLocalFile();
        QVERIFY(!firstSnapshot.isEmpty() && firstSnapshot != firstImage);
        QVERIFY(QFile::remove(firstImage));
        QCOMPARE(QImage(firstSnapshot).size(), syntheticImportImage().size());
        const QString badImage = bench.path(QStringLiteral("bad.png"));
        createFile(badImage, "not an image");
        controller.importFiles({badImage});
        QVERIFY(controller.previewValid());
        QCOMPARE(controller.rows(), original);
        QCOMPARE(controller.sourceImageCount(), 1);
        QCOMPARE(controller.selectedCount(), 1);
        controller.importFiles({secondImage});
        QVERIFY(controller.busy());
        controller.importText("副本\nlocked");
        QCOMPARE(controller.sourceKind(), QStringLiteral("SCREENSHOT"));
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 3, 10000);
        QCOMPARE(sentRows(backend).size(), 2);
        backend.calls.last().reply->fail("ERR_INTERNAL", "append preview failed");
        QVERIFY(controller.previewValid());
        QCOMPARE(controller.rows(), original);
        QCOMPARE(controller.summary(), originalSummary);
        QCOMPARE(controller.sourceLabel(), sourceName);
        QCOMPARE(controller.currentRow(), 0);
        QCOMPARE(controller.selectedCount(), 1);
        QCOMPARE(controller.sourceImageCount(), 1);
        QVERIFY(controller.ownRecordsConfirmed());
        controller.importFiles({secondImage});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 4, 10000);
        const auto cancelledReply = backend.calls.last().reply;
        const QJsonObject cancelledResponse = previewCandidates(sentRows(backend), "cancelled-append");
        controller.cancel();
        cancelledReply->succeed(cancelledResponse);
        QCOMPARE(controller.rows(), original);
        QVERIFY(controller.previewValid());
        QCOMPARE(controller.sourceImageCount(), 1);
        QVERIFY(QFileInfo::exists(firstSnapshot));
        {
            // Restored however this block ends: a failure here must not leave every later OCR
            // run of the suite sleeping (review R5 L10).
            const mrtest::ScopedEnvironmentVariable sleeping("MR_TEST_OCR_SLEEP", QByteArrayLiteral("1"));
            controller.importFiles({secondImage});
            QTest::qWait(100);
            controller.cancel();
            QTRY_VERIFY_WITH_TIMEOUT(!controller.busy(), 5000);
            QCOMPARE(backend.calls.size(), 4);
            QCOMPARE(controller.rows(), original);
            QVERIFY(controller.previewValid());
            QCOMPARE(controller.sourceImageCount(), 1);
        }
        controller.importFiles({secondImage});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 5, 10000);
        const QJsonArray appended = sentRows(backend);
        QCOMPARE(appended.first().toObject().value("reflection_text").toString(), QStringLiteral("preserved edit"));
        answer(backend, previewCandidates(appended, "appended"));
        QCOMPARE(controller.sourceImageCount(), 2);
        QCOMPARE(controller.rows().size(), 2);
        QCOMPARE(controller.selectedCount(), 1);
        QCOMPARE(controller.rows().at(0).toMap().value("evidence").toMap().value("source_image").toString(), firstImage);
        QCOMPARE(controller.rows().at(1).toMap().value("evidence").toMap().value("source_image").toString(), secondImage);
        QVERIFY(!controller.rows().at(1).toMap().value("selected").toBool());
        controller.setCurrentRow(1);
        const QString secondSnapshot = controller.currentEvidence().value("source_url").toUrl().toLocalFile();
        QVERIFY(QFileInfo::exists(secondSnapshot) && secondSnapshot != secondImage);
        controller.importText("副本\nnew table");
        QVERIFY(!QFileInfo::exists(firstSnapshot) && !QFileInfo::exists(secondSnapshot));
        QCOMPARE(controller.sourceImageCount(), 0);
        QCOMPARE(controller.sourceKind(), QStringLiteral("PASTE"));
        QVERIFY(controller.rows().isEmpty());
        QVERIFY(!controller.ownRecordsConfirmed());
        answer(backend, singleRowPreview({{"duty_name", "new table"}}));
        QCOMPARE(controller.selectedCount(), 1);
        QVERIFY(controller.currentEvidence().isEmpty());
    }

    void screenshotAppendCountsImagesAndRetainsClipboardEvidenceFiles()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        bench.attach(controller);
        QGuiApplication::clipboard()->setImage(syntheticImportImage());
        controller.pasteClipboard();
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 1, 10000);
        echo(backend, "clipboard-one");
        const QString clipboardPath = controller.currentEvidence().value("source_image").toString();
        QVERIFY(QFileInfo::exists(clipboardPath));
        const QDir clipboardDirectory(QFileInfo(clipboardPath).absolutePath());
        const QStringList clipboardCopies = clipboardDirectory.entryList(QDir::Files);
        QVariantList images;
        for (int i = 0; i < 19; ++i) {
            const QString path = bench.screenshot(QStringLiteral("append-%1.png").arg(i));
            QVERIFY(!path.isEmpty());
            images.append(path);
        }
        controller.importFiles(images);
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 2, 60000);
        const QJsonArray appended = sentRows(backend);
        QCOMPARE(appended.size(), 20);
        answer(backend, previewCandidates(appended, "twenty-images"));
        QCOMPARE(controller.sourceImageCount(), 20);
        QVERIFY(QFileInfo::exists(clipboardPath));
        controller.setRowSelected(0, true);
        const QVariantList original = controller.rows();
        QGuiApplication::clipboard()->setImage(syntheticImportImage());
        controller.pasteClipboard();
        QCOMPARE(backend.calls.size(), 2);
        QCOMPARE(controller.sourceImageCount(), 20);
        QCOMPARE(controller.rows(), original);
        QVERIFY(controller.previewValid());
        QCOMPARE(controller.selectedCount(), 1);
        QVERIFY(controller.errorText().contains(QStringLiteral("20")));
        QCOMPARE(clipboardDirectory.entryList(QDir::Files), clipboardCopies); // Rejected pastes do not accumulate image copies.
        controller.reset();
        QVERIFY(!QFileInfo::exists(clipboardPath));
    }

    // Audit 2026-10-20 I3-1: the same screenshot added again would turn every card on it into a
    // second "new" row. An image already in the batch - or chosen twice at once - is refused
    // before any recognition starts, and the batch stays as it was.
    void screenshotAlreadyInTheBatchIsNotAddedTwice()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        const QString firstImage = bench.screenshot(QStringLiteral("first.png"));
        const QString secondImage = bench.screenshot(QStringLiteral("second.png"));
        QVERIFY(!firstImage.isEmpty() && !secondImage.isEmpty());
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        bench.attach(controller);
        controller.importFiles({firstImage, firstImage});
        QVERIFY(!controller.busy());
        QVERIFY(backend.calls.isEmpty());
        QVERIFY(controller.errorText().contains(QStringLiteral("first.png")));
        controller.importFiles({firstImage});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 1, 10000);
        echo(backend, "one-image");
        controller.setRowSelected(0, true);
        const QVariantList original = controller.rows();
        for (const QVariantList &again : {QVariantList{firstImage}, QVariantList{secondImage, firstImage},
                                          QVariantList{QUrl::fromLocalFile(firstImage.toUpper())},
                                          QVariantList{secondImage, secondImage}}) {
            controller.importFiles(again);
            QVERIFY(!controller.busy());
            QCOMPARE(backend.calls.size(), 1);
            QCOMPARE(controller.rows(), original);
            QVERIFY(controller.previewValid());
            QCOMPARE(controller.sourceImageCount(), 1);
            QCOMPARE(controller.selectedCount(), 1);
            QVERIFY(!controller.errorText().isEmpty());
        }
        controller.importFiles({secondImage});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 2, 10000);
        QCOMPARE(sentRows(backend).size(), 2);
        QVERIFY(controller.errorText().isEmpty());
    }

    // Audit 2026-10-20 I3-5: when one image of a new batch cannot be read, the cards already
    // recognised from the others were never shown. They must not linger as a hidden batch that
    // the next screenshot is appended to, or that uses up the 20-image limit.
    void failedImageDiscardsTheUnseenPartOfANewBatch()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        const QString firstImage = bench.screenshot(QStringLiteral("first.png"));
        const QString unreadable = bench.path(QStringLiteral("cropped-too-small.png"));
        const QString nextImage = bench.screenshot(QStringLiteral("next.png"));
        QVERIFY(!firstImage.isEmpty() && !nextImage.isEmpty());
        QImage tiny(200, 100, QImage::Format_RGB32);
        tiny.fill(Qt::white); // Smaller than the recognised text's coordinates: the image cannot be read.
        QVERIFY(tiny.save(unreadable));
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        bench.attach(controller);
        controller.importFiles({firstImage, unreadable});
        QTRY_VERIFY_WITH_TIMEOUT(!controller.busy(), 10000);
        QVERIFY(backend.calls.isEmpty());
        QVERIFY(!controller.errorText().isEmpty());
        QVERIFY(controller.rows().isEmpty());
        QCOMPARE(controller.sourceImageCount(), 0);
        controller.revalidate(); // Nothing hidden is left to validate.
        QVERIFY(backend.calls.isEmpty());
        controller.importFiles({nextImage});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 1, 10000);
        QCOMPARE(sentRows(backend).size(), 1);
        QCOMPARE(backend.calls.last().payload.value("source_name").toString(), QStringLiteral("next.png"));
        echo(backend, "next-only");
        QCOMPARE(controller.sourceImageCount(), 1);
        QCOMPARE(controller.currentEvidence().value("source_image").toString(), nextImage);
    }

    // Review 2026-12-16 M15: a screenshot of a new batch with no card on it ends the batch as an
    // unreadable one does (I3-5) - at once, without reading the screenshots after it for
    // nothing (up to 90 s each) - and the message names that screenshot.
    void aScreenshotWithoutRecordsNamesItselfAndEndsTheBatch()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        const QString firstImage = bench.screenshot(QStringLiteral("first.png"));
        const QString blank = bench.path(QStringLiteral("blank-page.png"));
        const QString lastImage = bench.screenshot(QStringLiteral("last.png"));
        QVERIFY(!firstImage.isEmpty() && !lastImage.isEmpty());
        // Every recognised word lies in the left sixth, where no title is read, and no card
        // colour is behind the time: the text reads, but nothing on it is a record.
        QImage wide(4000, 800, QImage::Format_RGB32);
        wide.fill(Qt::white);
        QVERIFY(wide.save(blank));
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        bench.attach(controller);
        auto *engine = controller.findChild<mr::OfflineOcrEngine *>();
        QVERIFY(engine);
        QStringList read;
        connect(engine, &mr::OfflineOcrEngine::imageRecognized, &controller,
                [&read](const QString &source) { read.append(QFileInfo(source).fileName()); });
        controller.importFiles({firstImage, blank, lastImage});
        QTRY_VERIFY_WITH_TIMEOUT(!controller.busy(), 10000);
        QCOMPARE(read, (QStringList{QStringLiteral("first.png"), QStringLiteral("blank-page.png")}));
        QVERIFY(backend.calls.isEmpty());
        QVERIFY(controller.rows().isEmpty());
        QCOMPARE(controller.sourceImageCount(), 0);
        QVERIFY2(controller.errorText().contains(QStringLiteral("blank-page.png")), qPrintable(controller.errorText()));
    }

    // Audit 2026-11-03 I3-1: when the first preview of a new batch fails - the service not yet
    // connected, or no answer - nothing was shown. The recognised cards are no batch to add
    // to: the same screenshot again is read afresh, and the message never names the
    // 重新校验 button, which is only on screen with rows.
    void failedFirstPreviewLeavesNoHiddenBatch()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        const QString image = bench.screenshot(QStringLiteral("first.png"));
        QVERIFY(!image.isEmpty());
        ImportBackend backend;
        backend.connected = false;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        bench.attach(controller);
        controller.importFiles({image});
        QTRY_VERIFY_WITH_TIMEOUT(!controller.busy(), 10000);
        QVERIFY(backend.calls.isEmpty());
        QVERIFY(controller.rows().isEmpty());
        QVERIFY(!controller.errorText().isEmpty());
        QVERIFY2(!controller.errorText().contains(QStringLiteral("重新校验")), qPrintable(controller.errorText()));

        backend.connected = true;
        controller.importFiles({image});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 1, 10000);
        QCOMPARE(sentRows(backend).size(), 1);
        QCOMPARE(backend.calls.last().payload.value("source_name").toString(), QStringLiteral("first.png"));
        QVERIFY(controller.errorText().isEmpty());
        backend.calls.last().reply->failTransport(QStringLiteral("ERR_TIMEOUT"), QString());
        QVERIFY(!controller.busy());
        QVERIFY(controller.rows().isEmpty());
        QVERIFY(!controller.errorText().isEmpty());
        QVERIFY2(!controller.errorText().contains(QStringLiteral("重新校验")), qPrintable(controller.errorText()));

        controller.importFiles({image});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 2, 10000);
        QCOMPARE(sentRows(backend).size(), 1);
        echo(backend, "fresh");
        QVERIFY(controller.previewValid());
        QCOMPARE(controller.sourceImageCount(), 1);
        QCOMPARE(controller.rows().size(), 1);
    }

    // Audit 2026-11-03 H1-1 (decision) and re-review RV3-1: a screenshot names no region. Its cards
    // are first read as they are - the identity (source_key) an earlier import gave the same card
    // stays the same - and then take a region through the batch region pick's path. A dlog
    // screenshot is a CN source, so with the dashboard on 国际服 the cards still take 国服, and only
    // the region changes: a duty that waits for review keeps its suggestion and its 「副本待复核」
    // flag. An appended screenshot's cards take it too; the rows already in the batch keep theirs.
    void screenshotCardsTakeTheDefaultRegion()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        const QString image = bench.screenshot(QStringLiteral("first.png"));
        const QString appended = bench.screenshot(QStringLiteral("second.png"));
        QVERIFY(!image.isEmpty() && !appended.isEmpty());
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        bench.attach(controller);
        controller.setDefaultRegion(QStringLiteral("GLOBAL"));
        const auto keyed = [](const QJsonArray &rows, int from) {
            QJsonArray read;
            for (int i = 0; i < rows.size(); ++i) {
                QJsonObject candidate = rows[i].toObject();
                if (i >= from)
                    candidate.insert("source_key", QStringLiteral("card-%1").arg(i));
                read.append(candidate);
            }
            return read;
        };
        controller.importFiles({image});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 1, 10000);
        const QJsonArray cards = sentRows(backend);
        QCOMPARE(cards.size(), 1);
        QVERIFY(!cards.first().toObject().contains("region")); // Read as recognised.
        // The synthetic card's duty title is a near miss of a catalogue name: a suggestion waits for review.
        const QString suggested = QStringLiteral("天然要害沙斯塔夏溶洞");
        QCOMPARE(cards.first().toObject().value("duty_name").toString(), suggested);
        answer(backend, previewCandidates(keyed(cards, 0), "read"));
        QCOMPARE(backend.calls.size(), 2);
        QJsonArray picked = sentRows(backend);
        QCOMPARE(picked.first().toObject().value("region").toString(), QStringLiteral("CN"));
        QCOMPARE(picked.first().toObject().value("source_key").toString(), QStringLiteral("card-0"));
        QCOMPARE(picked.first().toObject().value("duty_name").toString(), suggested);
        answer(backend, previewCandidates(picked, "cn"));
        QVERIFY(controller.previewValid());
        QCOMPARE(backend.calls.size(), 2);
        QCOMPARE(controller.currentCandidate().value("region").toString(), QStringLiteral("CN"));
        QCOMPARE(controller.currentCandidate().value("duty_name").toString(), suggested);
        QVERIFY(controller.currentEvidence().value("duty_candidate_pending").toBool()); // 「副本待复核」 stays.
        QCOMPARE(controller.currentEvidence().value("duty_candidate_name").toString(), suggested);
        QCOMPARE(controller.selectedCount(), 0); // Screenshot rows are still only ever ticked by the user.

        // The user sets the first card to 未知区服; adding a screenshot leaves that choice alone.
        controller.updateCandidate(0, {{"region", "UNKNOWN"}});
        controller.revalidate();
        echo(backend, "unknown");
        QVERIFY(controller.previewValid());
        const qsizetype beforeAppend = backend.calls.size();
        controller.importFiles({appended});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), beforeAppend + 1, 10000);
        const QJsonArray withNew = sentRows(backend);
        QCOMPARE(withNew.size(), 2);
        QVERIFY(!withNew[1].toObject().contains("region"));
        answer(backend, previewCandidates(keyed(withNew, 1), "appended"));
        QCOMPARE(backend.calls.size(), beforeAppend + 2);
        picked = sentRows(backend);
        QCOMPARE(picked[0].toObject().value("region").toString(), QStringLiteral("UNKNOWN"));
        QCOMPARE(picked[1].toObject().value("region").toString(), QStringLiteral("CN"));
        QCOMPARE(picked[1].toObject().value("source_key").toString(), QStringLiteral("card-1"));
        QCOMPARE(picked[1].toObject().value("duty_name").toString(), suggested);
        answer(backend, previewCandidates(picked, "appended-cn"));
        QVERIFY(controller.previewValid());
        QCOMPARE(controller.sourceImageCount(), 2);
        controller.setCurrentRow(1);
        QVERIFY(controller.currentEvidence().value("duty_candidate_pending").toBool());
        QCOMPARE(backend.calls.size(), beforeAppend + 2);
    }

    void partialScreenshotCommitKeepsOnlyRemainingEvidenceAndAllowsAppend()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        const QString firstImage = bench.screenshot(QStringLiteral("first.png"));
        const QString retainedImage = bench.screenshot(QStringLiteral("retained.png"));
        const QString appendedImage = bench.screenshot(QStringLiteral("appended.png"));
        QVERIFY(!firstImage.isEmpty() && !retainedImage.isEmpty() && !appendedImage.isEmpty());
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        bench.attach(controller);
        controller.importFiles({firstImage, retainedImage});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 1, 10000);
        echo(backend);
        controller.updateCandidate(1, {{"reflection_text", "retained edit"}});
        controller.revalidate();
        echo(backend);
        controller.setRowSelected(0, true);
        confirmGuessedJob(controller, 0);
        controller.setCurrentRow(1);
        controller.setOwnRecordsConfirmed(true);
        const QVariantMap evidence = controller.currentEvidence();
        controller.commit();
        answer(backend, {{"imported_count", 1}, {"rows", QJsonArray{QJsonObject{{"row_number", 1}, {"status", "imported"}}}}});
        QCOMPARE(controller.rows().size(), 1);
        QCOMPARE(controller.sourceImageCount(), 1);
        QCOMPARE(controller.currentRow(), 0);
        QCOMPARE(controller.currentEvidence(), evidence);
        QCOMPARE(controller.currentEvidence().value("source_image").toString(), retainedImage);
        QCOMPARE(controller.currentCandidate().value("reflection_text").toString(), QStringLiteral("retained edit"));
        QCOMPARE(controller.rows().constFirst().toMap().value("row_number").toInt(), 2);
        QVERIFY(!controller.rows().constFirst().toMap().contains("source_row_number"));
        controller.importFiles({appendedImage});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 4, 10000);
        const QJsonArray remaining = sentRows(backend);
        QCOMPARE(remaining.size(), 2);
        QCOMPARE(remaining.first().toObject().value("reflection_text").toString(), QStringLiteral("retained edit"));
        answer(backend, previewCandidates(remaining));
        QCOMPARE(controller.sourceImageCount(), 2);
        QCOMPARE(controller.selectedCount(), 0);
        QCOMPARE(controller.currentEvidence().value("source_image").toString(), retainedImage);
        controller.setCurrentRow(1);
        QCOMPARE(controller.currentEvidence().value("source_image").toString(), appendedImage);
        // The retained card was originally number 2, the newly appended card is now number 2.
        ImportThemeState theme;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.open(1240, 800, "ImportAppendedCardNumbers.qml"), qPrintable(scene.qml.errors));
        auto *list = scene.find("importCandidates");
        QVERIFY(list);
        for (int i = 0; i < 2; ++i) {
            const QString name = QStringLiteral("importRecordRow%1").arg(i);
            QTRY_VERIFY(mrtest::findVisualItem(list, name));
            auto *delegate = mrtest::findVisualItem(list, name)->parentItem();
            QVERIFY(delegate);
            QCOMPARE(delegate->property("sourceRowNumber").toInt(), i + 1);
        }
    }
    void committedScreenshotBatchStartsFreshAfterAnInputError()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        const QString firstImage = bench.screenshot(QStringLiteral("committed.png"));
        const QString nextImage = bench.screenshot(QStringLiteral("new-batch.png"));
        QVERIFY(!firstImage.isEmpty() && !nextImage.isEmpty());
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        bench.attach(controller);
        controller.importFiles({firstImage});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 1, 10000);
        echo(backend, "to-commit");
        controller.setRowSelected(0, true);
        controller.updateCandidate(0, {{"reflection_text", "already stored old note"}});
        controller.revalidate();
        echo(backend, "edited-to-commit");
        confirmGuessedJob(controller, 0);
        controller.setOwnRecordsConfirmed(true);
        controller.commit();
        QCOMPARE(backend.calls.size(), 3);
        answer(backend, {{"imported_count", 1}, {"rows", QJsonArray{QJsonObject{{"row_number", 1}, {"status", "imported"}}}}});
        QCOMPARE(controller.phase(), QStringLiteral("complete"));
        QCOMPARE(controller.sourceImageCount(), 0);
        controller.importFiles({bench.path(QStringLiteral("missing.png"))});
        QVERIFY(!controller.errorText().isEmpty());
        QCOMPARE(controller.sourceImageCount(), 0);
        controller.cancel(); // A display phase change must not reopen a committed batch for append.
        controller.importFiles({nextImage});
        QVERIFY(!controller.ownRecordsConfirmed());
        QVERIFY(controller.rows().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 4, 10000);
        const QJsonArray nextCandidates = sentRows(backend);
        QCOMPARE(nextCandidates.size(), 1);
        QVERIFY(nextCandidates.first().toObject().value("reflection_text").toString() != QStringLiteral("already stored old note"));
        answer(backend, previewCandidates(nextCandidates, "fresh-batch"));
        QCOMPARE(controller.sourceImageCount(), 1);
        QCOMPARE(controller.selectedCount(), 0);
        QCOMPARE(controller.currentEvidence().value("source_image").toString(), nextImage);
    }

    void confirmOnlySelectedSuggestionsKeepsEachJob()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        bench.attach(controller);
        controller.importFiles({bench.screenshot(QStringLiteral("mixed.png"))});
        auto *engine = controller.findChild<mr::OfflineOcrEngine *>();
        QVERIFY(engine && controller.busy());
        // Supply uncertain matches before the stub's last card, independent of installed models.
        QVariantList guesses;
        for (int job : {19, 24, 28})
            guesses.append(QVariantMap{{"job_candidate_id", job}, {"job_candidate_name", mr::JobCatalog().jobName(job)},
                                       {"duty_name", QStringLiteral("混合职业")}, {"source_recorded_at", "2024-08-27 14:31:57"},
                                       {"reflection_text", QStringLiteral("有心得也要显示待确认")}});
        Q_EMIT engine->imageParsed(mr::ScreenshotImportStaging::project(guesses, {19, 24, 28}), {});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 1, 10000);
        answer(backend, withRow(previewCandidates(sentRows(backend)), 1, [](QJsonObject &row) {
            row.insert("status", "possible_duplicate");
        }));
        QCOMPARE(controller.rows().size(), 4);
        QCOMPARE(controller.selectedCount(), 0);
        controller.setAllImportableSelected(true);
        QCOMPARE(controller.selectedCount(), 4);
        controller.setAllImportableSelected(false);
        ImportThemeState theme;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.open(980, 640, "ImportPendingJobProbe.qml"), qPrintable(scene.qml.errors));
        auto *window = scene.window();
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        auto *dialog = scene.find<QObject>("importRecordsDialog");
        auto *confirm = scene.find("importConfirmSelectedJobs");
        auto *hint = scene.find("importSelectionHint");
        auto *filter = scene.find("importFilterPendingJobs");
        QVERIFY(dialog && confirm && hint && filter);
        QVERIFY(QMetaObject::invokeMethod(dialog, "checkAndNext"));
        QCOMPARE(controller.selectedCount(), 1);
        QCOMPARE(controller.currentRow(), 1);
        controller.setRowSelected(1, true);
        controller.setOwnRecordsConfirmed(true);
        QCOMPARE(controller.pendingJobSelectedCount(), 2);
        QVERIFY(!controller.canCommit());
        controller.commit();
        QCOMPARE(backend.calls.size(), 1);
        QTRY_VERIFY(hint->property("text").toString().contains(QStringLiteral("职业")));
        QTRY_VERIFY(confirm->isVisible() && confirm->width() > 0 && filter->isVisible());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          filter->mapToScene(filter->boundingRect().center()).toPoint());
        QTRY_COMPARE(dialog->property("activeFilter").toString(), QStringLiteral("pendingJobs"));
        auto *status = mrtest::findShownVisualItem(window->contentItem(), QStringLiteral("importReviewStatus1"));
        QVERIFY(status);
        QVERIFY(status->property("text").toString().contains(QStringLiteral("职业待确认")));
        QVERIFY(status->property("text").toString().contains(QStringLiteral("可能重复")));
        const QString evidence = qEnvironmentVariable("MR_IMPORT_ENTRY_SCREENSHOTS");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            QTest::qWait(100);
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(QStringLiteral("pending-jobs.png"))));
        }
        const auto before = controller.rows();
        controller.setOwnRecordsConfirmed(false);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          confirm->mapToScene(confirm->boundingRect().center()).toPoint());
        QTRY_COMPARE(controller.pendingJobSelectedCount(), 0);
        QVERIFY(!controller.canCommit());
        controller.setOwnRecordsConfirmed(true);
        QVERIFY(controller.canCommit());
        QCOMPARE(backend.calls.size(), 1);
        QCOMPARE(controller.selectedCount(), 2);
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
        for (int i = 0; i < 3; ++i) {
            const auto row = controller.rows().at(i).toMap();
            QCOMPARE(row.value("candidate"), before.at(i).toMap().value("candidate"));
            QCOMPARE(row.value("evidence").toMap().value("job_candidate_pending").toBool(), i == 2);
        }
    }

    void screenshotJobReviewFollowsRecognizer_data()
    {
        QTest::addColumn<bool>("changeJob");
        QTest::newRow("confirm-same-job") << false;
        QTest::newRow("manually-change-job") << true;
    }

    void screenshotJobReviewFollowsRecognizer()
    {
        QFETCH(bool, changeJob);
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());

        // Public builds test an uncertain template candidate; personal builds
        // test a known classifier candidate using an existing icon resource.
        const bool useClassifier = mr::JobIconClassifier().isAvailable();
        const QString jobsDirectory = bench.path(QStringLiteral("MentorRecorder/icons/jobs"));
        QVERIFY(QDir().mkpath(jobsDirectory));
        QImage glyph(56, 56, QImage::Format_ARGB32);
        glyph.fill(Qt::transparent);
        {
            QPainter painter(&glyph);
            painter.fillRect(QRect(5, 5, 8, 45), QColor(220, 185, 75));
            painter.fillRect(QRect(5, 5, 45, 8), QColor(220, 185, 75));
        }
        QVERIFY(glyph.save(QDir(jobsDirectory).filePath(QStringLiteral("34.png"))));
        QImage image = syntheticImportImage();
        if (useClassifier) {
            QPainter painter(&image);
            painter.fillRect(QRect(50, 110, 72, 72), QColor(85, 45, 45));
            const QImage known(QStringLiteral(":/resources/icons/jobs/28.png"));
            QVERIFY(!known.isNull());
            painter.drawImage(QRect(50, 110, 72, 72), known);
        }
        const QString imagePath = bench.path(QStringLiteral("synthetic.png"));
        QVERIFY(image.save(imagePath));
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        bench.attach(controller);
        controller.importFiles({imagePath});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 1, 10000);
        QCOMPARE(backend.calls.last().type, QStringLiteral("PreviewRunImport"));
        QCOMPARE(backend.calls.last().payload.value("source_kind").toString(), QStringLiteral("SCREENSHOT"));
        const QJsonArray candidates = sentRows(backend);
        QCOMPARE(candidates.size(), 1);
        const QJsonObject candidate = candidates.first().toObject();
        const int originalJob = candidate.value("job_id").toInt();
        QVERIFY(originalJob > 0);
        QVERIFY(!candidate.value("job_name").toString().isEmpty());
        const QString recognizedDuty = QStringLiteral("天然要寒沙斯塔夏溶洞");
        const QString canonicalDuty = QStringLiteral("天然要害沙斯塔夏溶洞");
        QCOMPARE(candidate.value("duty_name").toString(), canonicalDuty);
        QCOMPARE(candidate.value("reflection_text").toString(), QStringLiteral("合成心得第一行\n合成心得第二行"));
        for (const QString &key : {QStringLiteral("job_candidate_pending"), QStringLiteral("job_candidate_id"),
                                  QStringLiteral("icon_confidence"), QStringLiteral("icon_evidence_type"), QStringLiteral("source_image"),
                                  QStringLiteral("source_rect"), QStringLiteral("evidence"), QStringLiteral("needs_review"),
                                  QStringLiteral("ocr_duty_name"), QStringLiteral("duty_candidate_name"),
                                  QStringLiteral("duty_candidate_pending")})
            QVERIFY2(!candidate.contains(key), qPrintable(key));
        answer(backend, singleRowPreview(candidate));
        QVERIFY(controller.previewValid());
        QCOMPARE(controller.rows().size(), 1);
        QCOMPARE(controller.selectedCount(), 0);
        QVERIFY(!controller.rows().constFirst().toMap().value("selected").toBool());
        QVariantMap evidence = controller.currentEvidence();
        QCOMPARE(evidence.value("job_candidate_id").toInt(), originalJob);
        QCOMPARE(evidence.value("job_candidate_pending").toBool(), !useClassifier);
        if (useClassifier) {
            QCOMPARE(evidence.value("icon_evidence_type").toString(), QStringLiteral("classifier"));
            QVERIFY(evidence.value("icon_confidence").toDouble() >= 0.99);
        } else {
            QCOMPARE(evidence.value("icon_evidence_type").toString(), QStringLiteral("template"));
            QVERIFY(evidence.value("icon_confidence").toDouble() < 0.82);
        }
        QVERIFY(evidence.value("needs_review").toBool());
        QCOMPARE(evidence.value("source_image").toString(), imagePath);
        QCOMPARE(evidence.value("ocr_duty_name").toString(), recognizedDuty);
        QCOMPARE(evidence.value("duty_candidate_name").toString(), canonicalDuty);
        QVERIFY(evidence.value("duty_candidate_pending").toBool());
        const mr::JobCatalog catalog;
        QSet<int> eligible;
        const QVariantList battleJobs = catalog.battleJobs();
        for (const QVariant &job : battleJobs)
            eligible.insert(job.toMap().value("job_id").toInt());
        QVERIFY(eligible.contains(originalJob));
        controller.setOwnRecordsConfirmed(true);
        QVERIFY(!controller.canCommit());
        controller.setAllImportableSelected(true);
        QCOMPARE(controller.selectedCount(), 1);
        QCOMPARE(controller.pendingJobSelectedCount(), useClassifier ? 0 : 1);
        QCOMPARE(controller.canCommit(), useClassifier);
        if (!useClassifier) {
            controller.commit();
            QCOMPARE(backend.calls.size(), 1);
        }
        QSignalSpy changes(&controller, &mr::ImportRecordsController::changed);
        const QString reviewedDuty = changeJob ? QStringLiteral("手动合成副本") : canonicalDuty;
        controller.updateCandidate(0, {{"duty_name", reviewedDuty}});
        QVERIFY(!controller.currentEvidence().value("duty_candidate_pending").toBool());
        QVERIFY(!controller.rows().constFirst().toMap().value("evidence").toMap().value("duty_candidate_pending").toBool());
        QCOMPARE(controller.currentEvidence().value("job_candidate_pending").toBool(), !useClassifier);
        QCOMPARE(controller.currentCandidate().value("duty_name").toString(), reviewedDuty);
        QCOMPARE(controller.previewValid(), !changeJob);
        QCOMPARE(controller.selectedCount(), changeJob ? 0 : 1);
        QCOMPARE(controller.canCommit(), useClassifier && !changeJob);
        const int alternativeJob = originalJob == 19 ? 24 : 19;
        const int reviewedJob = changeJob ? alternativeJob : originalJob;
        controller.updateCandidate(0, {{"job_id", reviewedJob}, {"job_name", catalog.jobName(reviewedJob)}});
        if (changeJob || !useClassifier)
            QVERIFY(!changes.isEmpty());
        QVERIFY(!controller.currentEvidence().value("job_candidate_pending").toBool());
        QVERIFY(!controller.rows().constFirst().toMap().value("evidence").toMap().value("job_candidate_pending").toBool());
        QCOMPARE(controller.currentCandidate().value("job_id").toInt(), reviewedJob);
        QCOMPARE(backend.calls.size(), 1); // Confirmation/edit never sends an implicit commit or preview.
        if (!changeJob) {
            QVERIFY(controller.previewValid());
            QCOMPARE(controller.selectedCount(), 1);
            QCOMPARE(controller.pendingJobSelectedCount(), 0);
            QVERIFY(controller.canCommit());
        } else {
            QVERIFY(!controller.previewValid());
            QCOMPARE(controller.selectedCount(), 0);
            QVERIFY(!controller.canCommit());
            controller.revalidate();
            QCOMPARE(backend.calls.size(), 2);
            QCOMPARE(backend.calls.last().payload.value("source_kind").toString(), QStringLiteral("SCREENSHOT"));
            const QJsonObject edited = sentRows(backend).first().toObject();
            QCOMPARE(edited.value("job_id").toInt(), reviewedJob);
            QCOMPARE(edited.value("job_name").toString(), catalog.jobName(reviewedJob));
            QCOMPARE(edited.value("duty_name").toString(), reviewedDuty);
            QVERIFY(!edited.contains("job_candidate_pending"));
            QVERIFY(!edited.contains("ocr_duty_name"));
            QVERIFY(!edited.contains("duty_candidate_name"));
            QVERIFY(!edited.contains("duty_candidate_pending"));
            answer(backend, singleRowPreview(edited, {}, QStringLiteral("manual-job-preview")));
            QVERIFY(controller.previewValid());
            QCOMPARE(controller.currentCandidate().value("job_id").toInt(), reviewedJob);
            QVERIFY(!controller.currentEvidence().value("job_candidate_pending").toBool());
            QCOMPARE(controller.currentEvidence().value("job_candidate_id").toInt(), originalJob);
            QCOMPARE(controller.currentCandidate().value("duty_name").toString(), reviewedDuty);
            QVERIFY(!controller.currentEvidence().value("duty_candidate_pending").toBool());
            QCOMPARE(controller.currentEvidence().value("ocr_duty_name").toString(), recognizedDuty);
            QCOMPARE(controller.selectedCount(), 1); // The explicitly chosen screenshot survives a valid re-preview.
        }
        for (const auto &call : std::as_const(backend.calls))
            QCOMPARE(call.type, QStringLiteral("PreviewRunImport"));
    }

    // Audit RV3-1: adding screenshots re-sends the whole batch as well. When the batch with the
    // new rows would be refused as too large, the new screenshots are dropped before anything is
    // sent, and the accepted batch stays as it was.
    void screenshotAppendBeyondTheBudgetIsRefusedBeforeItIsSent()
    {
        constexpr qint64 budget = mr::ipc::kMaxFrameBytes * 3 / 4;
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        const QString firstImage = bench.screenshot(QStringLiteral("first.png"));
        const QString secondImage = bench.screenshot(QStringLiteral("second.png"));
        QVERIFY(!firstImage.isEmpty() && !secondImage.isEmpty());
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        bench.attach(controller);
        controller.importFiles({firstImage});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 1, 10000);
        echo(backend, "initial-image");
        // What the Collector measures, as long as the rows hold nothing it spells wider than Qt.
        const auto candidateBytes = [](const QJsonObject &payload) {
            const QByteArray json = QJsonDocument(payload.value("rows").toArray()).toJson(QJsonDocument::Compact);
            for (const char *wider : {"+", "&", "'", "<", ">", "`", "\\\"", "\\u", "\xE3\x80\x80", "\xC2\xA0"})
                if (json.contains(wider))
                    return static_cast<qint64>(-1);
            return static_cast<qint64>(json.size());
        };
        // One long note brings the accepted batch to 50 bytes under the budget.
        controller.updateCandidate(0, {{"reflection_text", QString(1000, QLatin1Char('x'))}});
        controller.revalidate();
        const qint64 measured = candidateBytes(backend.calls.last().payload);
        QVERIFY(measured > 0);
        echo(backend, "measured");
        controller.updateCandidate(0, {{"reflection_text", QString(1000 + static_cast<int>(budget - 50 - measured), QLatin1Char('x'))}});
        controller.revalidate();
        QCOMPARE(candidateBytes(backend.calls.last().payload), budget - 50);
        echo(backend, "full");
        QVERIFY(controller.previewValid());
        const QVariantList original = controller.rows();
        const int calls = static_cast<int>(backend.calls.size());

        controller.importFiles({secondImage});
        QTRY_VERIFY_WITH_TIMEOUT(!controller.busy(), 10000);
        QCOMPARE(static_cast<int>(backend.calls.size()), calls);
        QVERIFY(controller.previewValid());
        QCOMPARE(controller.rows(), original);
        QCOMPARE(controller.sourceImageCount(), 1);
        QCOMPARE(controller.errorText(),
                 QString::fromUtf8("加入新截图后这批记录太大，无法校验。未添加新记录，原批次已保留；请把新截图放到下一批导入。"));
    }

    void componentPromptRequiresConsentAndCancelKeepsPreview()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        QStringList actions;
        controller.setOcrComponentStartForTesting([&](const QString &action, const QString &file) {
            QVERIFY(file.isEmpty()); // No screenshot path is ever sent to the component helper.
            actions.append(action);
        });
        auto *job = controller.findChild<mr::OcrComponentJob *>();
        QVERIFY(job);
        controller.importText(QStringLiteral("副本\t职业\n合成副本\t战士"));
        answer(backend, preview());
        controller.setRowSelected(0, true);
        const auto rows = controller.rows();
        QVERIFY(controller.previewValid());
        ImportThemeState theme;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.open(1100, 720, "OcrComponent.qml"), qPrintable(scene.qml.errors));
        auto *window = scene.window();
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        QVERIFY(actions.isEmpty());
        controller.importFiles({QUrl::fromLocalFile(bench.screenshot(QStringLiteral("source.png")))});
        QCOMPARE(actions, QStringList{"probe"});
        controller.downloadOcrComponent(false);
        Q_EMIT job->missing();
        controller.downloadOcrComponent(true); // Mirror only follows a failed GitHub attempt.
        QCOMPARE(actions.size(), 1);
        QTRY_VERIFY(scene.find("importOcrDownload") && scene.find("importOcrDownload")->isVisible());
        auto *mirror = scene.find("importOcrMirror");
        auto *purpose = scene.find("importOcrPurpose");
        QVERIFY(mirror && !mirror->isVisible() && purpose);
        QVERIFY(purpose->property("text").toString().contains("103 MiB"));
        QVERIFY(scene.find("importOcrOffline")->isVisible());
        const QString evidence = qEnvironmentVariable("MR_IMPORT_ENTRY_SCREENSHOTS");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            QTest::qWait(100);
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(QStringLiteral("ocr-consent.png"))));
        }
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(scene.find("importOcrDownload")));
        QTRY_COMPARE(actions.last(), QStringLiteral("github"));
        Q_EMIT job->progress(1048576, 0);
        QVERIFY(controller.statusText().contains("MiB"));
        Q_EMIT job->failed(QStringLiteral("download"));
        QTRY_VERIFY(mirror->isVisible() && mirror->width() > 0);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(mirror));
        QTRY_COMPARE(actions.last(), QStringLiteral("gitcode"));
        Q_EMIT job->progress(1048576, 2097152);
        QVERIFY(controller.statusText().contains(" / "));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!controller.busy());
        Q_EMIT job->ready(bench.path("test-app")); // Late completion cannot take over the table.
        QVERIFY(controller.previewValid());
        QCOMPARE(controller.rows(), rows);
        QCOMPARE(controller.selectedCount(), 1);
        QCOMPARE(backend.calls.size(), 1);
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }

    void componentImportResumesOnlyTheOriginalClipboardAndRechecksTheNextBatch()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        QStringList actions;
        const QString zip = bench.path("component.zip");
        createFile(zip, "test archive");
        controller.setOcrComponentStartForTesting([&](const QString &action, const QString &file) {
            QCOMPARE(file, action == "import" ? zip : QString());
            actions.append(action);
        });
        auto *job = controller.findChild<mr::OcrComponentJob *>();
        QVERIFY(job);
        QGuiApplication::clipboard()->setImage(syntheticImportImage());
        controller.pasteClipboard();
        QGuiApplication::clipboard()->setText(QStringLiteral("replaced"));
        QCOMPARE(actions, QStringList{"probe"});
        Q_EMIT job->missing();
        controller.importOcrComponent(QStringLiteral("//server/share/remote.zip"));
        QCOMPARE(actions.size(), 1);
        controller.importOcrComponent(zip);
        QCOMPARE(actions.last(), QStringLiteral("import"));
        Q_EMIT job->failed(QStringLiteral("invalid"));
        QCOMPARE(controller.ocrComponentState(), QStringLiteral("failed"));
        controller.importOcrComponent(zip);
        QCOMPARE(actions.size(), 3);
        QVERIFY(backend.calls.isEmpty());
        Q_EMIT job->ready(bench.path("test-app"));
        Q_EMIT job->ready(bench.path("test-app"));
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 1, 10000);
        echo(backend, "clipboard");
        const QString original = controller.currentEvidence().value("source_image").toString();
        QVERIFY(QFileInfo::exists(original));
        const QString next = bench.screenshot("next.png");
        controller.importFiles({next});
        QCOMPARE(actions.last(), QStringLiteral("probe"));
        Q_EMIT job->ready(bench.path("test-app"));
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 2, 10000);
        echo(backend, "append");
        QCOMPARE(controller.sourceImageCount(), 2);
        QCOMPARE(actions.size(), 4);
        controller.reset();
        QVERIFY(!QFileInfo::exists(original));
    }

    void componentDownloadRechecksInputsBeforeReplacingTable()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.setOcrComponentStartForTesting([](const QString &, const QString &) {});
        auto *job = controller.findChild<mr::OcrComponentJob *>();
        QVERIFY(job);
        controller.importText(QStringLiteral("副本\t职业\n合成副本\t战士"));
        answer(backend, preview());
        controller.setRowSelected(0, true);
        const auto original = controller.rows();
        for (bool truncateImage : {true, false}) {
            const QString image = bench.screenshot("pending.png");
            controller.importFiles({image});
            Q_EMIT job->missing();
            controller.downloadOcrComponent(false);
            QCOMPARE(controller.ocrComponentState(), QStringLiteral("downloading"));
            if (truncateImage)
                createFile(image, {});
            Q_EMIT job->ready(bench.path(truncateImage ? "test-app" : "removed"));
            QVERIFY(!controller.busy() && controller.previewValid() && !controller.errorText().isEmpty());
            QCOMPARE(controller.rows(), original);
            QCOMPARE(controller.selectedCount(), 1);
            QCOMPARE(backend.calls.size(), 1);
        }
    }

    void componentDownloadRechecksLocalPathsBeforeResuming()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        mr::ImportRecordsController controller;
        controller.setOcrComponentStartForTesting([](const QString &, const QString &) {});
        auto *job = controller.findChild<mr::OcrComponentJob *>();
        QVERIFY(job);
        controller.importFiles({bench.screenshot("before.png")});
        Q_EMIT job->missing();
        controller.downloadOcrComponent(false);
        Q_EMIT job->verifying();
        QCOMPARE(controller.ocrComponentState(), QStringLiteral("verifying"));
        controller.setNetworkPathCheckForTesting([](const QString &path) { return path.endsWith("before.png"); });
        Q_EMIT job->ready(bench.path("test-app"));
        QVERIFY(!controller.busy());
        QVERIFY(!controller.errorText().isEmpty());
        QVERIFY(controller.sourceKind().isEmpty());
    }

    void unavailableEngineDoesNotWriteHistory()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString imagePath = directory.filePath("sample.png");
        QImage image(100, 100, QImage::Format_RGB32);
        image.fill(Qt::white);
        QVERIFY(image.save(imagePath));
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.setOcrApplicationDirectoryForTesting(directory.path());
        controller.importFiles({imagePath});
        QVERIFY(!controller.busy());
        QVERIFY(controller.errorText().contains(QStringLiteral("缺少")));
        QVERIFY(backend.calls.isEmpty());
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ScreenshotImportBatch)
{
    if (const int engine = runAsOcrEngine(argc, argv); engine >= 0)
        return engine;
    mrtest::passOcrStubEnvironment();
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication application(argc, argv);
    ScreenshotImportBatchTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ScreenshotImportBatchTests.moc"
