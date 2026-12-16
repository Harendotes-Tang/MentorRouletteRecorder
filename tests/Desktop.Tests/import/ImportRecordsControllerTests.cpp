// The import controller's own rules over a recording backend: own-record confirmation, the commit
// and its retry, selection and revalidation, candidate edits (duty identity and category, job) and
// the template files. Its other suites: ImportBaselineDeduction, ImportPagedPreview, ImportSource,
// ScreenshotImportBatch, and ImportDialogInteraction and ImportDialogMinimumSize for the production
// dialog over the controller.

#include "DesktopTestRunner.h"
#include "ImportControllerTestSupport.h"
#include "ImportRecordsController.h"
#include "JobCatalog.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQuickStyle>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

namespace {

class ImportRecordsControllerTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void embeddedTemplateSavesPreservePreviewAndFailures()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, preview());
        controller.setOwnRecordsConfirmed(true);
        const auto rows = controller.rows();
        const auto candidate = controller.currentCandidate();
        const int selected = controller.selectedCount();
        const qsizetype calls = backend.calls.size();
        for (const QString &suffix : {QStringLiteral("xlsx"), QStringLiteral("json")}) {
            const QString path = directory.filePath(QStringLiteral("填写模板.") + suffix);
            QVERIFY2(controller.saveTemplateToPath(suffix, path), qPrintable(controller.templateErrorText()));
            QFile saved(path);
            QFile resource(QStringLiteral(":/resources/import-templates/personal-records.") + suffix);
            QVERIFY(saved.open(QIODevice::ReadOnly));
            QVERIFY(resource.open(QIODevice::ReadOnly));
            const QByteArray bytes = saved.readAll();
            QCOMPARE(bytes, resource.readAll());
            QVERIFY(controller.templateStatusText().contains(QDir::toNativeSeparators(path)));
            if (suffix == QLatin1String("json")) {
                const auto doc = QJsonDocument::fromJson(bytes);
                QVERIFY(doc.isArray());
                QCOMPARE(doc.array().size(), 1);
                const auto row = doc.array().first().toObject();
                QVERIFY(!row.contains("run_id"));
                QVERIFY(row.value("entered_at_utc").isNull());
                QVERIFY(row.value("ended_at_utc").isNull());
                QVERIFY(row.value("duty_name").toString().isEmpty());
            }
        }
        const QString existing = directory.filePath(QStringLiteral("保留.json"));
        createFile(existing, "existing-content");
        QVERIFY(!controller.saveTemplateToPath(QStringLiteral("XLSX"), existing));
        QFile original(existing);
        QVERIFY(original.open(QIODevice::ReadOnly));
        QCOMPARE(original.readAll(), QByteArray("existing-content"));
        QVERIFY(!controller.templateErrorText().isEmpty());
        QVERIFY(controller.templateStatusText().isEmpty());
        QVERIFY(!controller.saveTemplateToPath(QStringLiteral("JSON"), directory.filePath(QStringLiteral("missing/记录.json"))));
        QVERIFY(!controller.saveTemplateToPath(QStringLiteral("XLS"), directory.filePath(QStringLiteral("记录.xls"))));
        QCOMPARE(controller.rows(), rows);
        QCOMPARE(controller.currentCandidate(), candidate);
        QCOMPARE(controller.selectedCount(), selected);
        QVERIFY(controller.ownRecordsConfirmed());
        QVERIFY(controller.previewValid());
        QCOMPARE(backend.calls.size(), calls);
        QVERIFY(controller.templateInstructions().contains(QStringLiteral("毫秒")));
        QVERIFY(controller.templateInstructions().contains(QStringLiteral("null")));
        QVERIFY(controller.templateInstructions().contains(QStringLiteral("2000")));

        QTimer::singleShot(0, qApp, [] {
            const QWidgetList topLevels = QApplication::topLevelWidgets();
            for (QWidget *widget : topLevels)
                if (auto *chooser = qobject_cast<QFileDialog *>(widget))
                    chooser->reject();
        });
        controller.saveTemplate(QStringLiteral("JSON"));
        QVERIFY(controller.templateErrorText().isEmpty());
        QCOMPARE(controller.templateStatusText(), QStringLiteral("已取消保存模板。"));
        QCOMPARE(controller.rows(), rows);
        QCOMPARE(controller.selectedCount(), selected);
        QVERIFY(controller.ownRecordsConfirmed());
        QCOMPARE(backend.calls.size(), calls);
    }

    void successfulRowsRemovedWhileOtherCandidatesRemain()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        QJsonArray candidates;
        for (int i = 1; i <= 5; ++i)
            candidates.append(QJsonObject{{"duty_name", QString::number(i)}, {"reflection_text", QStringLiteral("保留正文")}});
        answer(backend, withRow(previewCandidates(candidates, "mixed", {10, 20, 30, 40, 50}), 4, [](QJsonObject &row) {
            row.insert("status", "invalid");
            row.insert("can_import", false);
        }));
        controller.setRowSelected(3, false);
        controller.setCurrentRow(3);
        const QVariantMap current = controller.currentCandidate();
        controller.setOwnRecordsConfirmed(true);
        controller.commit();
        answer(backend, {{"imported_count", 1}, {"duplicate_count", 1}, {"conflict_count", 1},
            {"rows", QJsonArray{QJsonObject{{"row_number", 10}, {"status", "imported"}},
                                QJsonObject{{"row_number", 20}, {"status", "duplicate"}},
                                QJsonObject{{"row_number", 30}, {"status", "conflict"}},
                                QJsonObject{{"row_number", 40}, {"status", "imported"}}}}});
        QCOMPARE(controller.rows().size(), 4); // Never clear an unsubmitted row, even if a malformed receipt names it.
        QCOMPARE(controller.summary().value("total").toInt(), 4);
        QCOMPARE(controller.summary().value("invalid").toInt(), 1);
        QCOMPARE(controller.currentCandidate(), current);
        QCOMPARE(controller.currentRow(), 2);
        QCOMPARE(controller.selectedCount(), 0);
        QVERIFY(!controller.previewValid());
        controller.revalidate();
        const QJsonArray remaining = sentRows(backend);
        QCOMPARE(remaining.size(), 4);
        for (int i = 0; i < remaining.size(); ++i)
            QCOMPARE(remaining[i], candidates[i + 1]);
        answer(backend, previewCandidates(remaining, "remaining"));
        QCOMPARE(controller.selectedCount(), 0);
        controller.setRowSelected(2, true);
        controller.commit();
        QCOMPARE(backend.calls.last().payload.value("row_numbers").toArray(), QJsonArray{3});
        answer(backend, {{"imported_count", 1}, {"rows", QJsonArray{QJsonObject{{"row_number", 3}, {"status", "imported"}}}}});
        QCOMPARE(controller.rows().size(), 3);
        QVERIFY(controller.currentCandidate().value("duty_name").toString() != QStringLiteral("4"));
    }

    void failedAndUnidentifiedCommitsPreserveCandidates()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, preview());
        controller.setOwnRecordsConfirmed(true);
        const QVariantList rows = controller.rows();
        const QVariantMap candidate = controller.currentCandidate();
        controller.commit();
        backend.calls.last().reply->fail(QStringLiteral("ERR_BAD_REQUEST"), QStringLiteral("保存失败"));
        QCOMPARE(controller.rows(), rows);
        QCOMPARE(controller.currentCandidate(), candidate);
        QVERIFY(controller.canCommit());
        controller.commit();
        answer(backend, {{"imported_count", 1}});
        QCOMPARE(controller.rows().size(), rows.size()); // Aggregate counts are not row identities.
        QCOMPARE(controller.currentCandidate(), candidate);
    }

    void realMessageNamesAndOwnRecordConfirmation()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("职业\t副本\t评论\n舞者\t合成副本\t合成正文"));
        QCOMPARE(backend.calls.last().type, QStringLiteral("PreviewRunImport"));
        QCOMPARE(backend.calls.last().payload.value("source_kind").toString(), QStringLiteral("PASTE"));
        QVERIFY(controller.busy());
        answer(backend, preview());
        QVERIFY(!controller.busy());
        QCOMPARE(controller.selectedCount(), 1);
        QVERIFY(!controller.canCommit());
        controller.commit();
        QCOMPARE(backend.calls.size(), 1);
        controller.setOwnRecordsConfirmed(true);
        QVERIFY(controller.canCommit());
        controller.commit();
        QCOMPARE(backend.calls.last().type, QStringLiteral("CommitRunImport"));
        QCOMPARE(backend.calls.last().payload.value("row_numbers").toArray(), QJsonArray{1});
        QVERIFY(backend.calls.last().payload.value("confirm_own_records").toBool());
        QVERIFY(!backend.calls.last().requestId.isEmpty());
        controller.cancel();
        QVERIFY(controller.committing());
        answer(backend, {{"imported_count", 1}, {"duplicate_count", 0}, {"conflict_count", 0}});
        QCOMPARE(controller.phase(), QStringLiteral("complete"));
        QVERIFY(!controller.canCommit());
    }

    void noOpEditorBlurKeepsPreviewAndConflictCannotBeSelected()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, preview());
        controller.updateCandidate(0, {{"duty_name", QStringLiteral("合成副本")}});
        controller.updateCandidate(0, {{"duty_category", QVariant()}});
        QVERIFY(controller.previewValid());
        controller.setRowSelected(2, true);
        controller.setRowSelected(1, true);
        QCOMPARE(controller.selectedCount(), 1);
        controller.setAllImportableSelected(false);
        QCOMPARE(controller.selectedCount(), 0);
        controller.setAllImportableSelected(true);
        QCOMPARE(controller.selectedCount(), 1);
    }

    void jobChoicesOnlyContainEligibleBattleJobs()
    {
        mr::ImportRecordsController controller;
        const QVariantList choices = controller.jobChoices();
        QVERIFY(choices.size() > 1);
        QVERIFY(choices.first().toMap().value("job_id").isNull());
        QSet<int> selectable;
        for (int i = 1; i < choices.size(); ++i) {
            const QVariantMap job = choices[i].toMap();
            const int id = job.value("job_id").toInt();
            QVERIFY(id > 0);
            QVERIFY(!selectable.contains(id));
            QVERIFY(!job.value("job_name").toString().isEmpty());
            QVERIFY(job.value("role_group").toString() != QStringLiteral("其他"));
            selectable.insert(id);
        }
        const QSet<int> baseClasses{1, 2, 3, 4, 5, 6, 7, 26, 29};
        const QSet<int> limitedJobs{36, 43};
        const mr::JobCatalog catalog;
        const QVariantList all = catalog.allJobs();
        QVERIFY(!all.isEmpty());
        for (const QVariant &value : all) {
            const QVariantMap job = value.toMap();
            const int id = job.value("job_id").toInt();
            const bool excluded = baseClasses.contains(id) || limitedJobs.contains(id)
                || job.value("role_group").toString() == QStringLiteral("其他");
            QCOMPARE(selectable.contains(id), !excluded);
        }
        for (int id : {19, 24, 34, 42})
            QVERIFY2(selectable.contains(id), qPrintable(QString::number(id)));
    }

    void revalidationRestoresOnlyPreviouslySelectedImportableRowNumbers()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        const QJsonArray candidates{QJsonObject{{"duty_name", "one"}}, QJsonObject{{"duty_name", "two"}},
            QJsonObject{{"duty_name", "three"}}};
        answer(backend, previewCandidates(candidates, "first", {10, 20, 30}));
        QCOMPARE(controller.selectedCount(), 3); // Initial tables keep the established default.
        controller.setAllImportableSelected(false);
        controller.setRowSelected(0, true);
        controller.setRowSelected(2, true);
        controller.setOwnRecordsConfirmed(true);
        controller.updateCandidate(0, {{"reflection_text", "edited"}});
        QCOMPARE(controller.selectedCount(), 0);
        QVERIFY(!controller.canCommit());
        controller.revalidate();
        const QJsonArray edited = sentRows(backend);
        answer(backend, previewCandidates(edited, "second", {10, 20, 30}));
        QCOMPARE(controller.selectedCount(), 2);
        QVERIFY(controller.rows().at(0).toMap().value("selected").toBool());
        QVERIFY(!controller.rows().at(1).toMap().value("selected").toBool());
        QVERIFY(controller.rows().at(2).toMap().value("selected").toBool());
        QVERIFY(controller.canCommit());
        controller.revalidate();
        QJsonObject response = previewCandidates(edited, "third", {10, 20, 30});
        for (int index : {0, 2}) {
            response = withRow(response, index, [index](QJsonObject &row) {
                row.insert("status", index == 0 ? "invalid" : "conflict");
                row.insert("can_import", false);
            });
        }
        response = withRow(response, 1, [](QJsonObject &row) { row.insert("status", "possible_duplicate"); });
        answer(backend, response);
        QCOMPARE(controller.selectedCount(), 0); // Revalidation must not newly choose row 20.
        QVERIFY(!controller.canCommit());
        controller.setRowSelected(1, true);
        controller.revalidate();
        answer(backend, response);
        QCOMPARE(controller.selectedCount(), 1); // Importable suspected duplicate remains explicitly chosen.
        controller.importText(QStringLiteral("副本\n另一个来源"));
        answer(backend, previewCandidates(candidates));
        QCOMPARE(controller.selectedCount(), 3);
        QVERIFY(!controller.ownRecordsConfirmed());
    }

    // Audit 2026-10-20 H2-1 (Desktop side): a row the Collector calls possible_duplicate - the same
    // duty on the same day, an in-batch twin - is shown for checking but never ticked for the user.
    void possibleDuplicatesAreNeverPreselected()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        const QJsonArray candidates{QJsonObject{{"duty_name", "one"}}, QJsonObject{{"duty_name", "two"}},
            QJsonObject{{"duty_name", "three"}}};
        answer(backend, withRow(previewCandidates(candidates, "suspects", {1, 2, 3}), 1,
                                [](QJsonObject &row) { row.insert("status", "possible_duplicate"); }));
        QCOMPARE(controller.selectedCount(), 2);
        QVERIFY(controller.rows().at(0).toMap().value("selected").toBool());
        QVERIFY(!controller.rows().at(1).toMap().value("selected").toBool());
        QVERIFY(controller.rows().at(2).toMap().value("selected").toBool());
        controller.setRowSelected(1, true); // Still the user's to choose.
        QCOMPARE(controller.selectedCount(), 3);
    }

    void batchUpdateFreezesSelectedIndicesAndValidatesOnce()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        const QJsonArray candidates{QJsonObject{{"duty_name", "one"}, {"job_id", 19}, {"job_name", QStringLiteral("骑士")}},
            QJsonObject{{"duty_name", "two"}, {"result", "COMPLETED"}},
            QJsonObject{{"duty_name", "three"}, {"job_id", 19}, {"job_name", QStringLiteral("骑士")}}};
        answer(backend, previewCandidates(candidates, "batch-first", {12, 24, 36}));
        controller.setRowSelected(1, false);
        const QVariantList originalRows = controller.rows();
        for (const QVariantMap &bad : {QVariantMap{{"reflection_text", "cannot bulk edit notes"}},
            QVariantMap{{"job_id", 8}}, QVariantMap{{"result", "invalid"}}, QVariantMap{{"reflection_mood", "invalid"}}}) {
            controller.batchUpdateSelected(bad);
            QCOMPARE(backend.calls.size(), 1);
            QCOMPARE(controller.rows(), originalRows);
            QVERIFY(controller.previewValid());
        }
        controller.batchUpdateSelected({{"job_id", QVariant()}, {"result", "UNKNOWN"}, {"reflection_mood", "bad"}});
        QCOMPARE(backend.calls.size(), 2);
        QVERIFY(controller.busy());
        QVERIFY(!controller.previewValid());
        const QJsonArray modified = sentRows(backend);
        QCOMPARE(modified[1], candidates[1]); // Middle unselected candidate is byte-for-byte unchanged.
        for (int index : {0, 2}) {
            const QJsonObject candidate = modified[index].toObject();
            QVERIFY(candidate.value("job_id").isNull());
            QVERIFY(candidate.value("job_name").isNull());
            QCOMPARE(candidate.value("result").toString(), QStringLiteral("UNKNOWN"));
            QCOMPARE(candidate.value("reflection_mood").toString(), QStringLiteral("bad"));
            QCOMPARE(candidate.value("duty_name"), candidates[index].toObject().value("duty_name"));
        }
        controller.batchUpdateSelected({{"result", "COMPLETED"}}); // Preview lock prevents a second batch operation.
        QCOMPARE(backend.calls.size(), 2);
        backend.calls.last().reply->fail("ERR_BAD_REQUEST", "synthetic preview failure");
        QVERIFY(!controller.canCommit());
        QCOMPARE(controller.selectedCount(), 0);
        controller.revalidate();
        answer(backend, previewCandidates(modified, "batch-restored", {12, 24, 36}));
        QCOMPARE(controller.selectedCount(), 2);
        controller.batchUpdateSelected({{"job_id", 24}, {"job_name", "ignored noncanonical name"}});
        QCOMPARE(backend.calls.size(), 4);
        const QJsonArray withJob = sentRows(backend);
        QCOMPARE(withJob[1], candidates[1]);
        for (int index : {0, 2})
            QCOMPARE(withJob[index].toObject().value("job_name").toString(), mr::JobCatalog().jobName(24));
        answer(backend, previewCandidates(withJob, "batch-job", {12, 24, 36}));
        controller.setAllImportableSelected(false);
        controller.batchUpdateSelected({{"result", "COMPLETED"}});
        QCOMPARE(backend.calls.size(), 4);
    }

    // Review 2026-12-16 M11: the shipping Collector refuses a message type it does not know with
    // ERR_BAD_REQUEST and ipc.unknown_message_type, never ERR_UNKNOWN_MESSAGE; either is an older
    // background service, which cannot import at all.
    void aCollectorWithoutImportSaysSo()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        backend.last().reply->fail(QStringLiteral("ERR_BAD_REQUEST"),
                                   QString::fromUtf8("收到本版本不支持的消息类型，请确认两端版本一致。"), {},
                                   {{QStringLiteral("key"), QStringLiteral("ipc.unknown_message_type")}});
        QVERIFY2(controller.errorText().contains(QString::fromUtf8("不支持导入")), qPrintable(controller.errorText()));
        // Any other refusal is the Collector's own sentence.
        controller.importText(QStringLiteral("副本\n合成副本"));
        backend.last().reply->fail(QStringLiteral("ERR_BAD_REQUEST"), QString::fromUtf8("表头无法识别。"));
        QCOMPARE(controller.errorText(), QString::fromUtf8("表头无法识别。"));
    }

    void derivedDutyCategoryIsOnlyADisplayProjection()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        const QJsonObject candidate{{"duty_name", QStringLiteral("合成副本")}, {"source_key", "synthetic-source"}};
        const QJsonObject run{{"duty_name", QStringLiteral("合成副本")}, {"duty_category", QStringLiteral("四人迷宫")}};
        answer(backend, singleRowPreview(candidate, run));
        QCOMPARE(controller.currentCandidate().value("duty_category").toString(), QStringLiteral("四人迷宫"));
        QVERIFY(!controller.rows().constFirst().toMap().value("candidate").toMap().contains("duty_category"));
        controller.revalidate();
        const QJsonObject sent = sentRows(backend).first().toObject();
        QCOMPARE(sent, candidate);
        QVERIFY(!sent.contains("duty_category"));
        answer(backend, singleRowPreview(sent, run));
        QCOMPARE(controller.currentCandidate().value("duty_category").toString(), QStringLiteral("四人迷宫"));
        QVERIFY(!controller.rows().constFirst().toMap().value("candidate").toMap().contains("duty_category"));
    }

    void explicitDutyCategoryEditClearsDerivedDisplay_data()
    {
        QTest::addColumn<bool>("clearCategory");
        QTest::newRow("edit-derived-category") << false;
        QTest::newRow("clear-derived-category") << true;
    }

    void explicitDutyCategoryEditClearsDerivedDisplay()
    {
        QFETCH(bool, clearCategory);
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        const QJsonObject candidate{{"duty_name", QStringLiteral("合成副本")}};
        const QJsonObject run{{"duty_category", QStringLiteral("四人迷宫")}};
        answer(backend, singleRowPreview(candidate, run));
        QCOMPARE(controller.currentCandidate().value("duty_category").toString(), QStringLiteral("四人迷宫"));
        const QVariant category = clearCategory ? QVariant() : QVariant(QStringLiteral("InvalidCategory"));
        controller.updateCandidate(0, {{"duty_category", category}});
        QVERIFY(!controller.previewValid());
        QCOMPARE(controller.selectedCount(), 0);
        const QVariantMap edited = controller.currentCandidate();
        QVERIFY(edited.contains("duty_category"));
        if (clearCategory)
            QVERIFY(edited.value("duty_category").isNull());
        else
            QCOMPARE(edited.value("duty_category").toString(), QStringLiteral("InvalidCategory"));
        QVERIFY(!controller.rows().constFirst().toMap().value("run").toMap().contains("duty_category"));
        controller.revalidate();
        const QJsonObject sent = sentRows(backend).first().toObject();
        QVERIFY(sent.contains("duty_category"));
        if (clearCategory)
            QVERIFY(sent.value("duty_category").isNull());
        else
            QCOMPARE(sent.value("duty_category").toString(), QStringLiteral("InvalidCategory"));
        answer(backend, singleRowPreview(sent));
        QCOMPARE(controller.currentCandidate().value("duty_category").toString(),
                 clearCategory ? QString() : QStringLiteral("InvalidCategory"));
    }

    void renamingDutyClearsPreviousIdentityAndCategory()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n旧合成副本"));
        const QJsonObject original{{"duty_name", QStringLiteral("旧合成副本")}, {"content_id", 100},
                                   {"territory_id", 200}, {"duty_category", QStringLiteral("四人迷宫")},
                                   {"duty_source", "catalog"}, {"source_key", "synthetic-source"},
                                   {"reflection_text", QStringLiteral("保留合成心得")}};
        answer(backend, singleRowPreview(original, original));
        controller.updateCandidate(0, {{"duty_name", QStringLiteral("新合成副本")}});
        QVERIFY(!controller.previewValid());
        QCOMPARE(controller.selectedCount(), 0);
        const QVariantMap displayRun = controller.rows().constFirst().toMap().value("run").toMap();
        for (const QString &key : {QStringLiteral("content_id"), QStringLiteral("territory_id"),
                                  QStringLiteral("duty_category"), QStringLiteral("duty_source")}) {
            QVERIFY2(!controller.currentCandidate().contains(key), qPrintable(key));
            QVERIFY2(!displayRun.contains(key), qPrintable(key));
        }
        controller.revalidate();
        const QJsonObject edited = sentRows(backend).first().toObject();
        QCOMPARE(edited.value("duty_name").toString(), QStringLiteral("新合成副本"));
        QCOMPARE(edited.value("source_key").toString(), QStringLiteral("synthetic-source"));
        QCOMPARE(edited.value("reflection_text").toString(), QStringLiteral("保留合成心得"));
        for (const QString &key : {QStringLiteral("content_id"), QStringLiteral("territory_id"),
                                  QStringLiteral("duty_category"), QStringLiteral("duty_source")})
            QVERIFY2(!edited.contains(key), qPrintable(key));
        const QJsonObject resolved{{"duty_name", QStringLiteral("新合成副本")}, {"content_id", 300},
                                   {"territory_id", 400}, {"duty_category", QStringLiteral("讨伐歼灭战")},
                                   {"duty_source", "catalog"}};
        answer(backend, singleRowPreview(edited, resolved, QStringLiteral("new-duty-preview")));
        QVERIFY(controller.previewValid());
        QCOMPARE(controller.currentCandidate().value("duty_category").toString(), QStringLiteral("讨伐歼灭战"));
        QVERIFY(!controller.rows().constFirst().toMap().value("candidate").toMap().contains("duty_category"));
        controller.revalidate();
        QVERIFY(!sentRows(backend).first().toObject().contains("duty_category"));
        answer(backend, singleRowPreview(edited, resolved));

        // An explicit replacement supplied in the same edit is new evidence,
        // so clearing the previous identity must not discard these values.
        controller.updateCandidate(0, {{"duty_name", QStringLiteral("另一个合成副本")}, {"content_id", 500},
                                       {"territory_id", 600}, {"duty_category", QStringLiteral("大型任务")},
                                       {"duty_source", "manual"}});
        QVERIFY(!controller.previewValid());
        controller.revalidate();
        const QJsonObject replacement = sentRows(backend).first().toObject();
        QCOMPARE(replacement.value("content_id").toInt(), 500);
        QCOMPARE(replacement.value("territory_id").toInt(), 600);
        QCOMPARE(replacement.value("duty_category").toString(), QStringLiteral("大型任务"));
        QCOMPARE(replacement.value("duty_source").toString(), QStringLiteral("manual"));
    }

    void backendJobProjectionDoesNotOverwriteExplicitUnknown()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        const QJsonObject warrior{{"duty_name", QStringLiteral("合成副本")}, {"job_name", QStringLiteral("战士")}};
        const QJsonObject normalized{{"job_id", 21}, {"job_name", QStringLiteral("战士")}};
        answer(backend, singleRowPreview(warrior, normalized));
        QCOMPARE(controller.currentCandidate().value("job_id").toInt(), 21);
        QVERIFY(!controller.rows().constFirst().toMap().value("candidate").toMap().contains("job_id"));
        controller.updateCandidate(0, {{"job_id", QVariant()}, {"job_name", QVariant()}});
        QVERIFY(controller.currentCandidate().contains("job_id"));
        QVERIFY(controller.currentCandidate().value("job_id").isNull());
        controller.revalidate();
        const auto raw = sentRows(backend).first().toObject();
        QVERIFY(raw.contains("job_id") && raw.value("job_id").isNull());
        answer(backend, singleRowPreview(raw, normalized));
        QVERIFY(controller.currentCandidate().value("job_id").isNull());
    }

    void cancelledPreviewCannotRestoreCommitEligibility()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        auto reply = backend.calls.last().reply;
        controller.cancel();
        QVERIFY(!controller.busy());
        reply->succeed(preview());
        QVERIFY(!controller.previewValid());
        QVERIFY(controller.rows().isEmpty());
    }

    void timedOutCommitRetriesSameRequestId()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, preview());
        controller.setOwnRecordsConfirmed(true);
        controller.commit();
        const QString id = backend.calls.last().requestId;
        const QJsonObject request = backend.calls.last().payload;
        backend.calls.last().reply->failTransport(QStringLiteral("ERR_INTERNAL"), QStringLiteral("尚未确认"));
        QVERIFY(controller.pendingCommitConfirmation());
        controller.updateCandidate(0, {{"duty_name", QStringLiteral("不得改变未知结果的批次")}});
        controller.setAllImportableSelected(false);
        controller.cancel();
        controller.reset();
        QVERIFY(controller.pendingCommitConfirmation());
        QVERIFY(controller.previewValid());
        QCOMPARE(controller.selectedCount(), 1);
        QCOMPARE(controller.currentCandidate().value("duty_name").toString(), QStringLiteral("合成副本"));
        QVERIFY(controller.canCommit());
        controller.commit();
        QCOMPARE(backend.calls.last().requestId, id);
        QCOMPARE(backend.calls.last().payload, request);
    }

    // A 重试确认保存 is no answer to the first commit when it never left (the pipe was down,
    // audit 2026-11-26 I3-1) or when the Collector says it is still writing that very commit
    // (ERR_DB_BUSY for the same request id, I5-1): the batch stays frozen, and the next retry
    // sends the same request again, whose answer completes the import.
    void aRetryThatAnswersNothingKeepsTheBatchFrozen()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, preview());
        controller.setOwnRecordsConfirmed(true);
        controller.commit();
        const QString id = backend.calls.last().requestId;
        const QJsonObject request = backend.calls.last().payload;
        backend.calls.last().reply->failTransport(QStringLiteral("ERR_INTERNAL"), QStringLiteral("尚未确认"));
        QVERIFY(controller.pendingCommitConfirmation());

        controller.commit();
        QCOMPARE(backend.calls.last().requestId, id);
        backend.calls.last().reply->failUnsent(QStringLiteral("ERR_PIPE_CLOSED"), QStringLiteral("未连接"));
        QVERIFY(controller.pendingCommitConfirmation());
        QVERIFY(!controller.committing());

        controller.commit();
        QCOMPARE(backend.calls.last().requestId, id);
        QCOMPARE(backend.calls.last().payload, request);
        backend.calls.last().reply->fail(QStringLiteral("ERR_DB_BUSY"),
                                         QStringLiteral("记录导入正在进行，请稍后用相同的请求编号重试。"), {},
                                         QJsonObject{{QStringLiteral("key"), QStringLiteral("import.busy")}});
        QVERIFY(controller.pendingCommitConfirmation());
        QVERIFY(!controller.committing());
        QVERIFY(controller.errorText().contains(QStringLiteral("上一次保存仍在进行")));
        controller.updateCandidate(0, {{"duty_name", QStringLiteral("不得改变仍在保存的批次")}});
        QCOMPARE(controller.currentCandidate().value("duty_name").toString(), QStringLiteral("合成副本"));

        // A locked database is busy too, but nothing is still running: the attempt was
        // rolled back. The batch stays frozen; the sentence does not claim a save in
        // progress (re-review RD-3).
        controller.commit();
        QCOMPARE(backend.calls.last().requestId, id);
        QCOMPARE(backend.calls.last().payload, request);
        backend.calls.last().reply->fail(QStringLiteral("ERR_DB_BUSY"),
                                         QStringLiteral("数据库正忙，请稍后用相同的请求编号重试。"), {},
                                         QJsonObject{{QStringLiteral("key"), QStringLiteral("database.busy_retry")}});
        QVERIFY(controller.pendingCommitConfirmation());
        QVERIFY(!controller.committing());
        QVERIFY2(!controller.errorText().contains(QStringLiteral("仍在进行")), qPrintable(controller.errorText()));
        QVERIFY(!controller.errorText().isEmpty());

        controller.commit();
        QCOMPARE(backend.calls.last().requestId, id);
        QCOMPARE(backend.calls.last().payload, request);
    }

    // Audit 2026-10-20 I3-3: only an unanswered request (lost pipe, local timeout) leaves the
    // outcome open. A refusal the Collector actually sent - the preview it no longer holds after
    // a restart, its own internal error - is final, so the batch must become editable and the
    // dialog closable again; otherwise every retry repeats the same refusal forever.
    void refusedCommitRetryReleasesTheBatch()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, preview());
        controller.setOwnRecordsConfirmed(true);
        controller.commit();
        const QString id = backend.calls.last().requestId;
        backend.calls.last().reply->failTransport(QStringLiteral("ERR_INTERNAL"), QStringLiteral("后台服务暂时没有响应"));
        QVERIFY(controller.pendingCommitConfirmation());
        controller.commit(); // 重试确认保存, answered by a restarted Collector without the preview.
        QCOMPARE(backend.calls.last().requestId, id);
        const QString expired = QStringLiteral("导入预览已失效，尚未保存。请点「重新校验」后再导入。");
        backend.calls.last().reply->fail(QStringLiteral("ERR_BAD_REQUEST"), expired);
        QVERIFY(!controller.pendingCommitConfirmation());
        QVERIFY(!controller.committing());
        QCOMPARE(controller.errorText(), expired);
        QCOMPARE(controller.rows().size(), 3);
        const qsizetype beforeRevalidate = backend.calls.size();
        controller.revalidate();
        QCOMPARE(backend.calls.size(), beforeRevalidate + 1);
        QCOMPARE(backend.calls.last().type, QStringLiteral("PreviewRunImport"));
        QCOMPARE(sentRows(backend).size(), 3);
        answer(backend, preview(QStringLiteral("fresh-preview")));
        controller.reset(); // The dialog's close path works again.
        QVERIFY(controller.rows().isEmpty());

        // A Collector's own error reply is an answer as well; only a transport failure is pending.
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, preview());
        controller.setOwnRecordsConfirmed(true);
        controller.commit();
        backend.calls.last().reply->fail(QStringLiteral("ERR_INTERNAL"), QStringLiteral("采集服务内部错误"));
        QVERIFY(!controller.pendingCommitConfirmation());
        QVERIFY(controller.canCommit()); // A plain retry still carries the same request id.
        controller.commit();
        backend.calls.last().reply->failUnsent(QStringLiteral("ERR_INTERNAL"), QStringLiteral("后台服务尚未连接。"));
        QVERIFY(!controller.pendingCommitConfirmation());
    }

    void destroyedControllerAndSynchronousReply()
    {
        ImportBackend backend;
        auto *controller = new mr::ImportRecordsController;
        controller->setBackend(&backend);
        controller->importText(QStringLiteral("副本\n合成副本"));
        auto reply = backend.calls.last().reply;
        delete controller;
        reply->succeed(preview());
        backend.immediateAnswer = preview();
        mr::ImportRecordsController sync;
        sync.setBackend(&backend);
        sync.importText(QStringLiteral("副本\n合成副本"));
        QVERIFY(sync.previewValid());
        QVERIFY(!sync.busy());
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ImportRecordsController)
{
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication application(argc, argv);
    ImportRecordsControllerTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ImportRecordsControllerTests.moc"
