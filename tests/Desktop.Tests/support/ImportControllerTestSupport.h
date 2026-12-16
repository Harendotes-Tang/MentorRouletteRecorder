// What the import controller's suites share: preview answers over a recording backend, synthetic
// screenshots read by this executable as the OCR engine (ScreenshotImportBench), and that engine's
// stand-in for the entries of the suites that start it. Everything is in an anonymous namespace:
// each suite gets its own copy inside its test executable.
#pragma once

#include "FileTestSupport.h"
#include "ImportRecordsController.h"
#include "OcrStubSupport.h"
#include "RecordingBackend.h"
#include "ScopedEnvironmentVariable.h"

#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPainter>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QVariantMap>

#include <functional>
#include <optional>

namespace {

using ImportBackend = mrtest::RecordingBackend;
using mrtest::ocrTsvHeader;

QJsonObject preview(const QString &id = QStringLiteral("test-preview"))
{
    QJsonArray rows;
    for (int i = 1; i <= 3; ++i) {
        const char *status = "conflict";
        if (i == 1) status = "new";
        else if (i == 2) status = "duplicate";
        rows.append(QJsonObject{{"row_number", i}, {"status", status},
                                {"can_import", i == 1}, {"incomplete", true},
                                {"candidate", QJsonObject{{"duty_name", QStringLiteral("合成副本")}, {"reflection_text", QStringLiteral("合成正文")},
                                                          {"source_recorded_at", QStringLiteral("2026-10-08 18:00:00")}}},
                                {"errors", QJsonArray{}}, {"warnings", QJsonArray{}}});
    }
    return {{"preview_id", id}, {"rows", rows}, {"summary", QJsonObject{{"total", 3}, {"new", 1}, {"duplicate", 1}, {"conflict", 1}}}};
}

QJsonObject singleRowPreview(const QJsonObject &candidate, const QJsonObject &run = {},
                             const QString &id = QStringLiteral("single-preview"))
{
    return {{"preview_id", id},
            {"rows", QJsonArray{QJsonObject{{"row_number", 1}, {"status", "new"}, {"can_import", true},
                                            {"incomplete", true}, {"candidate", candidate}, {"run", run},
                                            {"errors", QJsonArray{}}, {"warnings", QJsonArray{}}}}},
            {"summary", QJsonObject{{"total", 1}, {"new", 1}, {"incomplete", 1}}}};
}

/// \a preview with \a edit applied to its row \a index.
QJsonObject withRow(QJsonObject preview, int index, const std::function<void(QJsonObject &row)> &edit)
{
    QJsonArray rows = preview.value("rows").toArray();
    QJsonObject row = rows[index].toObject();
    edit(row);
    rows[index] = row;
    preview.insert("rows", rows);
    return preview;
}

/// The normalised run of a row that adds to the 国服 progress: completed, mentor confirmed.
QJsonObject contributingRun()
{
    return {{"region", "CN"}, {"result", "COMPLETED"}, {"contributes_to_goal", true},
            {"import_metadata", QJsonObject{{"mentor_confirmed", true}}}};
}

/// The rows of the latest request.
QJsonArray sentRows(const ImportBackend &backend)
{
    return backend.last().payload.value("rows").toArray();
}

/// Answers the latest request with \a reply.
void answer(const ImportBackend &backend, const QJsonObject &reply)
{
    backend.last().reply->succeed(reply);
}

QByteArray syntheticOcrCard()
{
    // Synthetic source text follows the production mobile card coordinates;
    // no personal record or real screenshot is embedded in a test fixture.
    return ocrTsvHeader()
        + QStringLiteral("5\t1\t1\t1\t1\t1\t150\t100\t65\t20\t96\tLv.15\n"
                         "5\t1\t1\t1\t1\t2\t225\t98\t30\t25\t40\t(A)\n"
                         "5\t1\t1\t1\t1\t3\t270\t100\t280\t20\t96\t天然要寒沙斯塔夏溶洞\n"
                         "5\t1\t1\t1\t2\t1\t150\t140\t260\t20\t96\t合成心得第一行\n"
                         "5\t1\t1\t1\t3\t1\t150\t165\t260\t20\t96\t合成心得第二行\n"
                         "5\t1\t1\t1\t4\t1\t380\t200\t190\t15\t96\t2026-10-01 12:34:56\n").toUtf8();
}

void createFile(const QString &path, const QByteArray &content)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(content), content.size());
}

/// Answers the icon's job guess on \a row with the same job, as choosing it in 「职业」 does:
/// a guessed job must be confirmed before the row can be imported (audit L2-4).
void confirmGuessedJob(mr::ImportRecordsController &controller, int row)
{
    const QVariantMap candidate = controller.rows().value(row).toMap().value("candidate").toMap();
    controller.updateCandidate(row, {{"job_id", candidate.value("job_id")}, {"job_name", candidate.value("job_name")}});
}

QImage syntheticImportImage()
{
    QImage image(600, 800, QImage::Format_ARGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    painter.fillRect(QRect(30, 70, 540, 180), QColor(85, 45, 45));
    painter.fillRect(QRect(50, 110, 72, 72), QColor(220, 185, 75));
    painter.fillRect(QRect(225, 98, 30, 25), QColor(15, 180, 230));
    return image;
}

/// A screenshot import with this executable as the OCR engine, which reads syntheticOcrCard() on
/// every image: a folder of its own that is also LOCALAPPDATA (where local icon templates live),
/// and MR_TEST_OCR_SLEEP unset. The three variables come back as they were afterwards.
class ScreenshotImportBench
{
public:
    ScreenshotImportBench()
    {
        m_ready = m_directory.isValid() && mrtest::writeFile(m_tsv, syntheticOcrCard());
        m_app = mrtest::installOcrStub(m_directory, QStringLiteral("test-app"));
        m_ready = m_ready && !m_app.isEmpty();
    }

    /// The folder is there, the card is written and the engine installed.
    bool ready() const { return m_ready; }
    QString path(const QString &name) const { return m_directory.filePath(name); }
    /// syntheticImportImage() saved in the folder as \a name; empty when it could not be saved.
    QString screenshot(const QString &name) const
    {
        const QString file = path(name);
        return syntheticImportImage().save(file) ? file : QString();
    }
    /// Makes \a controller start the installed engine.
    void attach(mr::ImportRecordsController &controller) const { controller.setOcrApplicationDirectoryForTesting(m_app); }

private:
    QTemporaryDir m_directory;
    QString m_tsv = m_directory.filePath(QStringLiteral("synthetic.tsv"));
    mrtest::ScopedEnvironmentVariable m_localAppData{"LOCALAPPDATA", m_directory.path().toUtf8()};
    mrtest::ScopedEnvironmentVariable m_tsvFile{"MR_TEST_OCR_TSV_FILE", m_tsv.toUtf8()};
    mrtest::ScopedEnvironmentVariable m_sleep{"MR_TEST_OCR_SLEEP", std::nullopt};
    QString m_app;
    bool m_ready = false;
};

QJsonObject previewCandidates(const QJsonArray &candidates, const QString &id = QStringLiteral("candidate-preview"),
                              const QList<int> &rowNumbers = {})
{
    QJsonArray rows;
    for (int i = 0; i < candidates.size(); ++i)
        rows.append(QJsonObject{{"row_number", rowNumbers.isEmpty() ? i + 1 : rowNumbers[i]}, {"status", "new"},
            {"can_import", true}, {"incomplete", true}, {"candidate", candidates[i]},
            {"errors", QJsonArray{}}, {"warnings", QJsonArray{}}});
    return {{"preview_id", id}, {"rows", rows}, {"summary", QJsonObject{{"total", rows.size()}, {"new", rows.size()}}}};
}

/// Answers the latest preview request with a preview of exactly the candidates it sent.
void echo(const ImportBackend &backend, const QString &id = QStringLiteral("candidate-preview"))
{
    answer(backend, previewCandidates(sentRows(backend), id));
}

QJsonObject pagedPreview(int total, int page, int pageSize = 100, const QString &id = QStringLiteral("paged-preview"), int rowOffset = 0)
{
    QJsonArray rows;
    for (int i = (page - 1) * pageSize; i < qMin(total, page * pageSize); ++i) {
        const QJsonObject candidate{{"duty_name", QStringLiteral("合成副本 %1").arg(i + 1)},
            {"job_name", QStringLiteral("战士")}, {"source_recorded_at", "2022-09-28"},
            {"reflection_text", QStringLiteral("仅用于分页测试的记录 %1").arg(i + 1)}};
        rows.append(QJsonObject{{"row_number", i + 1 + rowOffset}, {"status", "new"}, {"can_import", true},
            {"candidate", candidate}, {"errors", QJsonArray{}}, {"warnings", QJsonArray{}},
            {"run", QJsonObject{{"region", "CN"}, {"job_id", 21}, {"job_name", QStringLiteral("战士")}, {"result", "COMPLETED"},
                {"import_metadata", QJsonObject{{"mentor_confirmed", true}}}}}});
    }
    return {{"preview_id", id}, {"source_kind", "PASTE"}, {"source_name", QStringLiteral("粘贴的表格")},
        {"summary", QJsonObject{{"total", total}, {"new", total}}}, {"rows", rows},
        {"page_info", QJsonObject{{"page", page}, {"page_size", pageSize}, {"total", total}}}};
}

// The OCR engine this executable plays for the suite that started it (OcrStubSupport.h): in that
// copy, answers with the TSV in MR_TEST_OCR_TSV_FILE (the header line alone when it is unset) and
// returns the engine's exit code; anywhere else returns -1 and the suite runs. Call it first.
inline int runAsOcrEngine(int argc, char **argv)
{
    if (argc >= 3 && QFileInfo(QString::fromLocal8Bit(argv[0])).baseName() == QLatin1String("local-ai-ocr")) {
        QCoreApplication application(argc, argv);
        if (qEnvironmentVariableIsSet("MR_TEST_OCR_SLEEP"))
            QThread::msleep(10000);
        QByteArray tsv = ocrTsvHeader();
        if (qEnvironmentVariableIsSet("MR_TEST_OCR_TSV_FILE")) {
            QFile input(qEnvironmentVariable("MR_TEST_OCR_TSV_FILE"));
            if (!input.open(QIODevice::ReadOnly))
                return 2;
            tsv = input.read((8 * 1024 * 1024) + 1);
            if (tsv.size() > 8LL * 1024 * 1024)
                return 2;
        }
        const QStringList arguments = QCoreApplication::arguments();
        const qsizetype outputFlag = arguments.indexOf(QStringLiteral("--output"));
        if (outputFlag < 0 || outputFlag + 1 >= arguments.size())
            return 2;
        QFile output(arguments[outputFlag + 1]);
        return output.open(QIODevice::WriteOnly) && output.write(tsv) == tsv.size() ? 0 : 1;
    }
    return -1;
}

} // namespace
