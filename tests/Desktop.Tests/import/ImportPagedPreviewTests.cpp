// Import previews the Collector answers page by page, and batches near the size it re-checks: the
// whole batch or nothing, a refusal shown in the Collector's words, and an edit that would make an
// accepted batch uncommittable refused before anything changes. Split from
// ImportRecordsControllerTests.cpp; the dialog's pages are in ImportDialogInteractionTests.cpp.

#include "DesktopTestRunner.h"
#include "ImportControllerTestSupport.h"
#include "ImportRecordsController.h"
#include "IpcFraming.h"

#include <QApplication>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQuickStyle>
#include <QTest>

namespace {
class ImportPagedPreviewTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // Audit 2026-10-20 H2-3 (Desktop side): a paged preview the Collector refuses up front as too
    // large is reported in its own words, is not retried as a legacy request, and keeps the input.
    void oversizedPagedPreviewRefusalIsShownAsTheCollectorSaysIt()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        QCOMPARE(backend.calls.last().payload.value("page_size").toInt(), 100);
        const QString tooLarge = QStringLiteral("预览内容过多，暂时无法显示。请拆分文件或减少本批记录后重试。");
        backend.calls.last().reply->fail(QStringLiteral("ERR_BAD_REQUEST"), tooLarge, QJsonObject{},
                                         QJsonObject{{"key", "import.preview.too_large"}});
        QCoreApplication::processEvents();
        QCOMPARE(backend.calls.size(), 1);
        QVERIFY(!controller.busy());
        QVERIFY(!controller.previewValid());
        QVERIFY(controller.rows().isEmpty());
        QCOMPARE(controller.errorText(), tooLarge);
        controller.revalidate();
        QCOMPARE(backend.calls.last().payload.value("text").toString(), QStringLiteral("副本\n合成副本"));
    }

    // Audit 2026-10-20 H2-3 / RV3-1 / RV5-1 (Desktop side): every edit, zone change and 重新校验
    // re-sends the whole batch in one request, and the Collector re-checks it only while its
    // candidates, written as one JSON array in its own spelling, stay within three quarters of a
    // frame (RunImportService.MaxPreviewResponseBytes). A change after which that request would be
    // refused, and a 重新校验 that would be refused, are refused before anything changes, so an
    // accepted batch always stays committable.
    void acceptedLargeBatchIsNeverEditedIntoAnUncommittableOne()
    {
        constexpr int count = 255;
        constexpr qint64 budget = mr::ipc::kMaxFrameBytes * 3 / 4;
        const auto pages = [](const QJsonArray &candidates, const QString &id) {
            QList<QJsonObject> result;
            for (int page = 1; (static_cast<qsizetype>(page) - 1) * 100 < candidates.size(); ++page) {
                QJsonArray rows;
                for (int i = (page - 1) * 100; i < qMin(static_cast<int>(candidates.size()), page * 100); ++i)
                    rows.append(QJsonObject{{"row_number", i + 1}, {"status", "new"}, {"can_import", true},
                        {"candidate", candidates[i]}, {"errors", QJsonArray{}}, {"warnings", QJsonArray{}}});
                result.append(QJsonObject{{"preview_id", id}, {"source_kind", "PASTE"}, {"source_name", QStringLiteral("粘贴的表格")},
                    {"summary", QJsonObject{{"total", candidates.size()}, {"new", candidates.size()}}}, {"rows", rows},
                    {"page_info", QJsonObject{{"page", page}, {"page_size", 100}, {"total", candidates.size()}}}});
            }
            return result;
        };
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        const auto answerPaged = [&](const QJsonArray &candidates, const QString &id) {
            const QList<QJsonObject> answers = pages(candidates, id);
            const int before = static_cast<int>(backend.calls.size()) - 1;
            for (int page = 0; page < answers.size(); ++page) {
                QTRY_COMPARE(static_cast<int>(backend.calls.size()), before + page + 1);
                answer(backend, answers[page]);
            }
        };
        // What the Collector measures. Until the '+' edit below these candidates hold only ASCII
        // letters, digits, spaces and CJK, which it writes exactly as Qt does.
        const auto candidateBytes = [](const QJsonObject &payload) {
            return static_cast<qint64>(QJsonDocument(payload.value("rows").toArray()).toJson(QJsonDocument::Compact).size());
        };
        QJsonArray candidates;
        for (int i = 0; i < count; ++i)
            candidates.append(QJsonObject{{"duty_name", QStringLiteral("合成副本 %1").arg(i + 1)},
                                          {"reflection_text", QString(12000, QLatin1Char('x'))}});
        controller.importText(QStringLiteral("副本\n合成副本"));
        answerPaged(candidates, QStringLiteral("large-1"));
        QVERIFY(controller.previewValid());
        controller.setOwnRecordsConfirmed(true);
        controller.revalidate(); // The request every later edit re-sends.
        const QJsonObject resent = backend.calls.last().payload;
        const qint64 slack = budget - candidateBytes(resent);
        QVERIFY2(slack > 0 && slack < 200LL * 1024, qPrintable(QString::number(slack)));
        answerPaged(resent.value("rows").toArray(), QStringLiteral("large-2"));
        QVERIFY(controller.canCommit());

        // Within the budget in Qt's spelling, beyond it in the Collector's, which writes '+' as a
        // six-byte escape: refused before anything changes.
        const int calls = static_cast<int>(backend.calls.size());
        controller.updateCandidate(0, {{"reflection_text", QString(12000, QLatin1Char('x'))
                                                               + QString(static_cast<int>(slack / 3) + 1, QLatin1Char('+'))}});
        QVERIFY(controller.previewValid());
        QVERIFY(controller.canCommit());
        QCOMPARE(controller.currentCandidate().value("reflection_text").toString().size(), 12000);
        QVERIFY(!controller.errorText().isEmpty());
        QCOMPARE(static_cast<int>(backend.calls.size()), calls);

        // One character too many: refused the same way.
        controller.updateCandidate(0, {{"reflection_text", QString(12000 + static_cast<int>(slack) + 1, QLatin1Char('x'))}});
        QVERIFY(controller.previewValid());
        QVERIFY(controller.canCommit());
        QCOMPARE(controller.currentCandidate().value("reflection_text").toString().size(), 12000);
        QVERIFY(!controller.errorText().isEmpty());
        QCOMPARE(static_cast<int>(backend.calls.size()), calls);

        // Exactly the budget: accepted, and the re-check really goes out, in one frame.
        controller.updateCandidate(0, {{"reflection_text", QString(12000 + static_cast<int>(slack), QLatin1Char('x'))}});
        QVERIFY(!controller.previewValid());
        controller.revalidate();
        const QJsonObject edited = backend.calls.last().payload;
        QCOMPARE(candidateBytes(edited), budget);
        QVERIFY(!mr::ipc::encodeFrame(mr::ipc::makeRequest(QStringLiteral("00000000-0000-4000-8000-000000000000"),
                                                          QStringLiteral("PreviewRunImport"), edited)).isEmpty());
        answerPaged(edited.value("rows").toArray(), QStringLiteral("large-3"));
        QVERIFY(controller.canCommit());

        // No room left: a batch setting is refused the same way.
        controller.batchUpdateSelected({{"result", "UNKNOWN"}});
        QVERIFY(controller.previewValid());
        QVERIFY(controller.canCommit());
        QCOMPARE(static_cast<int>(backend.calls.size()), calls + 3);
        QVERIFY(!controller.currentCandidate().contains("result"));
        controller.commit();
        QCOMPARE(backend.calls.last().type, QStringLiteral("CommitRunImport"));
        QCOMPARE(backend.calls.last().payload.value("row_numbers").toArray().size(), count);
        answer(backend, {{"imported_count", count}});

        // A service without the up-front limit may still hand over a batch beyond the budget,
        // though within one frame: it can be imported as it is, but nothing - not the zone, not an
        // edit, not 重新校验 - gives up its accepted preview for a re-check the Collector refuses.
        QJsonArray oversized = candidates;
        for (int i = count; i < count + 20; ++i)
            oversized.append(QJsonObject{{"duty_name", QStringLiteral("合成副本 %1").arg(i + 1)},
                                         {"reflection_text", QString(12000, QLatin1Char('x'))}});
        controller.importText(QStringLiteral("副本\n更大的批次"));
        answerPaged(oversized, QStringLiteral("oversized"));
        controller.setOwnRecordsConfirmed(true);
        QVERIFY(controller.canCommit());
        const int beforeRefusals = static_cast<int>(backend.calls.size());
        controller.setTimeZone(QStringLiteral("+09:00"));
        QCOMPARE(controller.timeZone(), QStringLiteral("+08:00"));
        QVERIFY(controller.previewValid());
        QVERIFY(!controller.errorText().isEmpty());
        controller.updateCandidate(0, {{"reflection_text", QStringLiteral("短")}});
        QVERIFY(controller.previewValid());
        QCOMPARE(static_cast<int>(backend.calls.size()), beforeRefusals);
        controller.revalidate();
        QVERIFY(controller.previewValid());
        QVERIFY(controller.canCommit());
        QVERIFY(!controller.busy());
        QCOMPARE(static_cast<int>(backend.calls.size()), beforeRefusals);
        QCOMPARE(controller.errorText(),
                 QString::fromUtf8("这批记录太大，无法重新校验，当前内容没有改动。请分成几批重新导入。"));
        controller.commit();
        QCOMPARE(backend.calls.last().type, QStringLiteral("CommitRunImport"));
        QCOMPARE(backend.calls.last().payload.value("row_numbers").toArray().size(), count + 20);
    }

    void pagedPreviewAcceptsOnlyWholeBatchAndKeepsOriginalCandidates()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.setBaselineCount(2200);
        controller.setBaselineLoaded(true);
        controller.importText(QStringLiteral("副本\n合成副本"));
        QCOMPARE(backend.calls.last().payload.value("page_size").toInt(), 100);
        controller.setOwnRecordsConfirmed(true);
        for (int page = 1; page <= 21; ++page) {
            QTRY_COMPARE(backend.calls.size(), page);
            if (page > 1)
                QCOMPARE(backend.calls.last().payload, (QJsonObject{{"preview_id", "paged-preview"}, {"page", page}}));
            QVERIFY(controller.busy());
            QVERIFY(!controller.previewValid());
            QVERIFY(!controller.canCommit());
            answer(backend, pagedPreview(2090, page, 100, "paged-preview", 1));
        }
        QVERIFY(!controller.busy());
        QVERIFY(controller.previewValid());
        QCOMPARE(controller.rows().size(), 2090);
        QCOMPARE(controller.selectedCount(), 2090);
        QCOMPARE(controller.contributingSelectedCount(), 2090);
        QCOMPARE(controller.baselineDeductionPreview(), 2090);
        controller.setCurrentRow(2089);
        QCOMPARE(controller.currentCandidate().value("job_id").toInt(), 21);
        controller.updateCandidate(2089, {{"reflection_text", QStringLiteral("末页修改")}});
        controller.revalidate();
        const QJsonArray candidates = sentRows(backend);
        QCOMPARE(candidates.size(), 2090);
        QVERIFY(!candidates.last().toObject().contains("job_id")); // Display projection cannot alter source meaning.
        QCOMPARE(candidates.last().toObject().value("reflection_text").toString(), QStringLiteral("末页修改"));
        QVERIFY(QJsonDocument(backend.calls.last().payload).toJson(QJsonDocument::Compact).size() < 4LL * 1024 * 1024);
        answer(backend, previewCandidates(candidates, "revalidated"));
        QCOMPARE(controller.selectedCount(), 2090); // XLSX physical rows 2..2091 become raw candidate rows 1..2090.
        controller.setAllImportableSelected(false);
        controller.setRowSelected(0, true);
        controller.setRowSelected(2089, true);
        controller.commit();
        QCOMPARE(backend.calls.last().payload.value("row_numbers").toArray(), (QJsonArray{1, 2090}));
    }

    void pagedPreviewRejectsInconsistentOrFailedContinuation_data()
    {
        QTest::addColumn<QString>("defect");
        for (const char *defect : {"id", "page", "page_size", "total", "summary", "source", "duplicate_row", "short_page", "failed"})
            QTest::newRow(defect) << QString::fromLatin1(defect);
    }

    void pagedPreviewRejectsInconsistentOrFailedContinuation()
    {
        QFETCH(QString, defect);
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n保留输入"));
        answer(backend, pagedPreview(5, 1, 2)); // Service can freeze a smaller page size.
        QTRY_COMPARE(backend.calls.size(), 2);
        QJsonObject next = pagedPreview(5, 2, 2);
        QJsonObject info = next.value("page_info").toObject();
        if (defect == QLatin1String("id")) next.insert("preview_id", "other-preview");
        if (defect == QLatin1String("page")) info.insert("page", 3);
        if (defect == QLatin1String("page_size")) info.insert("page_size", 3);
        if (defect == QLatin1String("total")) info.insert("total", 6);
        if (defect == QLatin1String("summary")) next.insert("summary", QJsonObject{{"total", 5}, {"new", 4}});
        if (defect == QLatin1String("source")) next.insert("source_name", "other-source");
        QJsonArray rows = next.value("rows").toArray();
        if (defect == QLatin1String("duplicate_row")) {
            auto row = rows.first().toObject(); row.insert("row_number", 1); rows[0] = row;
        }
        if (defect == QLatin1String("short_page")) rows.removeLast();
        next.insert("rows", rows);
        next.insert("page_info", info);
        if (defect == QLatin1String("failed")) backend.calls.last().reply->fail("ERR_TIMEOUT", QStringLiteral("续页失败"));
        else answer(backend, next);
        QVERIFY(!controller.busy());
        QVERIFY(!controller.previewValid());
        QVERIFY(controller.rows().isEmpty());
        QVERIFY(!controller.errorText().isEmpty());
        controller.revalidate();
        QCOMPARE(backend.calls.last().payload.value("text").toString(), QStringLiteral("副本\n保留输入"));
    }

    void pagedPreviewCancellationIgnoresLateContinuation()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n旧批次"));
        answer(backend, pagedPreview(3, 1, 2));
        QTRY_COMPARE(backend.calls.size(), 2);
        auto late = backend.calls.last().reply;
        controller.cancel();
        controller.importText(QStringLiteral("副本\n新批次"));
        answer(backend, preview("new-preview"));
        const auto accepted = controller.rows();
        late->succeed(pagedPreview(3, 2, 2));
        QCOMPARE(controller.rows(), accepted);
        QVERIFY(controller.previewValid());
        QVERIFY(!controller.busy());
    }

    void pagedPreviewDowngradesOnlyExplicitUnsupportedField()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        const QJsonObject initial = backend.calls.last().payload;
        backend.calls.last().reply->fail("ERR_BAD_REQUEST", QStringLiteral("请求包含契约未声明的字段 page_size。"));
        QTRY_COMPARE(backend.calls.size(), 2);
        QJsonObject legacy = initial; legacy.remove("page_size");
        QCOMPARE(backend.calls.last().payload, legacy);
        answer(backend, preview());
        QVERIFY(controller.previewValid());
        controller.revalidate();
        const qsizetype beforeFailure = backend.calls.size();
        backend.calls.last().reply->fail("ERR_BAD_REQUEST", QStringLiteral("其他请求错误"));
        QCoreApplication::processEvents();
        QCOMPARE(backend.calls.size(), beforeFailure);
        QVERIFY(!controller.previewValid());
    }

    void completeLegacyPreviewRejectsMissingRowsOrDuplicateIdentity_data()
    {
        QTest::addColumn<bool>("duplicate");
        QTest::newRow("missing-page-info-and-rows") << false;
        QTest::newRow("duplicate-row-number") << true;
    }

    void completeLegacyPreviewRejectsMissingRowsOrDuplicateIdentity()
    {
        QFETCH(bool, duplicate);
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n保留原输入"));
        QJsonObject response = preview();
        if (duplicate)
            response = withRow(response, 1, [](QJsonObject &row) { row.insert("row_number", 1); });
        else
            response.insert("summary", QJsonObject{{"total", 2090}, {"new", 2090}});
        answer(backend, response);
        QVERIFY(!controller.previewValid());
        QVERIFY(controller.rows().isEmpty());
        QVERIFY(!controller.busy());
        QVERIFY(!controller.errorText().isEmpty());
        controller.revalidate();
        QCOMPARE(backend.calls.last().payload.value("text").toString(), QStringLiteral("副本\n保留原输入"));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ImportPagedPreview)
{
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication application(argc, argv);
    ImportPagedPreviewTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ImportPagedPreviewTests.moc"
