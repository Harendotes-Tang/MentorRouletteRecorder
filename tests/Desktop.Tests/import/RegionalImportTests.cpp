#include "DesktopTestRunner.h"
#include "RecordingBackend.h"
#include "DutyCatalog.h"
#include "GameNames.h"
#include "ImportRecordsController.h"

#include <QApplication>
#include <QJsonArray>
#include <QSignalSpy>
#include <QTest>

namespace {
using RegionalImportBackend = mrtest::RecordingBackend;

QJsonObject previewRow(int number, const QString &region, int content = 5)
{
    const QJsonObject candidate{{"region", region}, {"content_id", content}, {"territory_id", 1331},
        {"duty_name", QStringLiteral("合成旧名称")}, {"duty_category", QStringLiteral("四人迷宫")}};
    const QJsonObject run{{"region", region}, {"content_id", content}, {"result", "COMPLETED"},
        {"contributes_to_goal", true}, {"mentor_roulette_id", 9}};
    return {{"row_number", number}, {"status", "new"}, {"can_import", true},
        {"candidate", candidate}, {"run", run}, {"errors", QJsonArray{}}, {"warnings", QJsonArray{}}};
}

void answerPreview(const RegionalImportBackend &backend, const QJsonArray &rows)
{
    backend.last().reply->succeed({{"preview_id", "regional-preview"}, {"rows", rows},
        {"summary", QJsonObject{{"total", rows.size()}, {"new", rows.size()}}}});
}

/// Pastes a one-duty table and answers its preview with \a rows; true once the preview is valid.
bool readPreview(mr::ImportRecordsController &controller, const RegionalImportBackend &backend, const QJsonArray &rows)
{
    controller.importText(QStringLiteral("副本\n合成副本"));
    answerPreview(backend, rows);
    return QTest::qWaitFor([&controller] { return controller.previewValid(); });
}

class RegionalImportTests final : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void embeddedRealCataloguesExcludeSyntheticSamples()
    {
        const auto *catalogue = mr::DutyCatalog::shared();
        QVERIFY(catalogue->allDuties(QStringLiteral("CN")).size() > 800);
        QVERIFY(!catalogue->lookup(5, QStringLiteral("CN")).isEmpty());
        QVERIFY(catalogue->lookup(900001, QStringLiteral("CN")).isEmpty());
        QVERIFY(!catalogue->dataVersion().isEmpty());
        QCOMPARE(catalogue->allDuties(QStringLiteral("TC")).size(), 800);
    }

    void tcRefreshUsesNativeNamesAndPreservesRetiredTrials()
    {
        const auto *catalogue = mr::DutyCatalog::shared();
        const QString tc = QStringLiteral("TC");
        const QString name = QStringLiteral("永恆黑暗殲滅戰");
        QCOMPARE(catalogue->findByName(name, tc).value("content_id").toInt(), 1061);
        QCOMPARE(catalogue->lookup(1061, tc).value("territory_id").toInt(), 1295);
        QCOMPARE(mr::GameNames::shared()->dutyIn(QStringLiteral("zh-TW"), 1061, {}), name);
        QVERIFY(catalogue->isExtremeTrial(1062, tc));
        QCOMPARE(catalogue->lookup(1058, tc).value("party_size").toInt(), 24);
        QCOMPARE(catalogue->lookup(1042, tc).value("duty_name").toString(), QStringLiteral("幻 青龍征魂戰"));
        QCOMPARE(catalogue->lookup(1029, tc).value("duty_name").toString(), QStringLiteral("幻 朱雀征魂戰"));
        QVERIFY(catalogue->findByName(QStringLiteral("濱海戰場"), tc).isEmpty());
    }
    void tcTerritoryAndNameUseTheirOwnCatalogue()
    {
        const auto *catalogue = mr::DutyCatalog::shared();
        const QList<QPair<int, int>> territories{{5, 172}, {13, 171}, {36, 434}, {235, 616}};
        for (const auto &[content, territory] : territories) {
            const QVariantMap duty = catalogue->lookup(content, QStringLiteral("TC"));
            QVERIFY(!duty.isEmpty());
            QCOMPARE(duty.value("territory_id").toInt(), territory);
            QCOMPARE(duty.value("region").toString(), QStringLiteral("TC"));
            const QVariantMap enriched = catalogue->enrich({{"region", "TC"}, {"content_id", content}});
            QCOMPARE(enriched.value("duty_name"), duty.value("duty_name"));
            QVERIFY(!catalogue->findByName(duty.value("duty_name").toString(), QStringLiteral("TC")).isEmpty());
            QVERIFY(catalogue->lookup(content, QStringLiteral("CN")).value("territory_id").toInt() != territory);
        }
    }

    void tcAbsenceAndAmbiguityNeverAcquireCnIdentity()
    {
        const auto *catalogue = mr::DutyCatalog::shared();
        QVERIFY(catalogue->lookup(1011, QStringLiteral("TC")).isEmpty());
        QVERIFY(!catalogue->lookup(1011, QStringLiteral("CN")).isEmpty());
        const QString name = catalogue->lookup(69, QStringLiteral("TC")).value("duty_name").toString();
        QVERIFY(!name.isEmpty());
        QCOMPARE(catalogue->lookup(944, QStringLiteral("TC")).value("duty_name").toString(), name);
        // The shared name resolves to the row the TC data prefers, as on CN (audit 2026-11-03
        // H2-6), and to a TC row, never to the CN identity.
        const QVariantMap byName = catalogue->findByName(name, QStringLiteral("TC"));
        QCOMPARE(byName.value("content_id").toInt(), 944);
        QCOMPARE(byName.value("region").toString(), QStringLiteral("TC"));
        const QVariantMap raw{{"region", "TC"}, {"content_id", 1011}};
        QCOMPARE(catalogue->enrich(raw), raw);
        QVERIFY(catalogue->allDuties(QStringLiteral("INVALID")).isEmpty());
        QVERIFY(!catalogue->lookup(1029, QStringLiteral("TC")).isEmpty());
        QCOMPARE(catalogue->lookup(63, QStringLiteral("TC")).value("difficulty").toString(), QStringLiteral("极"));
        QVERIFY(catalogue->isExtremeTrial(63, QStringLiteral("TC")));
        QVERIFY(!catalogue->isExtremeTrial(1029, QStringLiteral("TC")));
    }

    // The game writes "The Gilded Araya", GLOBAL 69's exact name; "the Gilded Araya" is 944, the
    // audited preference. Either spelling resolves to 944, as in the Collector's
    // DutyCatalog.FindByName (audit 2026-12-06, H2-3); every other GLOBAL name keeps its own row.
    void globalNamesThatDifferOnlyInCaseTakeThePreferredDuty()
    {
        const auto *catalogue = mr::DutyCatalog::shared();
        const QString global = QStringLiteral("GLOBAL");
        QCOMPARE(catalogue->lookup(69, global).value("duty_name").toString(), QStringLiteral("The Gilded Araya"));
        QVERIFY(catalogue->lookup(944, global).value("preferred_for_name_matching").toBool());
        for (const QString &typed : {QStringLiteral("The Gilded Araya"), QStringLiteral("the Gilded Araya")})
            QCOMPARE(catalogue->findByName(typed, global).value("content_id").toInt(), 944);
        int checked = 0;
        const QVariantList allDuties = catalogue->allDuties(global);
        for (const QVariant &value : allDuties) {
            const QVariantMap duty = value.toMap();
            const int id = duty.value("content_id").toInt();
            if (id == 69 || duty.value("name_ambiguous").toBool())
                continue;
            QCOMPARE(catalogue->findByName(duty.value("duty_name").toString(), global).value("content_id").toInt(), id);
            ++checked;
        }
        QVERIFY(checked > 600);
    }

    void regionalNamesRemainDisplayOnly()
    {
        const auto *catalogue = mr::DutyCatalog::shared();
        const QString tc = catalogue->lookup(5, QStringLiteral("TC")).value("duty_name").toString();
        const QString cn = catalogue->lookup(5, QStringLiteral("CN")).value("duty_name").toString();
        QVERIFY(!tc.isEmpty());
        QCOMPARE(mr::GameNames::shared()->dutyIn(QStringLiteral("zh-CN"), 5, tc), cn);
        QCOMPARE(catalogue->lookup(5, QStringLiteral("TC")).value("duty_name").toString(), tc);
        QCOMPARE(catalogue->lookup(5, QStringLiteral("TC")).value("territory_id").toInt(), 172);
    }

    void selectedRegionsCapTheirOwnBaseline()
    {
        RegionalImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.setBaselineCount(100);
        controller.setBaselineLoaded(true);
        controller.setAchievements({QVariantMap{{"region", "CN"}, {"baseline_completed_count", 100}},
            QVariantMap{{"region", "TC"}, {"baseline_completed_count", 1}},
            QVariantMap{{"region", "UNKNOWN"}, {"baseline_completed_count", 0}}});
        QVERIFY2(readPreview(controller, backend,
                             {previewRow(1, "CN"), previewRow(2, "TC"), previewRow(3, "TC"), previewRow(4, "UNKNOWN")}),
                 "the preview never became valid");
        QCOMPARE(controller.contributingSelectedCount(), 4);
        QCOMPARE(controller.baselineDeductionPreview(), 2);
        QVERIFY(controller.baselineChoiceOffered());
        const QVariantList previews = controller.baselinePreviews();
        QCOMPARE(previews.size(), 3);
        for (const QVariant &value : previews) {
            const auto row = value.toMap();
            if (row.value("region").toString() == QLatin1String("TC")) {
                QCOMPARE(row.value("contributing_count").toInt(), 2);
                QCOMPARE(row.value("deducted_count").toInt(), 1);
                QCOMPARE(row.value("remaining_baseline").toInt(), 0);
            }
            if (row.value("region").toString() == QLatin1String("UNKNOWN"))
                QCOMPARE(row.value("deducted_count").toInt(), 0);
        }
        controller.setRowSelected(0, false);
        QCOMPARE(controller.baselineDeductionPreview(), 1);
    }

    void reconnectWithOnlyCnSnapshotCannotCommitTcRows()
    {
        RegionalImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.setBaselineLoaded(true);
        controller.setAchievements({QVariantMap{{"region", "TC"}, {"baseline_completed_count", 7}}});
        QVERIFY2(readPreview(controller, backend, {previewRow(1, "TC")}), "the preview never became valid");
        controller.setOwnRecordsConfirmed(true);
        QVERIFY(controller.canCommit());

        // The owning app invalidates per-connection knowledge at reconnect.
        controller.setBaselineLoaded(false);
        controller.setAchievements({});
        QVERIFY(controller.waitingForBaseline());
        QVERIFY(!controller.canCommit());
        controller.setAchievements({QVariantMap{{"region", "CN"}, {"baseline_completed_count", 100}}});
        controller.setBaselineLoaded(true);
        controller.setBaselineCount(100);
        QVERIFY(controller.waitingForBaseline());
        QCOMPARE(controller.baselineDeductionPreview(), -1);
        QVERIFY(!controller.baselineChoiceOffered());
        const QVariantMap missing = controller.baselinePreviews().constFirst().toMap();
        QVERIFY(!missing.value("baseline_known").toBool());
        QVERIFY(!missing.value("baseline_count").isValid());
        QVERIFY(!missing.value("deducted_count").isValid());
        const auto before = backend.calls.size();
        controller.commit();
        QCOMPARE(backend.calls.size(), before);
        QVERIFY(!controller.canCommit());

        controller.setAchievements({QVariantMap{{"region", "CN"}, {"baseline_completed_count", 100}},
            QVariantMap{{"region", "TC"}, {"baseline_completed_count", 7}}});
        QVERIFY(!controller.waitingForBaseline());
        QCOMPARE(controller.baselineDeductionPreview(), 1);
        QVERIFY(controller.canCommit());
        controller.commit();
        QCOMPARE(backend.calls.size(), before + 1);
        QVERIFY(backend.last().payload.value("deduct_from_baseline").toBool());
    }

    void legacyScalarOnlyAuthorizesCnAndExplicitZeroSnapshotIsKnown()
    {
        for (const QString &region : {QStringLiteral("CN"), QStringLiteral("TC"),
                                     QStringLiteral("GLOBAL"), QStringLiteral("UNKNOWN")}) {
            RegionalImportBackend backend;
            mr::ImportRecordsController controller;
            controller.setBackend(&backend);
            controller.setBaselineCount(100);
            controller.setBaselineLoaded(true);
            QVERIFY2(readPreview(controller, backend, {previewRow(1, region)}), "the preview never became valid");
            controller.setOwnRecordsConfirmed(true);
            QCOMPARE(controller.waitingForBaseline(), region != QLatin1String("CN"));
            QCOMPARE(controller.canCommit(), region == QLatin1String("CN"));
            if (region != QLatin1String("CN")) {
                const auto before = backend.calls.size();
                controller.commit();
                QCOMPARE(backend.calls.size(), before);
                controller.setAchievements({QVariantMap{{"region", region}, {"baseline_completed_count", 0}}});
                QVERIFY(!controller.waitingForBaseline());
                QCOMPARE(controller.baselineDeductionPreview(), 0);
                QVERIFY(controller.canCommit());
            }
        }
    }

    void changingRegionDropsThePreviousIdentityAndChangesChoices()
    {
        RegionalImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        QVERIFY2(readPreview(controller, backend, {previewRow(1, "CN")}), "the preview never became valid");
        controller.updateCandidate(0, {{"region", "TC"}});
        const QVariantMap candidate = controller.currentCandidate();
        QCOMPARE(candidate.value("region").toString(), QStringLiteral("TC"));
        QVERIFY(!candidate.contains("content_id"));
        QVERIFY(!candidate.contains("territory_id"));
        QVERIFY(!candidate.contains("duty_category"));
        QVERIFY(!controller.previewValid());
        QVERIFY(!controller.dutyChoices().isEmpty());
        const QVariantList dutyChoices = controller.dutyChoices();
        for (const QVariant &choice : dutyChoices)
            QCOMPARE(choice.toMap().value("region").toString(), QStringLiteral("TC"));
    }

    void batchRegionChangesEverySelectedCandidateOnly()
    {
        RegionalImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        QVERIFY2(readPreview(controller, backend, {previewRow(1, "CN"), previewRow(2, "GLOBAL")}),
                 "the preview never became valid");
        controller.setRowSelected(1, false);
        controller.batchUpdateSelected({{"region", "TC"}});
        const QJsonArray rows = backend.last().payload.value("rows").toArray();
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows[0].toObject().value("region").toString(), QStringLiteral("TC"));
        QVERIFY(!rows[0].toObject().contains("territory_id"));
        QCOMPARE(rows[1].toObject().value("region").toString(), QStringLiteral("GLOBAL"));
        QCOMPARE(rows[1].toObject().value("territory_id").toInt(), 1331);
    }

    // Audit 2026-12-02 I3-1: a commit that gave way to live capture was rolled back whole, and the
    // Collector says so only after it found no saved receipt and no commit still running. A first
    // commit and a confirming retry alike release the batch, with the import's own sentence and
    // without the 「尚未确认」 status line beside it.
    void aCommitThatGaveWayToRecordingReleasesTheBatch()
    {
        const QString sentence = QStringLiteral("软件正在记录游戏内容，这次导入没有保存，任何记录都没有改动。请稍后再点确认保存。");
        const QJsonObject yielded{{QStringLiteral("key"), QStringLiteral("import.commit.yielded_to_recording")}};
        for (const bool afterLostAnswer : {false, true}) {
            RegionalImportBackend backend;
            mr::ImportRecordsController controller;
            controller.setBackend(&backend);
            controller.setBaselineCount(100);
            controller.setBaselineLoaded(true);
            QVERIFY2(readPreview(controller, backend, {previewRow(1, "CN")}), "the preview never became valid");
            controller.setOwnRecordsConfirmed(true);
            controller.commit();
            const QString id = backend.last().requestId;
            const QJsonObject request = backend.last().payload;
            if (afterLostAnswer) {
                backend.last().reply->failTransport(QStringLiteral("ERR_INTERNAL"), QStringLiteral("尚未确认"));
                QVERIFY(controller.pendingCommitConfirmation());
                controller.commit();
                QCOMPARE(backend.last().requestId, id);
            }
            backend.last().reply->fail(QStringLiteral("ERR_DB_BUSY"), sentence, {}, yielded);
            QVERIFY2(!controller.pendingCommitConfirmation(), afterLostAnswer ? "retry" : "first commit");
            QVERIFY(!controller.committing());
            QVERIFY2(controller.errorText().contains(QStringLiteral("这次导入没有保存")), qPrintable(controller.errorText()));
            QVERIFY(!controller.statusText().contains(QStringLiteral("尚未确认")));
            QVERIFY(!controller.errorText().contains(QStringLiteral("批量操作")));
            // Nothing was saved: the same batch can be confirmed again, and the rows can be edited.
            QVERIFY(controller.canCommit());
            controller.commit();
            QCOMPARE(backend.last().payload, request);
        }
    }

    // Audit 2026-11-03 I3-3 / L2-5: the result line names each region as the preview did
    // (国服 / 繁中服 / 未知区服), never by its wire code.
    void completedImportNamesRegionsAsThePreviewDid()
    {
        RegionalImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.setBaselineLoaded(true);
        controller.setAchievements({QVariantMap{{"region", "CN"}, {"baseline_completed_count", 100}},
            QVariantMap{{"region", "TC"}, {"baseline_completed_count", 1}},
            QVariantMap{{"region", "UNKNOWN"}, {"baseline_completed_count", 3}}});
        QVERIFY2(readPreview(controller, backend, {previewRow(1, "CN"), previewRow(2, "TC"), previewRow(3, "UNKNOWN")}),
                 "the preview never became valid");
        QStringList shown;
        const QVariantList baselinePreviews = controller.baselinePreviews();
        for (const QVariant &value : baselinePreviews)
            shown.append(value.toMap().value("label").toString());
        QCOMPARE(shown, (QStringList{QStringLiteral("国服"), QStringLiteral("繁中服"), QStringLiteral("未知区服")}));
        controller.setOwnRecordsConfirmed(true);
        controller.setDeductFromBaseline(true);
        controller.commit();
        backend.last().reply->succeed({{"imported_count", 3}, {"duplicate_count", 0}, {"conflict_count", 0},
            {"baseline_deducted_count", 3},
            {"baseline_adjustments", QJsonArray{
                QJsonObject{{"region", "CN"}, {"baseline_deducted_count", 1}, {"baseline_completed_count", 99}},
                QJsonObject{{"region", "TC"}, {"baseline_deducted_count", 1}, {"baseline_completed_count", 0}},
                QJsonObject{{"region", "UNKNOWN"}, {"baseline_deducted_count", 1}, {"baseline_completed_count", 2}}}}});
        QCOMPARE(controller.phase(), QStringLiteral("complete"));
        const QString status = controller.statusText();
        QVERIFY2(status.contains(QStringLiteral("国服：扣除 1 次，起始次数改为 99")), qPrintable(status));
        QVERIFY2(status.contains(QStringLiteral("繁中服：扣除 1 次，起始次数改为 0")), qPrintable(status));
        QVERIFY2(status.contains(QStringLiteral("未知区服：扣除 1 次，起始次数改为 2")), qPrintable(status));
        for (const QString &code : {QStringLiteral("CN"), QStringLiteral("TC"), QStringLiteral("UNKNOWN")})
            QVERIFY2(!status.contains(code), qPrintable(status));
    }

    void sourceErrorsSurviveRegionAndTimeZoneWhileFieldErrorsCanBeFixed()
    {
        RegionalImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.setDefaultRegion(QStringLiteral("CN"));
        controller.importText(QStringLiteral("副本,结果\n缺列\n正常,通关"));
        const auto invalid = [](int number, const QString &key) {
            auto row = previewRow(number, number == 2 ? "TC" : "UNKNOWN");
            row.insert("status", "invalid");
            row.insert("can_import", false);
            row.insert("run", QJsonValue::Null);
            row.insert("errors", QJsonArray{key});
            row.insert("error_refs", QJsonArray{QJsonObject{{"key", key}}});
            return row;
        };
        const auto broken = invalid(2, QStringLiteral("import.table.width_mismatch"));
        answerPreview(backend, {broken, invalid(3, "import.cell.formula"), invalid(4, "import.table.duplicate_mapping"),
                                invalid(5, "import.row.result_invalid"), previewRow(6, "UNKNOWN")});
        QCOMPARE(backend.calls.size(), 2);
        const auto sent = backend.last().payload.value("rows").toArray();
        for (int i = 0; i < 3; ++i)
            QCOMPARE(sent.at(i).toObject(), QJsonObject{});
        QCOMPARE(sent.at(4).toObject().value("region").toString(), QStringLiteral("CN"));
        // Even a backend that misclassifies the placeholders cannot make those rows selectable.
        const QJsonArray checkedRows{previewRow(1, "CN"), previewRow(2, "CN"), previewRow(3, "CN"),
                                     previewRow(4, "CN"), previewRow(5, "CN")};
        answerPreview(backend, {checkedRows.at(0), checkedRows.at(1), checkedRows.at(2),
                                invalid(4, "import.row.result_invalid"), checkedRows.at(4)});
        QCOMPARE(controller.selectedCount(), 1);
        QCOMPARE(controller.rows().at(0).toMap().value("errors").toList(), broken.value("errors").toArray().toVariantList());
        QCOMPARE(controller.rows().at(0).toMap().value("source_row_number").toInt(), 2);
        QCOMPARE(controller.rows().at(0).toMap().value("row_number").toInt(), 1);
        controller.updateCandidate(0, {{"result", "COMPLETED"}});
        QVERIFY(controller.previewValid());
        controller.updateCandidate(3, {{"result", "UNKNOWN"}});
        QVERIFY(!controller.previewValid());
        controller.setTimeZone(QStringLiteral("+09:00"));
        controller.revalidate();
        const auto retry = backend.last().payload.value("rows").toArray();
        QCOMPARE(retry.at(0).toObject(), QJsonObject{});
        QCOMPARE(retry.at(3).toObject().value("result").toString(), QStringLiteral("UNKNOWN"));
        answerPreview(backend, checkedRows);
        controller.setAllImportableSelected(true);
        QCOMPARE(controller.selectedCount(), 2);
        QCOMPARE(controller.summary().value("invalid").toInt(), 3);
        QCOMPARE(controller.rows().at(0).toMap().value("source_row_number").toInt(), 2);
        controller.setColumnMapping({{"副本名称", "note"}});
        controller.revalidate();
        QVERIFY(!backend.last().payload.contains("rows"));
        answerPreview(backend, {previewRow(2, "CN")});
        QCOMPARE(controller.selectedCount(), 1);
    }

    void sparseSourceNumbersSurviveRecheckWhileCommitUsesLatestNumbers()
    {
        RegionalImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.setBaselineLoaded(true);
        controller.setDefaultRegion(QStringLiteral("CN"));
        controller.importText(QStringLiteral("副本\n合成副本"));
        answerPreview(backend, {previewRow(20, "UNKNOWN"), previewRow(38, "UNKNOWN")});
        QCOMPARE(backend.calls.size(), 2);
        answerPreview(backend, {previewRow(1, "CN"), previewRow(2, "CN")});
        controller.setRowSelected(0, false);
        controller.revalidate();
        answerPreview(backend, {previewRow(1, "CN"), previewRow(2, "CN")});
        QCOMPARE(controller.rows().at(0).toMap().value("source_row_number").toInt(), 20);
        QCOMPARE(controller.rows().at(1).toMap().value("source_row_number").toInt(), 38);
        controller.setOwnRecordsConfirmed(true);
        QVERIFY(controller.canCommit());
        controller.commit();
        QCOMPARE(backend.last().payload.value("row_numbers").toArray(), QJsonArray{2});
    }

    void suspectedDuplicateNeedsSelectionAfterTimeEdit()
    {
        RegionalImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        QVERIFY(readPreview(controller, backend, {previewRow(2, "CN")}));
        QCOMPARE(controller.selectedCount(), 1);
        controller.updateCandidate(0, {{"entered_at_utc", "2026-09-01T08:00:00.000Z"}});
        controller.revalidate();
        auto suspect = previewRow(1, "CN");
        suspect.insert("status", "possible_duplicate");
        suspect.insert("matching_run_id", "01b68b43-fccb-4576-95e0-8619a7405acb");
        answerPreview(backend, {suspect});
        QCOMPARE(controller.selectedCount(), 0);
        controller.setRowSelected(0, true);
        controller.revalidate();
        answerPreview(backend, {suspect});
        QCOMPARE(controller.selectedCount(), 1);
        controller.updateCandidate(0, {{"entered_at_utc", "2026-09-01T09:00:00.000Z"}});
        controller.revalidate();
        suspect.insert("matching_run_id", "83632eef-47e7-4c6a-97ad-61cea590c98c");
        answerPreview(backend, {suspect});
        QCOMPARE(controller.selectedCount(), 0);
    }

    void batchTwinSelectionFollowsTheSameCardAcrossGeneratedRunIds()
    {
        RegionalImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        const auto twins = [](const QString &first, const QString &second, const QString &match) {
            auto a = previewRow(1, "CN");
            auto b = previewRow(2, "CN");
            auto suspect = previewRow(3, "CN");
            a.insert("run", QJsonObject{{"run_id", first}});
            b.insert("run", QJsonObject{{"run_id", second}});
            suspect.insert("status", "possible_duplicate");
            suspect.insert("matching_run_id", match);
            return QJsonArray{a, b, suspect};
        };
        QVERIFY(readPreview(controller, backend, twins("a1", "b1", "a1")));
        controller.setAllImportableSelected(false);
        controller.setRowSelected(2, true);
        controller.revalidate();
        answerPreview(backend, twins("a2", "b2", "a2"));
        QCOMPARE(controller.selectedCount(), 1);
        controller.revalidate();
        answerPreview(backend, twins("a3", "b3", "b3"));
        QCOMPARE(controller.selectedCount(), 0);
    }

    void regionBatchNotifiesOncePerPhase()
    {
        RegionalImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.setDefaultRegion(QStringLiteral("CN"));
        controller.importText(QStringLiteral("副本\n合成副本"));
        QJsonArray rows;
        for (int i = 1; i <= 1200; ++i)
            rows.append(previewRow(i, i == 1 ? "TC" : "UNKNOWN"));
        QSignalSpy changed(&controller, &mr::ImportRecordsController::changed);
        QSignalSpy choices(&controller, &mr::ImportRecordsController::choicesChanged);
        answerPreview(backend, rows);
        QCOMPARE(backend.calls.size(), 2);
        QCOMPARE(changed.count(), 2); // First preview accepted, then one recheck started.
        QCOMPARE(choices.count(), 1);
        const auto sent = backend.last().payload.value("rows").toArray();
        QCOMPARE(sent.size(), rows.size());
        QCOMPARE(sent.first().toObject().value("region").toString(), QStringLiteral("TC"));
        QCOMPARE(sent.last().toObject().value("region").toString(), QStringLiteral("CN"));
        answerPreview(backend, rows);
        changed.clear();
        choices.clear();
        controller.batchUpdateSelected({{"region", "GLOBAL"}});
        QCOMPARE(backend.calls.size(), 3);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(choices.count(), 1);
        QCOMPARE(backend.last().payload.value("rows").toArray().last().toObject().value("region").toString(), QStringLiteral("GLOBAL"));
    }

    // Audit 2026-11-03 H1-1 (decision): a row whose source names no region - no 区服 column, a blank
    // cell (read back as 未知区服) - takes the region the dialog was given, the dashboard's else 国服.
    // It is set on the previewed candidate the way the batch region pick sets it, so the identity the
    // first reading gave the row (source_key) is kept and an earlier import of it is still found; the
    // source itself is read unchanged. A stated region, and a record of this software, are kept.
    void regionlessRowsTakeTheDefaultRegionAsTheBatchPickSetsIt()
    {
        RegionalImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.setDefaultRegion(QStringLiteral("TC"));
        QCOMPARE(controller.defaultRegion(), QStringLiteral("TC"));
        controller.importText(QStringLiteral("副本\n合成副本"));
        QCOMPARE(backend.calls.size(), 1);
        QVERIFY(!backend.last().payload.contains("rows")); // The first reading is the source as it is.
        const auto readRow = [](int number, const QJsonValue &region, const QString &runId = {}) {
            QJsonObject row = previewRow(number, "UNKNOWN");
            QJsonObject candidate = row.value("candidate").toObject();
            candidate.remove("region");
            if (!region.isUndefined())
                candidate.insert("region", region);
            candidate.insert("source_key", QStringLiteral("source-key-%1").arg(number));
            if (!runId.isEmpty())
                candidate.insert("run_id", runId);
            row.insert("candidate", candidate);
            return row;
        };
        answerPreview(backend, {readRow(1, QJsonValue::Undefined), readRow(2, QLatin1String("")),
                                readRow(3, QStringLiteral("UNKNOWN")),
                                readRow(4, QStringLiteral("UNKNOWN"), QStringLiteral("6f1d2c3b-4a5e-4f60-8b7c-9d0e1f2a3b4c")),
                                previewRow(5, "GLOBAL")});
        QCOMPARE(backend.calls.size(), 2); // Read again at once, as after a batch pick.
        QVERIFY(controller.busy());
        const QJsonArray sent = backend.last().payload.value("rows").toArray();
        QCOMPARE(sent.size(), 5);
        for (int i = 0; i < 3; ++i) {
            QCOMPARE(sent[i].toObject().value("region").toString(), QStringLiteral("TC"));
            QCOMPARE(sent[i].toObject().value("source_key").toString(), QStringLiteral("source-key-%1").arg(i + 1));
            // Only the region changes (re-review RV3-1): what the source stated about the duty stays.
            QCOMPARE(sent[i].toObject().value("content_id").toInt(), 5);
            QCOMPARE(sent[i].toObject().value("territory_id").toInt(), 1331);
            QCOMPARE(sent[i].toObject().value("duty_category").toString(), QStringLiteral("四人迷宫"));
        }
        QCOMPARE(sent[3].toObject().value("region").toString(), QStringLiteral("UNKNOWN"));
        QCOMPARE(sent[4].toObject().value("region").toString(), QStringLiteral("GLOBAL"));
        QJsonObject possible = previewRow(2, "TC");
        possible.insert("status", "possible_duplicate");
        answerPreview(backend, {previewRow(1, "TC"), possible, previewRow(3, "TC"), previewRow(4, "UNKNOWN"),
                                previewRow(5, "GLOBAL")});
        QTRY_VERIFY(controller.previewValid());
        QCOMPARE(backend.calls.size(), 2); // Once.
        QCOMPARE(controller.currentCandidate().value("region").toString(), QStringLiteral("TC"));
        // The second reading decides what is preselected, as a first preview: a possible duplicate never is.
        QVERIFY(controller.rows().at(0).toMap().value("selected").toBool());
        QVERIFY(!controller.rows().at(1).toMap().value("selected").toBool());
        QVERIFY(controller.rows().at(4).toMap().value("selected").toBool());

        // A column mapping change reads the source again from scratch: its rows are new ones and
        // take the default region like the first reading (audit 2026-11-10 I3-1).
        controller.setColumnMapping({{QStringLiteral("duty_name"), QStringLiteral("副本")}});
        controller.revalidate();
        const auto reread = backend.calls.size();
        QVERIFY(!backend.last().payload.contains("rows"));
        answerPreview(backend, {readRow(1, QJsonValue::Undefined)});
        QCOMPARE(backend.calls.size(), reread + 1);
        QCOMPARE(backend.last().payload.value("rows").toArray()[0].toObject().value("region").toString(), QStringLiteral("TC"));

        // Only a named region is a default; without one the rows stay as the Collector read them.
        for (const QString &none : {QString(), QStringLiteral("UNKNOWN"), QStringLiteral("all")}) {
            RegionalImportBackend plain;
            mr::ImportRecordsController unset;
            unset.setBackend(&plain);
            unset.setDefaultRegion(none);
            QCOMPARE(unset.defaultRegion(), QString());
            QVERIFY2(readPreview(unset, plain, {readRow(1, QJsonValue::Undefined)}), "the preview never became valid");
            QCOMPARE(plain.calls.size(), 1);
        }
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(RegionalImport)
{
    QApplication application(argc, argv);
    RegionalImportTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "RegionalImportTests.moc"
