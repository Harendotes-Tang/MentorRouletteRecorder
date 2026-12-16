// The import's baseline question (起始次数): when the controller asks it, its default answer by
// source kind, what travels with the commit, and the dialog's side - a batch that waits until the
// baseline is read, and typing that survives the 已包含 / 未包含 chips. Split from
// ImportRecordsControllerTests.cpp.

#include "DesktopTestRunner.h"
#include "ImportControllerTestSupport.h"
#include "ImportDialogSceneFixture.h"
#include "ImportThemeState.h"
#include "TestFonts.h"
#include "ImportRecordsController.h"

#include <QApplication>
#include <QFile>
#include <QJsonArray>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>

namespace {

using mrtest::ImportThemeState;

class ImportBaselineDeductionTests : public QObject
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

    // The baseline question: offered only when a baseline is stored and selected rows would add
    // to the progress; defaults by source kind; travels with the commit only when answered yes.
    void baselineDeductionFollowsSourceKindSelectionAndAnswer()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.setBaselineCount(1500);
        controller.setBaselineLoaded(true);
        controller.importText(QStringLiteral("副本\n合成副本"));
        const QJsonObject response = withRow(preview(), 0, [](QJsonObject &row) {
            row.insert("incomplete", true); // Time gaps are informational, including in the baseline question.
            QJsonObject run = contributingRun();
            run.insert("soft_deleted", false);
            row.insert("run", run);
        });
        answer(backend, response);
        QCOMPARE(controller.contributingSelectedCount(), 1);
        QVERIFY(controller.baselineChoiceOffered());
        QVERIFY(controller.deductFromBaseline());
        QCOMPARE(controller.baselineDeductionPreview(), 1);
        controller.setRowSelected(0, false);
        QCOMPARE(controller.contributingSelectedCount(), 0);
        QVERIFY(!controller.baselineChoiceOffered());
        controller.setRowSelected(0, true);
        controller.setOwnRecordsConfirmed(true);
        controller.commit();
        QCOMPARE(backend.calls.last().type, QStringLiteral("CommitRunImport"));
        QVERIFY(backend.calls.last().payload.value("deduct_from_baseline").toBool());
        controller.setDeductFromBaseline(false); // locked while the commit is unanswered
        QVERIFY(controller.deductFromBaseline());
        answer(backend, {{"imported_count", 1}, {"duplicate_count", 0}, {"conflict_count", 0},
                        {"baseline_deducted_count", 1}, {"baseline_completed_count", 1499}});
        QCOMPARE(controller.phase(), QStringLiteral("complete"));
        QVERIFY2(controller.statusText().contains(QStringLiteral("1500 改为 1499")), qPrintable(controller.statusText()));

        // Answered no: nothing travels, and the answer survives a revalidation of the same batch.
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, response);
        QVERIFY(controller.deductFromBaseline());
        controller.setDeductFromBaseline(false);
        controller.updateCandidate(0, {{"duty_name", QStringLiteral("改名副本")}});
        controller.revalidate();
        answer(backend, response);
        QVERIFY(!controller.deductFromBaseline());
        controller.setOwnRecordsConfirmed(true);
        controller.commit();
        QVERIFY(!backend.calls.last().payload.contains("deduct_from_baseline"));
        answer(backend, {{"imported_count", 1}, {"duplicate_count", 0}, {"conflict_count", 0},
                        {"baseline_deducted_count", 0}, {"baseline_completed_count", 1500}});
        QVERIFY(!controller.statusText().contains(QStringLiteral("起始次数")));

        // No stored baseline: the question is not asked and the default answer does not travel.
        controller.setBaselineCount(0);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, response);
        QVERIFY(!controller.baselineChoiceOffered());
        controller.setOwnRecordsConfirmed(true);
        controller.commit();
        QVERIFY(!backend.calls.last().payload.contains("deduct_from_baseline"));
        answer(backend, {{"imported_count", 1}, {"duplicate_count", 0}, {"conflict_count", 0}});

        // Excluded or unconfirmed rows never count towards the question.
        controller.setBaselineCount(10);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, withRow(response, 0, [](QJsonObject &row) {
            QJsonObject run = row.value("run").toObject();
            run.insert("contributes_to_goal", false);
            row.insert("run", run);
        }));
        QCOMPARE(controller.contributingSelectedCount(), 0);
        QVERIFY(!controller.baselineChoiceOffered());
    }

    // Audit 2026-10-20 H2-8: only this software's own JSON export (every row carries the
    // recorded run_id and source) holds post-installation runs; the JSON template a player fills
    // with older history is counted in the baseline like a spreadsheet.
    // Audit 2026-10-20 L2-9: until the stored baseline has been read, 0 is only a default. A batch
    // that adds to the progress waits for it instead of silently skipping the 已包含 question.
    void contributingBatchWaitsUntilTheBaselineIsRead()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        QVERIFY(!controller.baselineLoaded());
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, preview()); // No row adds to the progress.
        controller.setOwnRecordsConfirmed(true);
        QVERIFY(!controller.waitingForBaseline());
        QVERIFY(controller.canCommit());
        controller.importText(QStringLiteral("副本\n合成副本"));
        const QJsonObject response = withRow(preview(), 0, [](QJsonObject &row) { row.insert("run", contributingRun()); });
        answer(backend, response);
        controller.setOwnRecordsConfirmed(true);
        QCOMPARE(controller.contributingSelectedCount(), 1);
        QVERIFY(!controller.baselineChoiceOffered()); // The unread 0 cannot ask the question...
        QVERIFY(controller.waitingForBaseline());
        QVERIFY(!controller.canCommit());             // ...so nothing is saved without it.
        const qsizetype before = backend.calls.size();
        controller.commit();
        QCOMPARE(backend.calls.size(), before);
        {
            ImportThemeState theme;
            ImportDialogScene scene(controller, theme);
            QVERIFY2(scene.open(1240, 800, "ImportBaselineProbe.qml"), qPrintable(scene.qml.errors));
            auto *window = scene.window();
            QVERIFY(window && QTest::qWaitForWindowExposed(window));
            auto *hint = scene.find("importSelectionHint");
            auto *commit = scene.find("importCommit");
            QVERIFY(hint && commit);
            QTRY_VERIFY(hint->property("text").toString().contains(QStringLiteral("起始次数尚未读取")));
            QVERIFY(!commit->isEnabled());
            controller.setBaselineCount(1500);
            controller.setBaselineLoaded(true);
            QTRY_VERIFY(commit->isEnabled());
            QVERIFY(!hint->property("text").toString().contains(QStringLiteral("起始次数")));
        }
        QVERIFY(!controller.waitingForBaseline());
        QVERIFY(controller.baselineChoiceOffered());
        controller.commit();
        QVERIFY(backend.calls.last().payload.value("deduct_from_baseline").toBool());
        answer(backend, {{"imported_count", 1}});
        controller.setBaselineLoaded(false); // A dropped connection forgets the stored figure again.
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, response);
        controller.setOwnRecordsConfirmed(true);
        QVERIFY(!controller.canCommit());

        // 重试确认保存 resends what was already asked, so it never waits for the baseline.
        controller.setBaselineLoaded(true);
        controller.commit();
        const QString id = backend.calls.last().requestId;
        const QJsonObject asked = backend.calls.last().payload;
        backend.calls.last().reply->failTransport(QStringLiteral("ERR_INTERNAL"), QStringLiteral("后台服务暂时没有响应"));
        QVERIFY(controller.pendingCommitConfirmation());
        controller.setBaselineLoaded(false);
        QVERIFY(controller.canCommit());
        controller.commit();
        QCOMPARE(backend.calls.last().requestId, id);
        QCOMPARE(backend.calls.last().payload, asked);
    }

    // Audit 2026-11-03 L2-1: what the user is typing survives every re-read of the candidate -
    // the 已包含 / 未包含 chips, which take no focus, and a dashboard update in the background -
    // and reaches the candidate when the field is left.
    void typedTextSurvivesTheBaselineChipsAndBackgroundUpdates()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.setBaselineCount(1500);
        controller.setBaselineLoaded(true);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, withRow(preview(), 0, [](QJsonObject &row) { row.insert("run", contributingRun()); }));
        QVERIFY(controller.baselineChoiceOffered());
        QCOMPARE(controller.currentRow(), 0);

        ImportThemeState theme;
        ImportDialogScene scene(controller, theme);
        QVERIFY2(scene.open(1240, 800, "ImportTypingProbe.qml"), qPrintable(scene.qml.errors));
        auto *window = scene.window();
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        auto *dialog = scene.find<QObject>("importRecordsDialog");
        auto *reflection = scene.find("importReflectionText");
        auto *keep = scene.find("importBaselineKeep");
        auto *recorded = scene.find("importSourceRecordedAt");
        QVERIFY(dialog && reflection && keep && recorded);
        QTRY_VERIFY(keep->isVisible());

        reflection->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(reflection->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        typeAscii(window, "Corrected while reading");
        QTRY_COMPARE(reflection->property("text").toString(), QStringLiteral("Corrected while reading"));
        // A duty ends in the background: the dashboard hands the dialog new figures.
        controller.setAchievements({QVariantMap{{"region", "CN"}, {"baseline_completed_count", 1500}}});
        QCOMPARE(reflection->property("text").toString(), QStringLiteral("Corrected while reading"));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(keep));
        QTRY_COMPARE(controller.rows().at(0).toMap().value("candidate").toMap().value("reflection_text").toString(),
                     QStringLiteral("Corrected while reading"));
        QCOMPARE(reflection->property("text").toString(), QStringLiteral("Corrected while reading"));
        QVERIFY(!controller.deductFromBaseline());

        recorded->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(recorded->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        typeAscii(window, "2026-10-09 20:15:00");
        controller.setAchievements({QVariantMap{{"region", "CN"}, {"baseline_completed_count", 1499}}});
        QCOMPARE(recorded->property("text").toString(), QStringLiteral("2026-10-09 20:15:00"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "flushEditors"));
        QTRY_COMPARE(controller.rows().at(0).toMap().value("candidate").toMap().value("source_recorded_at").toString(),
                     QStringLiteral("2026-10-09 20:15:00"));
        QCOMPARE(recorded->property("text").toString(), QStringLiteral("2026-10-09 20:15:00"));
        // Switching rows still shows the other row's own values.
        QVERIFY(QMetaObject::invokeMethod(dialog, "selectRow", Q_ARG(QVariant, QVariant(1))));
        QTRY_COMPARE(reflection->property("text").toString(), QStringLiteral("合成正文"));
        QCOMPARE(recorded->property("text").toString(), QStringLiteral("2026-10-08 18:00:00"));
    }

    void backupAndNativeJsonDefaultToKeepingTheBaseline()
    {
        for (const QString &variant : {QStringLiteral("BACKUP"), QStringLiteral("JSON"), QStringLiteral("NATIVE_JSON"),
                                       QStringLiteral("PARTLY_NATIVE_JSON"), QStringLiteral("XLSX"), QStringLiteral("XLS")}) {
            const QString kind = variant.endsWith(QLatin1String("JSON")) ? QStringLiteral("JSON") : variant;
            ImportBackend backend;
            mr::ImportRecordsController controller;
            controller.setBackend(&backend);
            controller.setBaselineCount(1500);
            controller.setBaselineLoaded(true);
            QTemporaryDir dir;
            const QString extension = [&kind] {
                if (kind == QLatin1String("BACKUP")) return QStringLiteral("db");
                if (kind == QLatin1String("JSON")) return QStringLiteral("json");
                if (kind == QLatin1String("XLS")) return QStringLiteral("xls");
                return QStringLiteral("xlsx");
            }();
            const QString path = dir.filePath(QStringLiteral("history.") + extension);
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("x");
            file.close();
            controller.importFiles({path});
            QCOMPARE(backend.calls.last().type, QStringLiteral("PreviewRunImport"));
            QCOMPARE(backend.calls.last().payload.value("source_kind").toString(), kind);
            QJsonObject response = withRow(preview(), 0, [](QJsonObject &row) {
                row.insert("incomplete", false);
                row.insert("run", contributingRun());
            });
            QJsonArray rows = response.value("rows").toArray();
            if (variant != QLatin1String("JSON")) {
                for (int i = 0; i < rows.size(); ++i) {
                    if (variant == QLatin1String("PARTLY_NATIVE_JSON") && i == 2)
                        continue; // One templated row makes the file a filled template, not an export.
                    QJsonObject row = rows[i].toObject();
                    QJsonObject candidate = row.value("candidate").toObject();
                    candidate.insert("run_id", QStringLiteral("9f1d3f2a-6b47-4a01-9a52-8c0d7f1e4b3%1").arg(i));
                    candidate.insert("source", QStringLiteral("AUTO"));
                    row.insert("candidate", candidate);
                    rows[i] = row;
                }
            } else { // The Collector echoes a missing identity as null.
                for (auto && i : rows) {
                    QJsonObject row = i.toObject();
                    QJsonObject candidate = row.value("candidate").toObject();
                    candidate.insert("run_id", QJsonValue::Null);
                    row.insert("candidate", candidate);
                    i = row;
                }
            }
            response.insert("rows", rows);
            answer(backend, response);
            QVERIFY2(controller.baselineChoiceOffered(), qPrintable(variant));
            const bool keepsBaseline = variant == QLatin1String("BACKUP") || variant == QLatin1String("NATIVE_JSON");
            QVERIFY2(controller.deductFromBaseline() == !keepsBaseline, qPrintable(variant));
        }
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ImportBaselineDeduction)
{
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication application(argc, argv);
    ImportBaselineDeductionTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ImportBaselineDeductionTests.moc"
