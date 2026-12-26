// What an import records about its source and where that source may come from: the source name,
// stored in Chinese whatever the interface language, the source kind kept through revalidation,
// the source time zone, and files outside this computer's own disks refused before they are read.
// Split from ImportRecordsControllerTests.cpp.

#include "DesktopTestRunner.h"
#include "ImportControllerTestSupport.h"
#include "DisplayTimeZone.h"
#include "FileTestSupport.h"
#include "ImportRecordsController.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QQuickStyle>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QTranslator>

namespace {

/// The interface in another language: only the two source-name patterns are translated.
class SourceNameTranslator final : public QTranslator
{
public:
    bool isEmpty() const override { return false; }
    QString translate(const char *context, const char *sourceText, const char *, int) const override
    {
        if (qstrcmp(context, "mr::ImportRecordsController") != 0)
            return {};
        const QString source = QString::fromUtf8(sourceText);
        if (source == QStringLiteral("粘贴的表格"))
            return QStringLiteral("Pasted table");
        if (source == QStringLiteral("%1 等 %2 张截图"))
            return QStringLiteral("%1 and %2 screenshots");
        return {};
    }
};

class ImportSourceTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // Audit 2026-10-20 H2-2: the source name is stored provenance and part of the duplicate
    // fingerprint, so it never follows the interface language; only the label on screen does.
    // The first file's own "%2" stays as it is (one QString::arg call, Qt 6.12 adoption).
    void sourceNamesTravelInChineseWhateverTheInterfaceLanguage()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        SourceNameTranslator english;
        QVERIFY(QCoreApplication::installTranslator(&english));
        const auto removeTranslator = qScopeGuard([&english] { QCoreApplication::removeTranslator(&english); });
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        QCOMPARE(backend.calls.last().payload.value("source_name").toString(), QStringLiteral("粘贴的表格"));
        QCOMPARE(controller.sourceLabel(), QStringLiteral("Pasted table"));
        answer(backend, preview());
        controller.updateCandidate(0, {{"reflection_text", QStringLiteral("修改后再校验")}});
        controller.revalidate();
        QCOMPARE(backend.calls.last().payload.value("source_name").toString(), QStringLiteral("粘贴的表格"));
        answer(backend, preview(QStringLiteral("edited-paste")));

        const QString first = bench.screenshot(QStringLiteral("first%2.png"));
        const QString second = bench.screenshot(QStringLiteral("second.png"));
        const QString third = bench.screenshot(QStringLiteral("third.png"));
        QVERIFY(!first.isEmpty() && !second.isEmpty() && !third.isEmpty());
        bench.attach(controller);
        controller.importFiles({first, second});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.last().payload.value("source_kind").toString(), QStringLiteral("SCREENSHOT"), 10000);
        QCOMPARE(backend.calls.last().payload.value("source_name").toString(), QStringLiteral("first%2.png 等 2 张截图"));
        echo(backend, "two-images");
        QCOMPARE(controller.sourceLabel(), QStringLiteral("first%2.png and 2 screenshots"));
        const qsizetype beforeAppend = backend.calls.size();
        controller.importFiles({third});
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), beforeAppend + 1, 10000);
        QCOMPARE(backend.calls.last().payload.value("source_name").toString(), QStringLiteral("first%2.png 等 3 张截图"));
        echo(backend, "three-images");
        QCOMPARE(controller.sourceLabel(), QStringLiteral("first%2.png and 3 screenshots"));
        controller.setRowSelected(0, true);
        confirmGuessedJob(controller, 0);
        controller.setOwnRecordsConfirmed(true);
        controller.commit();
        answer(backend, {{"imported_count", 1}, {"rows", QJsonArray{QJsonObject{{"row_number", 1}, {"status", "imported"}}}}});
        controller.revalidate();
        QCOMPARE(backend.calls.last().payload.value("source_name").toString(), QStringLiteral("second.png 等 2 张截图"));
    }

    void editedRowsMustBeRevalidatedWithOriginalSourceKind()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, withRow(preview(), 0, [](QJsonObject &row) {
            QJsonObject original = row.value("candidate").toObject();
            original.insert("source_recorded_at_utc", "2026-10-08T10:00:00Z");
            original.insert("import_metadata", QJsonObject{{"source_recorded_at", "2026-10-08 18:00:00"},
                                                          {"source_recorded_at_utc", "2026-10-08T10:00:00Z"}, {"source_kind", "PASTE"}});
            row.insert("candidate", original);
        }));
        controller.setOwnRecordsConfirmed(true);
        controller.updateCandidate(0, {{"duty_name", QStringLiteral("修改后副本")}, {"source_recorded_at", "2026-10-08 19:00:00"}});
        QVERIFY(!controller.previewValid());
        QVERIFY(!controller.canCommit());
        controller.revalidate();
        const QJsonObject request = backend.calls.last().payload;
        QCOMPARE(request.value("source_kind").toString(), QStringLiteral("PASTE"));
        QVERIFY(!request.contains("text"));
        QVERIFY(request.contains("rows"));
        const QJsonObject row = request.value("rows").toArray().first().toObject();
        QCOMPARE(row.value("duty_name").toString(), QStringLiteral("修改后副本"));
        QVERIFY(!row.contains("matched_at_utc"));
        QCOMPARE(row.value("source_recorded_at").toString(), QStringLiteral("2026-10-08 19:00:00"));
        QVERIFY(!row.contains("source_recorded_at_utc"));
        const QJsonObject metadata = row.value("import_metadata").toObject();
        QVERIFY(!metadata.contains("source_recorded_at"));
        QVERIFY(!metadata.contains("source_recorded_at_utc"));
        QCOMPARE(metadata.value("source_kind").toString(), QStringLiteral("PASTE"));
    }

    void leavingABlankSourceTimeKeepsStandaloneUtcButClearingATimeRemovesIt()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        const QString utc = QStringLiteral("2026-10-08T10:00:00Z");
        const QString raw = QStringLiteral("2026-10-08 18:00:00");
        const QJsonObject metadata{{"source_recorded_at", raw}, {"source_recorded_at_utc", utc}};
        const QJsonArray candidates{
            QJsonObject{{"source_recorded_at", ""}, {"source_recorded_at_utc", utc}},
            QJsonObject{{"source_recorded_at", "   "}, {"source_recorded_at_utc", utc}},
            QJsonObject{{"source_recorded_at", raw}, {"source_recorded_at_utc", utc}},
            QJsonObject{{"import_metadata", metadata}, {"source_recorded_at_utc", utc}}};
        answer(backend, previewCandidates(candidates));
        // ImportRecordsDialog sends null when the source-time field loses focus empty.
        const QVariantMap clearTime{{"source_recorded_at", QVariant()}};
        controller.updateCandidate(0, clearTime);
        controller.updateCandidate(1, clearTime);
        QVERIFY(controller.previewValid());
        for (int index : {2, 3}) {
            controller.setCurrentRow(index);
            QCOMPARE(controller.currentCandidate().value("source_recorded_at").toString(), raw);
            controller.updateCandidate(index, clearTime);
        }
        QVERIFY(!controller.previewValid());
        controller.revalidate();
        const auto sent = sentRows(backend);
        QCOMPARE(sent.size(), 4);
        for (int index : {0, 1})
            QCOMPARE(sent.at(index), candidates.at(index));
        for (int index : {2, 3}) {
            const auto row = sent.at(index).toObject();
            QVERIFY(row.value("source_recorded_at").isNull());
            QVERIFY(!row.contains("source_recorded_at_utc"));
            const auto nested = row.value("import_metadata").toObject();
            QVERIFY(!nested.contains("source_recorded_at"));
            QVERIFY(!nested.contains("source_recorded_at_utc"));
        }
    }

    // 显示时区: a chosen zone becomes the default source zone (its offset now); a zone
    // the player picked in the dialog is never moved, and nothing else is sent.
    void sourceZoneDefaultsToTheDisplayTimeZone()
    {
        const auto restore = qScopeGuard([] { mr::DisplayTimeZone::set(QString()); });
        QCOMPARE(mr::ImportRecordsController::defaultTimeZone(), QStringLiteral("+08:00"));
        mr::ImportRecordsController controller;
        QCOMPARE(controller.timeZone(), QStringLiteral("+08:00"));
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        QCOMPARE(mr::ImportRecordsController::defaultTimeZone(), QStringLiteral("+09:00"));
        QCOMPARE(controller.timeZone(), QStringLiteral("+09:00"));
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Kolkata"));
        QCOMPARE(controller.timeZone(), QStringLiteral("+05:30"));
        controller.setTimeZone(QStringLiteral("+00:00"));
        mr::DisplayTimeZone::set(QString());
        QCOMPARE(controller.timeZone(), QStringLiteral("+00:00"));
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        const mr::ImportRecordsController fresh;
        QCOMPARE(fresh.timeZone(), QStringLiteral("+09:00"));
    }

    void aZoneChangeDuringABatchStillReachesTheNextBatch()
    {
        const auto restore = qScopeGuard([] { mr::DisplayTimeZone::set(QString()); });
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\n合成副本"));
        answer(backend, previewCandidates(QJsonArray{QJsonObject{{"duty_name", "one"}}}, "first", {10}));
        QCOMPARE(controller.timeZone(), QStringLiteral("+08:00"));
        // The rows on screen were read in +08:00 and keep it.
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        QCOMPARE(controller.timeZone(), QStringLiteral("+08:00"));
        // The next batch takes the 显示时区's default, and later changes still move it
        // (audit 2026-11-26, I3-2).
        controller.reset();
        QCOMPARE(controller.timeZone(), QStringLiteral("+09:00"));
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Kolkata"));
        QCOMPARE(controller.timeZone(), QStringLiteral("+05:30"));
        // A zone the player picked stays for the next batch too.
        controller.setTimeZone(QStringLiteral("+00:00"));
        controller.reset();
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        QCOMPARE(controller.timeZone(), QStringLiteral("+00:00"));
    }

    // Audit 2026-11-03 I3-4: an import source must sit on this computer's own disks - the
    // Collector's rule for every other source, with its sentence. A screenshot on a network
    // drive, or reached through a link that leads onto one, is refused before it is read.
    void sourcesOutsideTheLocalDisksAreRefusedBeforeTheyAreRead()
    {
        ScreenshotImportBench bench;
        QVERIFY(bench.ready());
        const QString share = QDir::cleanPath(bench.path(QStringLiteral("share")));
        const QString local = QDir::cleanPath(bench.path(QStringLiteral("local")));
        QVERIFY(QDir().mkpath(share) && QDir().mkpath(local));
        const QString shared = share + QStringLiteral("/shared.png");
        const QString kept = local + QStringLiteral("/kept.png");
        QVERIFY(syntheticImportImage().save(shared));
        QVERIFY(syntheticImportImage().save(kept));
        createFile(share + QStringLiteral("/records.csv"), "副本\n合成副本\n");
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        bench.attach(controller);
        // This folder stands for a network drive: no test machine can be relied on to have one.
        QStringList asked;
        controller.setNetworkPathCheckForTesting([&](const QString &path) {
            asked.append(path);
            return path.compare(share, Qt::CaseInsensitive) == 0
                || path.startsWith(share + QLatin1Char('/'), Qt::CaseInsensitive);
        });
        const QString refusal = QStringLiteral("只能导入本机磁盘上的文件，不支持网络共享或设备路径。请先把文件复制到本机文件夹再导入。");
        for (const QString &source : {shared, share + QStringLiteral("/records.csv")}) {
            controller.importFiles({source});
            QVERIFY(!controller.busy());
            QCOMPARE(controller.errorText(), refusal);
            QCOMPARE(controller.sourceImageCount(), 0);
            QVERIFY(backend.calls.isEmpty());
        }
        QVERIFY(!asked.isEmpty());

        // A junction in an ordinary folder that leads onto the "network drive".
        const QString link = local + QStringLiteral("/link");
        if (mrtest::makeJunction(link, share) && QFileInfo::exists(link + QStringLiteral("/shared.png"))) {
            controller.importFiles({link + QStringLiteral("/shared.png")});
            QVERIFY(!controller.busy());
            QCOMPARE(controller.errorText(), refusal);
            QVERIFY(backend.calls.isEmpty());
        } else {
            qWarning("mklink /J is unavailable here; the junction case was not exercised");
        }

        controller.importFiles({kept}); // The local screenshot beside it is read as before.
        QTRY_COMPARE_WITH_TIMEOUT(backend.calls.size(), 1, 10000);
        QCOMPARE(backend.calls.last().payload.value("source_name").toString(), QStringLiteral("kept.png"));
    }

    void explicitTimeZoneEditInvalidatesOnlyLocalSourceUtc()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString source = directory.filePath(QStringLiteral("native.json"));
        createFile(source, "[]");
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importFiles({source});
        const QString local = QStringLiteral("2026-10-08 18:00:00");
        const QString utc = QStringLiteral("2026-10-08T10:00:00Z");
        const QString offset = QStringLiteral("2026-10-08T18:00:00+08:00");
        QJsonArray rows;
        for (int i = 0; i < 5; ++i) {
            QJsonObject metadata{{"source_kind", "JSON"}, {"source_name", "native-origin"},
                                 {"source_recorded_at_utc", utc}};
            QJsonObject candidate{{"duty_name", QStringLiteral("合成副本")}, {"source_key", QString::number(i)},
                                  {"source_recorded_at_utc", utc}};
            if (i != 4) {
                QString raw = local;
                if (i == 2) raw = QStringLiteral("2026-10-08");
                else if (i == 3) raw = offset;
                metadata.insert("source_recorded_at", raw);
                if (i != 1) candidate.insert("source_recorded_at", raw); // Nested-only native provenance.
            }
            if (i == 2) { // A date has no synthesized midnight or gameplay time.
                candidate.insert("source_recorded_at_utc", QJsonValue::Null);
                metadata.insert("source_recorded_at_utc", QJsonValue::Null);
            }
            candidate.insert("import_metadata", metadata);
            rows.append(QJsonObject{{"row_number", i + 1}, {"status", "new"}, {"can_import", true},
                                    {"incomplete", true}, {"candidate", candidate},
                                    {"run", QJsonObject{{"pending_review", true}, {"matched_at_utc", QJsonValue::Null}}},
                                    {"errors", QJsonArray{}}, {"warnings", QJsonArray{}}});
        }
        const QJsonObject response{{"preview_id", "time-zone-preview"}, {"rows", rows},
                                   {"summary", QJsonObject{{"total", 5}, {"incomplete", 5}}}};
        answer(backend, response);
        controller.revalidate(); // Merely reviewing a native export retains its known UTC.
        const QJsonArray unchanged = sentRows(backend);
        QCOMPARE(unchanged[0].toObject().value("source_recorded_at_utc").toString(), utc);
        QCOMPARE(unchanged[0].toObject().value("import_metadata").toObject().value("source_recorded_at_utc").toString(), utc);
        answer(backend, response);
        controller.setTimeZone(QStringLiteral("+09:00"));
        QVERIFY(!controller.previewValid());
        QCOMPARE(controller.selectedCount(), 0);
        QVERIFY(!controller.currentCandidate().contains("source_recorded_at_utc"));
        controller.revalidate();
        const QJsonObject request = backend.calls.last().payload;
        QCOMPARE(request.value("source_kind").toString(), QStringLiteral("JSON"));
        QCOMPARE(request.value("time_zone").toString(), QStringLiteral("+09:00"));
        const QJsonArray edited = request.value("rows").toArray();
        QCOMPARE(edited.size(), 5);
        for (int i = 0; i < 3; ++i) {
            const QJsonObject candidate = edited[i].toObject();
            const QJsonObject metadata = candidate.value("import_metadata").toObject();
            QVERIFY(!candidate.contains("source_recorded_at_utc"));
            QVERIFY(!metadata.contains("source_recorded_at_utc"));
            QCOMPARE(metadata.value("source_recorded_at").toString(), i == 2 ? QStringLiteral("2026-10-08") : local);
            QCOMPARE(metadata.value("source_name").toString(), QStringLiteral("native-origin"));
            QCOMPARE(candidate.value("source_key").toString(), QString::number(i));
            QVERIFY(!candidate.contains("matched_at_utc"));
        }
        QCOMPARE(edited[0].toObject().value("source_recorded_at").toString(), local);
        QCOMPARE(edited[2].toObject().value("source_recorded_at").toString(), QStringLiteral("2026-10-08"));
        QVERIFY(controller.rows().at(2).toMap().value("incomplete").toBool());
        QVERIFY(controller.rows().at(2).toMap().value("run").toMap().value("pending_review").toBool());
        for (int i : {3, 4}) {
            const QJsonObject candidate = edited[i].toObject();
            QCOMPARE(candidate.value("source_recorded_at_utc").toString(), utc);
            QCOMPARE(candidate.value("import_metadata").toObject().value("source_recorded_at_utc").toString(), utc);
        }
        QCOMPARE(edited[3].toObject().value("source_recorded_at").toString(), offset);
        QVERIFY(!edited[4].toObject().contains("source_recorded_at"));
    }

    // Audit 2026-10-20 H2-4 (Desktop side): the Collector keeps a source's local game times as
    // written in the candidate, so a later zone change can re-read them. The Desktop must send
    // that text back untouched with the new zone - never a "Z" time computed for the old one.
    void timeZoneChangeResendsTheRawGameTimes()
    {
        ImportBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\t进本时间\t结束时间\n合成副本\t2026-10-10 20:00\t2026-10-10 20:30"));
        QCOMPARE(backend.calls.last().payload.value("time_zone").toString(), QStringLiteral("+08:00"));
        const QJsonObject candidate{{"duty_name", QStringLiteral("合成副本")}, {"entered_at_utc", "2026-10-10 20:00"},
                                    {"ended_at_utc", "2026-10-10 20:30"}};
        const QJsonObject run{{"entered_at_utc", "2026-10-10T12:00:00.000Z"}, {"ended_at_utc", "2026-10-10T12:30:00.000Z"}};
        answer(backend, singleRowPreview(candidate, run));
        controller.setTimeZone(QStringLiteral("+09:00"));
        QVERIFY(!controller.previewValid());
        controller.revalidate();
        const QJsonObject request = backend.calls.last().payload;
        QCOMPARE(request.value("time_zone").toString(), QStringLiteral("+09:00"));
        const QJsonObject sent = request.value("rows").toArray().first().toObject();
        QCOMPARE(sent.value("entered_at_utc").toString(), QStringLiteral("2026-10-10 20:00"));
        QCOMPARE(sent.value("ended_at_utc").toString(), QStringLiteral("2026-10-10 20:30"));
        QVERIFY(!sent.contains("matched_at_utc"));
    }

    void localPathAndFormatBoundary()
    {
        QCOMPARE(mr::ImportRecordsController::sourceKindForPath("C:/records.XLSX"), QStringLiteral("XLSX"));
        QCOMPARE(mr::ImportRecordsController::sourceKindForPath("C:/records.XLS"), QStringLiteral("XLS"));
        QCOMPARE(mr::ImportRecordsController::sourceKindForPath("C:/mentor.sqlite3"), QStringLiteral("BACKUP"));
        QVERIFY(mr::ImportRecordsController::localPath(QUrl("https://example.invalid/a.png")).isEmpty());
        QVERIFY(mr::ImportRecordsController::localPath("relative.csv").isEmpty());
        QVERIFY(mr::ImportRecordsController::localPath("\\\\host\\share\\image.png").isEmpty());
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ImportSource)
{
    if (const int engine = runAsOcrEngine(argc, argv); engine >= 0)
        return engine;
    mrtest::passOcrStubEnvironment();
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication application(argc, argv);
    ImportSourceTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ImportSourceTests.moc"
