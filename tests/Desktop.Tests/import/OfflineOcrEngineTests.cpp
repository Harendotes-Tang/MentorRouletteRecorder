#include "DesktopTestRunner.h"
#include "OcrStubSupport.h"
#include "ImportRecordsController.h"
#include "OcrComponentJob.h"
#include "OfflineOcrEngine.h"
#include "ScopedEnvironmentVariable.h"
#include "ScreenshotLayoutSupport.h"

#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <iterator>
#include <memory>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {

using mrtest::installOcrStub;
using mrtest::ocrModelFiles;
using mrtest::ocrTsvHeader;

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QString createScreenshot(QTemporaryDir &directory, const QString &name = QStringLiteral("截图 with spaces.png"))
{
    QImage image(1851, 1082, QImage::Format_RGB32);
    image.fill(QColor(45, 69, 38));
    const QString path = directory.filePath(name);
    return image.save(path) ? path : QString();
}

/// The engine over the stub worker installed in a folder of its own, with spies on its signals.
struct EngineBench
{
    QTemporaryDir directory;
    QString app = installOcrStub(directory);
    mr::OfflineOcrEngine engine;
    QSignalSpy recognized{&engine, &mr::OfflineOcrEngine::imageRecognized};
    QSignalSpy finished{&engine, &mr::OfflineOcrEngine::finished};
    QSignalSpy failures{&engine, &mr::OfflineOcrEngine::failed};

    EngineBench() { engine.setApplicationDirectoryForTesting(app); }
    /// A screenshot of the size the stub worker accepts, in the bench's folder.
    QString screenshot(const QString &name = QStringLiteral("截图 with spaces.png")) { return createScreenshot(directory, name); }
};

/// The work folder the stub worker wrote into its ready marker; empty when the marker cannot be read.
QString workDirectoryOf(const QString &readyMarker)
{
    QFile marker(readyMarker);
    return marker.open(QIODevice::ReadOnly) ? QString::fromUtf8(marker.readAll()) : QString();
}

QByteArray wholeImageTsv()
{
    QByteArray tsv(ocrTsvHeader());
    // These are whole detected text rectangles, including a combined timestamp
    // and mixed Han/Latin/punctuation note. No per-character boxes are guessed.
    for (int row = 0; row < 10; ++row) {
        const int y = (row * 108) + 28;
        tsv += QStringLiteral("5\t1\t%1\t1\t1\t1\t142\t%2\t50\t27\t98.5\tLv.90\n").arg((row * 4) + 1).arg(y).toUtf8();
        tsv += QStringLiteral("5\t1\t%1\t1\t1\t1\t284\t%2\t294\t27\t99.1\t近东秘宝阿尔扎达尔海底遗迹群\n").arg((row * 4) + 2).arg(y).toUtf8();
        tsv += QStringLiteral("5\t1\t%1\t1\t1\t1\t610\t%2\t190\t27\t99.7\t2024-09-22 23:04:51\n").arg((row * 4) + 3).arg(y).toUtf8();
        tsv += QStringLiteral("5\t1\t%1\t1\t1\t1\t826\t%2\t510\t27\t99.8\t无事发生.jpg（第 %3 条；啵啵030!）\n").arg((row * 4) + 4).arg(y).arg(row + 1).toUtf8();
    }
    return tsv;
}

int worker(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() != 7 || args[1] != QLatin1String("--input") || args[3] != QLatin1String("--output")
        || args[5] != QLatin1String("--models") || !QFileInfo(args[2]).isAbsolute()
        || !QFileInfo(args[4]).isAbsolute() || !QFileInfo(args[6]).isAbsolute())
        return 12;
    const QImage image(args[2]);
    const QString retryMode = qEnvironmentVariable("MR_TEST_AI_OCR_MODE");
    if (retryMode.startsWith(QLatin1String("retry-")) && QFileInfo(args[2]).fileName() == QLatin1String("notes.png")) {
        if (image.size() != QSize(960, 120) || retryMode == QLatin1String("retry-fail"))
            return 20;
        if (retryMode == QLatin1String("retry-sleep"))
            QThread::msleep(15000);
        if (retryMode == QLatin1String("retry-malformed"))
            return writeFile(args[4], "invalid") ? 0 : 21;
        return writeFile(args[4], ocrTsvHeader() + mrtest::word(1, 16, 14, 86, 30, "hello :)")
                         + mrtest::word(2, 16, 75, 91, 32, "hello :)")) ? 0 : 22;
    }
    if (image.isNull() || image.size() != QSize(1851, 1082))
        return 13;
    // The engine's work folder holds the input; the worker's current directory is elsewhere.
    const QString work = QFileInfo(args[2]).absolutePath();
    const QString log = qEnvironmentVariable("MR_TEST_AI_OCR_LOG");
    if (!log.isEmpty()) {
        QJsonObject record{{QStringLiteral("args"), QJsonArray::fromStringList(args)},
                           {QStringLiteral("cwd"), QDir::currentPath()},
                           {QStringLiteral("work"), work},
                           {QStringLiteral("pythonpath_present"), qEnvironmentVariableIsSet("PYTHONPATH")},
                           {QStringLiteral("omp_threads"), qEnvironmentVariable("OMP_NUM_THREADS")},
                           {QStringLiteral("environment"),
                            QJsonArray::fromStringList(QProcessEnvironment::systemEnvironment().keys())}};
#ifdef Q_OS_WIN
        wchar_t modulePath[32768];
        const DWORD modulePathLength = GetModuleFileNameW(nullptr, modulePath, static_cast<DWORD>(std::size(modulePath)));
        if (modulePathLength == 0 || modulePathLength >= std::size(modulePath))
            return 18;
        record.insert(QStringLiteral("module_path"), QString::fromWCharArray(modulePath, static_cast<int>(modulePathLength)));
#endif
        QFile file(log);
        if (!file.open(QIODevice::Append))
            return 14;
        file.write(QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n');
    }
    const QString ready = qEnvironmentVariable("MR_TEST_AI_OCR_READY");
    if (!ready.isEmpty())
        writeFile(ready, work.toUtf8());
    const QString mode = qEnvironmentVariable("MR_TEST_AI_OCR_MODE");
    if (mode == QLatin1String("sleep"))
        QThread::msleep(15000);
    if (mode == QLatin1String("wait-for-source-change")) {
        const QString release = QDir(work).filePath(QStringLiteral("source-changed"));
        for (int i = 0; i < 1000 && !QFileInfo::exists(release); ++i)
            QThread::msleep(10);
        if (!QFileInfo::exists(release))
            return 19;
    }
    if (mode == QLatin1String("fail"))
        return 7;
    if (mode == QLatin1String("no-output"))
        return 0;
    if (mode == QLatin1String("oversize") || mode == QLatin1String("oversize-partial")) {
        QFile output(args[4] + (mode.endsWith(QLatin1String("partial")) ? QStringLiteral(".partial") : QString()));
        if (!output.open(QIODevice::WriteOnly) || !output.resize(mr::OfflineOcrEngine::MaxOutputBytes + 1))
            return 15;
        output.close();
        QThread::msleep(5000);
        return 0;
    }
    if (mode == QLatin1String("noisy")) {
        QFile out;
        QFile err;
        if (!out.open(stdout, QIODevice::WriteOnly) || !err.open(stderr, QIODevice::WriteOnly))
            return 17;
        out.write(QByteArray(qsizetype{64} * 1024, 'o'));
        err.write(QByteArray(qsizetype{64} * 1024, 'e'));
        out.flush();
        err.flush();
    }
    QByteArray tsv = wholeImageTsv();
    if (mode.startsWith(QLatin1String("retry-")))
        tsv = ocrTsvHeader() + mrtest::word(1, 145, 45, 44, 15, "Lv.83")
            + mrtest::word(1, 286, 45, 171, 20, QStringLiteral("魔导神门巴別塔"))
            + mrtest::word(1, 484, 45, 189, 15, "2024-08-27 14:31:57")
            + mrtest::word(1, 804, 45, 76, 18, "hello :", 76);
    if (mode == QLatin1String("malformed"))
        tsv = "unexpected output";
    if (mode == QLatin1String("bad-coordinate"))
        tsv = ocrTsvHeader() + "5\t1\t1\t1\t1\t1\t1850\t20\t100\t27\t99\toutside\n";
    if (mode == QLatin1String("empty"))
        tsv = ocrTsvHeader();
    return writeFile(args[4], tsv) ? 0 : 16;
}

} // namespace

namespace {
class OfflineOcrEngineTests final : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void cleanup()
    {
        for (const auto &name : {"MR_TEST_AI_OCR_LOG", "MR_TEST_AI_OCR_READY", "MR_TEST_AI_OCR_MODE"})
            qunsetenv(name);
    }

    // Run beside the unpacked Collector. Use the detached ZIP offline by default.
    // A live request requires an explicit source and an enabled update transport.
    void detachedComponentResumesRealRecognition()
    {
        const QString archive = qEnvironmentVariable("MR_TEST_OCR_COMPONENT_ZIP");
        const QString source = qEnvironmentVariable("MR_TEST_OCR_LIVE_SOURCE");
        const bool live = !source.isEmpty();
        if (!live && archive.isEmpty())
            QSKIP("Requires the detached release ZIP or an explicit live source and unpacked Collector");
        if (live) {
            if (qgetenv("MR_DISABLE_UPDATE_CHECK") != "0")
                QSKIP("Live OCR test requires explicit MR_DISABLE_UPDATE_CHECK=0");
            QVERIFY(source == QLatin1String("github") || source == QLatin1String("gitcode"));
            QVERIFY(archive.isEmpty());
        } else {
            QVERIFY(QFileInfo(archive).isFile());
        }
        QTemporaryDir data;
        QVERIFY(data.isValid());
        // Exercise the shipping worker environment without the stub's Qt/developer PATH.
        mr::OfflineOcrEngine::setInheritedEnvironmentForTesting({});
        const auto restore = qScopeGuard(mrtest::passOcrStubEnvironment);
        const auto local = data.path().toLocal8Bit();
        QCOMPARE(QString::fromLocal8Bit(local), data.path());
        mrtest::ScopedEnvironmentVariable root("MR_DATA_DIR", local);
        QCOMPARE(qEnvironmentVariable("MR_DATA_DIR"), data.path());
        mrtest::ScopedEnvironmentVariable transport("MR_DISABLE_UPDATE_CHECK", QByteArray(live ? "0" : "1"));
        mrtest::ScopedEnvironmentVariable discovery("MR_COLLECTOR_PATH", std::nullopt);
        const QString path = data.filePath(QStringLiteral("本地 OCR.png"));
        QImage input(1000, 180, QImage::Format_RGB32);
        input.fill(Qt::white);
        QPainter painter(&input);
        QFont font(QStringLiteral("Microsoft YaHei"));
        font.setPixelSize(36);
        painter.setFont(font);
        painter.drawText(24, 60, QStringLiteral("中文截图 导入记录"));
        painter.drawText(24, 130, QStringLiteral("MentorRecorder 1234567890"));
        painter.end();
        QVERIFY(input.save(path));
        mr::ImportRecordsController controller;
        auto *job = controller.findChild<mr::OcrComponentJob *>();
        auto *engine = controller.findChild<mr::OfflineOcrEngine *>();
        QVERIFY(job && engine);
        QSignalSpy recognition(engine, &mr::OfflineOcrEngine::imageRecognized);
        QSignalSpy ready(job, &mr::OcrComponentJob::ready);
        controller.importFiles({path});
        QTRY_COMPARE_WITH_TIMEOUT(controller.ocrComponentState(), QStringLiteral("choice"), 10000);
        QSignalSpy progress(job, &mr::OcrComponentJob::progress);
        QSignalSpy verifying(job, &mr::OcrComponentJob::verifying);
        if (!live) {
            controller.importOcrComponent(archive);
            controller.cancel();
            QVERIFY(!controller.busy());
            QTRY_VERIFY_WITH_TIMEOUT(job->findChildren<QProcess *>().isEmpty(), 10000);
            QVERIFY(recognition.isEmpty() && ready.isEmpty());

            controller.importFiles({path});
            QTRY_COMPARE_WITH_TIMEOUT(controller.ocrComponentState(), QStringLiteral("choice"), 10000);
            controller.importOcrComponent(archive);
        } else {
            const bool mirror = source == QLatin1String("gitcode");
            QVERIFY(!controller.ocrMirrorAvailable());
            if (mirror) {
                // Make only the first attempt fail locally, then use the real mirror.
                mrtest::ScopedEnvironmentVariable disabled("MR_DISABLE_UPDATE_CHECK", QByteArray("1"));
                QSignalSpy failures(job, &mr::OcrComponentJob::failed);
                controller.downloadOcrComponent(false);
                QTRY_COMPARE_WITH_TIMEOUT(controller.ocrComponentState(), QStringLiteral("failed"), 15000);
                QCOMPARE(failures.size(), 1);
                QCOMPARE(failures.first().first().toString(), QStringLiteral("disabled"));
                QVERIFY(controller.ocrMirrorAvailable() && progress.isEmpty() && ready.isEmpty());
            }
            controller.downloadOcrComponent(mirror);
            const auto children = job->findChildren<QProcess *>(Qt::FindDirectChildrenOnly);
            const QStringList expected{QStringLiteral("--ocr-component"), source};
            QVERIFY(std::ranges::any_of(children, [&expected](const QProcess *child) {
                return child->state() != QProcess::NotRunning && child->arguments() == expected;
            }));
        }
        QTRY_VERIFY_WITH_TIMEOUT(!ready.isEmpty() || controller.ocrComponentState() == QLatin1String("failed"),
                                live ? 600000 : 60000);
        QVERIFY2(ready.size() == 1, qPrintable(controller.statusText()));
        if (live) {
            QVERIFY(!progress.isEmpty());
            const auto bytes = progress.last().at(0).toLongLong();
            const auto total = progress.last().at(1).toLongLong();
            QVERIFY(bytes > 0 && (!total || bytes == total));
            QCOMPARE(verifying.size(), 1);
            qInfo() << "Verified OCR component" << source << "last progress" << bytes << "total" << total;
        } else {
            QVERIFY(progress.isEmpty());
        }
        QTRY_COMPARE_WITH_TIMEOUT(recognition.size(), 1, 60000);
        QCOMPARE(recognition.first().at(0).toString(), path);
        // A word boundary may split the line across several TSV records.
        // Verify the synthetic input's text independently of segmentation.
        const auto tsv = recognition.first().at(1).toByteArray();
        QByteArray text;
        const auto lines = tsv.split('\n');
        for (const auto &line : lines) {
            const auto fields = line.split('\t');
            if (fields.size() == 12 && fields.first() == "5")
                text += fields.last().trimmed();
        }
        text.replace(" ", "");
        QVERIFY2(text.contains(QStringLiteral("中文截图").toUtf8()), tsv.constData());
        QVERIFY2(text.contains("MentorRecorder"), tsv.constData());
        const auto installed = ready.first().first().toString();
        QVERIFY(installed.startsWith(data.path() + QLatin1Char('/'), Qt::CaseInsensitive));
        mrtest::ScopedEnvironmentVariable noNetwork("MR_DISABLE_UPDATE_CHECK", QByteArray("1"));
        job->start(QStringLiteral("probe"));
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 2, 10000);
        QCOMPARE(ready.last().first().toString(), installed);
        QCOMPARE(recognition.size(), 1);
    }

    void fixedPackagedPathsNeverFindHostOcr()
    {
        QTemporaryDir directory;
        const QString app = directory.filePath(QStringLiteral("app"));
        QDir().mkpath(app);
        writeFile(QDir(app).filePath(QStringLiteral("tesseract.exe")), "host-ocr");
        QCOMPARE(mr::OfflineOcrEngine::enginePath(app), QDir(app).filePath(QStringLiteral("ocr/local-ai-ocr.exe")));
        QCOMPARE(mr::OfflineOcrEngine::modelsPath(app), QDir(app).filePath(QStringLiteral("ocr/models")));
        mr::OfflineOcrEngine engine;
        engine.setApplicationDirectoryForTesting(app);
        QSignalSpy failures(&engine, &mr::OfflineOcrEngine::failed);
        QSignalSpy finished(&engine, &mr::OfflineOcrEngine::finished);
        QVERIFY(!engine.start({createScreenshot(directory)}));
        QCOMPARE(failures.size(), 1);
        QVERIFY(failures[0][0].toString().contains(QStringLiteral("缺少本机图片识别组件")));
        QVERIFY(finished.isEmpty() && !engine.busy());
        QVERIFY(engine.findChildren<QProcess *>().isEmpty());
    }

    void missingOrEmptyModelIsRejectedBeforeLaunch_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("empty");
        for (const auto &name : ocrModelFiles()) {
            QTest::newRow(qPrintable(name + QStringLiteral("-missing"))) << name << false;
            QTest::newRow(qPrintable(name + QStringLiteral("-empty"))) << name << true;
        }
    }

    void missingOrEmptyModelIsRejectedBeforeLaunch()
    {
        QFETCH(QString, name);
        QFETCH(bool, empty);
        EngineBench bench;
        const QString model = QDir(mr::OfflineOcrEngine::modelsPath(bench.app)).filePath(name);
        QVERIFY(empty ? writeFile(model, {}) : QFile::remove(model));
        QVERIFY(!bench.engine.start({bench.screenshot()}));
        QCOMPARE(bench.failures.size(), 1);
        QVERIFY(bench.failures[0][0].toString().contains(QStringLiteral("本机图片识别文件不完整")));
        QVERIFY(bench.engine.findChildren<QProcess *>().isEmpty());
    }

    void validatesEntireBatchBeforeLaunching()
    {
        EngineBench bench;
        const QString valid = bench.screenshot();
        QVERIFY(!bench.engine.start({valid, bench.directory.filePath(QStringLiteral("missing.png"))}));
        QVERIFY(!bench.engine.start({QFileInfo(valid).fileName()}));
        QFile oversized(valid);
        QVERIFY(oversized.open(QIODevice::ReadWrite) && oversized.resize(mr::OfflineOcrEngine::MaxInputBytes + 1));
        oversized.close();
        QVERIFY(!bench.engine.start({valid}));
        QVERIFY(!bench.engine.start({}));
        QVERIFY(!bench.engine.start(QStringList(mr::OfflineOcrEngine::MaxImages + 1, valid)));
        QCOMPARE(bench.failures.size(), 5);
        QVERIFY(!bench.engine.busy() && bench.engine.findChildren<QProcess *>().isEmpty());
    }

    void oversizedPixelHeaderIsRejectedWithoutDecoding()
    {
        EngineBench bench;
        QByteArray bmp(54, '\0');
        bmp[0] = 'B';
        bmp[1] = 'M';
        const auto put = [&bmp](int offset, quint32 value) {
            for (int i = 0; i < 4; ++i)
                bmp[offset + i] = static_cast<char>((value >> (8U * static_cast<unsigned>(i))) & 255U);
        };
        put(2, 300000054);
        put(10, 54);
        put(14, 40);
        put(18, 10000);
        put(22, 10000);
        bmp[26] = 1;
        bmp[28] = 24;
        const QString path = bench.directory.filePath(QStringLiteral("oversize.bmp"));
        QVERIFY(writeFile(path, bmp));
        QVERIFY(!bench.engine.start({path}));
        QCOMPARE(bench.failures.size(), 1);
        QVERIFY(bench.failures[0][0].toString().contains(QStringLiteral("5000 万像素")));
        QVERIFY(bench.engine.findChildren<QProcess *>().isEmpty());
    }

    void damagedPackagedExecutableSettlesWithChineseFailure()
    {
        EngineBench bench;
        QVERIFY(writeFile(mr::OfflineOcrEngine::enginePath(bench.app), "damaged executable"));
        QVERIFY(bench.engine.start({bench.screenshot()}));
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 1, 5000);
        QCOMPARE(bench.failures.size(), 1);
        QVERIFY(bench.failures[0][0].toString().contains(QStringLiteral("无法启动")));
        QVERIFY(!bench.finished[0][0].toBool() && bench.recognized.isEmpty() && !bench.engine.busy());
    }

    void oneWholeImagePassPreservesAllTenNotesAndCoordinates()
    {
        EngineBench bench;
        const QString path = bench.screenshot();
        const QString log = bench.directory.filePath(QStringLiteral("worker-log.jsonl"));
        qputenv("MR_TEST_AI_OCR_LOG", log.toUtf8());
        QVERIFY(bench.engine.start({path}));
        QVERIFY(!bench.engine.start({path}));
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 1, 10000);
        QVERIFY2(bench.failures.isEmpty(), bench.failures.isEmpty() ? "" : qPrintable(bench.failures[0][0].toString()));
        QVERIFY(bench.finished[0][0].toBool());
        QCOMPARE(bench.recognized.size(), 1);
        QCOMPARE(bench.recognized[0][0].toString(), path);
        QCOMPARE(bench.recognized[0][1].toByteArray(), wholeImageTsv());
        QCOMPARE(bench.recognized[0][1].toByteArray().count(QStringLiteral("无事发生.jpg").toUtf8()), 10);
        QFile file(log);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto records = file.readAll().trimmed().split('\n');
        QCOMPARE(records.size(), 1);
        const auto record = QJsonDocument::fromJson(records[0]).object();
        const auto args = record.value(QStringLiteral("args")).toArray();
        QCOMPARE(QDir::cleanPath(args[0].toString()), QDir::cleanPath(mr::OfflineOcrEngine::enginePath(bench.app)));
        QCOMPARE(args[1].toString(), QStringLiteral("--input"));
        QVERIFY(args[2].toString() != path && args[2].toString().endsWith(QStringLiteral("/input.png")));
        QCOMPARE(args[3].toString(), QStringLiteral("--output"));
        QCOMPARE(args[5].toString(), QStringLiteral("--models"));
        QCOMPARE(QDir::cleanPath(args[6].toString()), QDir::cleanPath(mr::OfflineOcrEngine::modelsPath(bench.app)));
        QCOMPARE(record.value(QStringLiteral("omp_threads")).toString(), QStringLiteral("2"));
        QVERIFY(!record.value(QStringLiteral("pythonpath_present")).toBool());
        // The worker never runs in its user-writable temporary work folder.
        const QString work = record.value(QStringLiteral("work")).toString();
        const QString cwd = QDir::cleanPath(record.value(QStringLiteral("cwd")).toString());
        QVERIFY(!work.isEmpty() && cwd.compare(QDir::cleanPath(work), Qt::CaseInsensitive) != 0);
#ifdef Q_OS_WIN
        wchar_t system[MAX_PATH] = {};
        const UINT systemLength = GetSystemDirectoryW(system, MAX_PATH);
        QVERIFY(systemLength > 0 && systemLength < MAX_PATH);
        QCOMPARE(cwd.toLower(), QDir::fromNativeSeparators(QString::fromWCharArray(system, static_cast<int>(systemLength))).toLower());
#endif
        bench.recognized.clear(); // The last consumer releases the preview PNG.
        QVERIFY(!QFileInfo::exists(work));
        QCOMPARE(bench.engine.completedImages(), 1);
        QVERIFY(!bench.engine.busy());
    }

    // Review 2026-12-16 (privacy-boundary.md section 5.3): the worker gets an allow-list of the user's environment, not
    // all of it less three PYTHON* names. Proxies, keys, library paths and the like stay with the Desktop.
    void theWorkerSeesOnlyItsAllowedEnvironment()
    {
        EngineBench bench;
        const QString log = bench.directory.filePath(QStringLiteral("worker-environment.jsonl"));
        qputenv("MR_TEST_AI_OCR_LOG", log.toUtf8());
        const mrtest::ScopedEnvironmentVariable canary("MR_TEST_AI_OCR_CANARY", QByteArrayLiteral("must-stay-with-the-desktop"));
        const mrtest::ScopedEnvironmentVariable pythonPath("PYTHONPATH", QByteArrayLiteral("C:/elsewhere"));
        QVERIFY(bench.engine.start({bench.screenshot()}));
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 1, 10000);
        QVERIFY(bench.finished[0][0].toBool());
        QFile file(log);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto record = QJsonDocument::fromJson(file.readAll().trimmed()).object();
        QStringList allowed{QStringLiteral("SYSTEMROOT"), QStringLiteral("SYSTEMDRIVE"), QStringLiteral("WINDIR"),
                            QStringLiteral("TEMP"), QStringLiteral("TMP"), QStringLiteral("PATH"),
                            QStringLiteral("OMP_NUM_THREADS"), QStringLiteral("OPENBLAS_NUM_THREADS"),
                            QStringLiteral("MKL_NUM_THREADS"), QStringLiteral("MR_TEST_SUITE"),
                            QStringLiteral("MR_TEST_AI_OCR_LOG"), QStringLiteral("MR_TEST_AI_OCR_READY"),
                            QStringLiteral("MR_TEST_AI_OCR_MODE"), QStringLiteral("MR_TEST_OCR_TSV_FILE"),
                            QStringLiteral("MR_TEST_OCR_SLEEP")};
        QStringList unexpected;
        const auto environment = record.value(QStringLiteral("environment")).toArray();
        QVERIFY(!environment.isEmpty());
        for (const auto &name : environment) {
            // "=C:" and the like are the per-drive directories Windows keeps, not variables.
            if (!name.toString().startsWith(QLatin1Char('=')) && !allowed.contains(name.toString().toUpper()))
                unexpected.append(name.toString());
        }
        QVERIFY2(unexpected.isEmpty(), qPrintable(unexpected.join(QStringLiteral(", "))));
        QVERIFY(!record.value(QStringLiteral("pythonpath_present")).toBool());
        QCOMPARE(record.value(QStringLiteral("omp_threads")).toString(), QStringLiteral("2"));
    }

    // The allow-list itself, as the installed worker gets it: no test variable passed, PATH the system directory
    // rather than the user's (QProcess would otherwise hand the child the parent's PATH).
    void theWorkerEnvironmentKeepsToTheAllowList()
    {
        QProcessEnvironment parent;
        parent.insert(QStringLiteral("SystemRoot"), QStringLiteral("C:\\Windows"));
        parent.insert(QStringLiteral("SystemDrive"), QStringLiteral("C:"));
        parent.insert(QStringLiteral("windir"), QStringLiteral("C:\\Windows"));
        parent.insert(QStringLiteral("TEMP"), QStringLiteral("C:\\Temp\\user"));
        parent.insert(QStringLiteral("TMP"), QStringLiteral("C:\\Temp\\user"));
        parent.insert(QStringLiteral("PATH"), QStringLiteral("C:\\planted;C:\\Windows\\system32"));
        parent.insert(QStringLiteral("PYTHONHOME"), QStringLiteral("C:\\planted"));
        parent.insert(QStringLiteral("HTTPS_PROXY"), QStringLiteral("http://proxy.invalid"));
        parent.insert(QStringLiteral("OMP_NUM_THREADS"), QStringLiteral("64"));
        parent.insert(QStringLiteral("MR_TEST_AI_OCR_MODE"), QStringLiteral("sleep"));

        const auto installed = mr::OfflineOcrEngine::workerEnvironment(parent);
        QStringList names = installed.keys();
        for (auto &name : names)
            name = name.toUpper();
        names.sort();
        QCOMPARE(names, (QStringList{QStringLiteral("MKL_NUM_THREADS"), QStringLiteral("OMP_NUM_THREADS"),
                                     QStringLiteral("OPENBLAS_NUM_THREADS"), QStringLiteral("PATH"),
                                     QStringLiteral("SYSTEMDRIVE"), QStringLiteral("SYSTEMROOT"),
                                     QStringLiteral("TEMP"), QStringLiteral("TMP"), QStringLiteral("WINDIR")}));
        QCOMPARE(installed.value(QStringLiteral("SystemRoot")), QStringLiteral("C:\\Windows"));
        QCOMPARE(installed.value(QStringLiteral("TEMP")), QStringLiteral("C:\\Temp\\user"));
        QCOMPARE(installed.value(QStringLiteral("OMP_NUM_THREADS")), QStringLiteral("2"));
        QVERIFY(!installed.value(QStringLiteral("PATH")).contains(QStringLiteral("planted")));
#ifdef Q_OS_WIN
        wchar_t system[MAX_PATH] = {};
        const UINT systemLength = GetSystemDirectoryW(system, MAX_PATH);
        QVERIFY(systemLength > 0 && systemLength < MAX_PATH);
        QCOMPARE(installed.value(QStringLiteral("PATH")), QString::fromWCharArray(system, static_cast<int>(systemLength)));
#endif
        // A test stand-in names what it needs on top; nothing else comes with it.
        const auto stub = mr::OfflineOcrEngine::workerEnvironment(parent, {QStringLiteral("PATH"), QStringLiteral("MR_TEST_AI_OCR_MODE")});
        QCOMPARE(stub.value(QStringLiteral("PATH")), parent.value(QStringLiteral("PATH")));
        QCOMPARE(stub.value(QStringLiteral("MR_TEST_AI_OCR_MODE")), QStringLiteral("sleep"));
        QVERIFY(!stub.contains(QStringLiteral("HTTPS_PROXY")) && !stub.contains(QStringLiteral("PYTHONHOME")));
    }

#ifdef Q_OS_WIN
    void deepWindowsWorkerLoadsThroughExtendedPath_data()
    {
        QTest::addColumn<bool>("alreadyExtended");
        QTest::newRow("absolute-drive-path") << false;
        QTest::newRow("already-extended-drive-path") << true;
    }

    void deepWindowsWorkerLoadsThroughExtendedPath()
    {
        QFETCH(bool, alreadyExtended);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QString relativeApp = QStringLiteral("深目录 with spaces");
        while (mr::OfflineOcrEngine::enginePath(directory.filePath(relativeApp)).size() < 220)
            relativeApp += QStringLiteral("/nested app files");
        const QString app = installOcrStub(directory, relativeApp);
        QVERIFY(!app.isEmpty());
        const QString log = directory.filePath(QStringLiteral("deep-worker.jsonl"));
        qputenv("MR_TEST_AI_OCR_LOG", log.toUtf8());
        const QString nativeApp = QDir::toNativeSeparators(app);
        mr::OfflineOcrEngine engine;
        engine.setApplicationDirectoryForTesting(alreadyExtended ? QStringLiteral("\\\\?\\") + nativeApp : app);
        QSignalSpy recognized(&engine, &mr::OfflineOcrEngine::imageRecognized);
        QSignalSpy finished(&engine, &mr::OfflineOcrEngine::finished);
        QSignalSpy failures(&engine, &mr::OfflineOcrEngine::failed);
        QVERIFY(engine.start({createScreenshot(directory)}));
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 10000);
        QVERIFY2(failures.isEmpty(), failures.isEmpty() ? "" : qPrintable(failures[0][0].toString()));
        QVERIFY(finished[0][0].toBool());
        QCOMPARE(recognized.size(), 1);
        QCOMPARE(recognized[0][1].toByteArray(), wholeImageTsv());
        QFile file(log);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto record = QJsonDocument::fromJson(file.readAll().trimmed()).object();
        // Verify the path Windows actually used to load the child, beyond the
        // QProcess property: PyInstaller adds dependency paths below this root.
        QCOMPARE(record.value(QStringLiteral("module_path")).toString(),
                 QStringLiteral("\\\\?\\") + QDir::toNativeSeparators(mr::OfflineOcrEngine::enginePath(app)));
    }
#endif

    void emptyWholeImageResultRemainsEmpty()
    {
        EngineBench bench;
        QSignalSpy parsed(&bench.engine, &mr::OfflineOcrEngine::imageParsed);
        qputenv("MR_TEST_AI_OCR_MODE", "empty");
        QVERIFY(bench.engine.start({bench.screenshot()}));
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 1, 5000);
        QVERIFY(bench.finished[0][0].toBool());
        QCOMPARE(bench.recognized[0][1].toByteArray(), ocrTsvHeader());
        QCOMPARE(parsed.size(), 1);
        QVERIFY(!parsed.first().at(1).toString().isEmpty()); // Valid TSV, no cards to import.
        QVERIFY(parsed.first().at(0).value<mr::ScreenshotImportBatch>().candidates.isEmpty());
    }

    void parsedWebRowsKeepLeftColumnsAndReturnToOwnerThread()
    {
        EngineBench bench;
        QImage image(1851, 1082, QImage::Format_RGB32);
        image.fill(Qt::white);
        {
            QPainter painter(&image);
            for (int i = 0; i < 10; ++i)
                painter.fillRect(QRect(7, 7 + (i * 108), 1829, 92), QColor(45, 69, 38));
        }
        const QString path = bench.directory.filePath(QStringLiteral("web.png"));
        QVERIFY(image.save(path));
        mr::ScreenshotImportBatch result;
        QString error;
        QThread *callbackThread = nullptr;
        connect(&bench.engine, &mr::OfflineOcrEngine::imageParsed, this,
                [&](const mr::ScreenshotImportBatch &batch, const QString &message) {
            callbackThread = QThread::currentThread();
            result = batch;
            error = message;
        }, Qt::DirectConnection);
        QVERIFY(bench.engine.start({path}));
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 1, 10000);
        QCOMPARE(callbackThread, bench.engine.thread());
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(result.candidates.size(), 10);
        QCOMPARE(result.evidence.size(), 10);
        for (int i = 0; i < 10; ++i) {
            const auto row = result.candidates.at(i).toObject();
            const auto evidence = result.evidence.at(i).toMap();
            // The Lv.90 box and the start of the title are both inside the mobile watermark cut-off.
            QCOMPARE(evidence.value("duty_level").toInt(), 90);
            QCOMPARE(evidence.value("ocr_duty_name").toString(), QStringLiteral("近东秘宝阿尔扎达尔海底遗迹群"));
            QCOMPARE(row.value("reflection_text").toString(), QStringLiteral("无事发生.jpg（第 %1 条；啵啵030!）").arg(i + 1));
        }
        const QString snapshot = result.snapshots.value(path).path();
        QVERIFY(QFileInfo::exists(snapshot));
        bench.recognized.clear();
        QVERIFY(QFileInfo::exists(snapshot));
        result = {};
        QVERIFY(!QFileInfo::exists(snapshot));
    }

    void optionalNotePass_data()
    {
        QTest::addColumn<QByteArray>("mode");
        for (const auto &mode : {"retry-ok", "retry-fail", "retry-malformed", "retry-sleep"})
            QTest::newRow(mode) << QByteArray(mode);
    }

    void optionalNotePass()
    {
        QFETCH(QByteArray, mode);
        EngineBench bench;
        QSignalSpy parsed(&bench.engine, &mr::OfflineOcrEngine::imageParsed);
        qputenv("MR_TEST_AI_OCR_MODE", mode);
        auto image = mrtest::webPage(1851, 1082, {QRect(7, 7, 1829, 93)});
        {
            QPainter painter(&image);
            painter.setPen(Qt::white);
            painter.drawText(806, 59, "hello :)");
        }
        const QString path = bench.directory.filePath(QStringLiteral("web.png"));
        QVERIFY(image.save(path));
        if (mode == "retry-sleep")
            bench.engine.setTimeoutForTesting(3000);
        QVERIFY(bench.engine.start({path}));
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 1, 10000);
        QVERIFY(bench.finished.first().first().toBool());
        QVERIFY(bench.failures.isEmpty());
        QCOMPARE(bench.recognized.size(), 1);
        QVERIFY(bench.recognized.first().at(1).toByteArray().contains("hello :\n"));
        QCOMPARE(parsed.size(), 1);
        const auto result = parsed.first().first().value<mr::ScreenshotImportBatch>();
        QCOMPARE(result.candidates.size(), 1);
        const auto row = result.candidates.first().toObject();
        QCOMPARE(row.value("reflection_text").toString(), mode == "retry-ok" ? "hello :)" : "hello :");
        QCOMPARE(row.value("duty_name").toString(), QStringLiteral("魔导神门巴别塔"));
        QVERIFY(!result.evidence.first().toMap().value("duty_candidate_pending").toBool());
        QCOMPARE(QImage(result.snapshots.value(path).path()).size(), image.size());
    }

    void failuresNeverEmitPartialImage_data()
    {
        QTest::addColumn<QByteArray>("mode");
        for (const auto &mode : {"fail", "no-output", "malformed", "bad-coordinate", "oversize", "oversize-partial"})
            QTest::newRow(mode) << QByteArray(mode);
    }

    void failuresNeverEmitPartialImage()
    {
        QFETCH(QByteArray, mode);
        EngineBench bench;
        QSignalSpy parsed(&bench.engine, &mr::OfflineOcrEngine::imageParsed);
        const QString ready = bench.directory.filePath(QStringLiteral("ready"));
        qputenv("MR_TEST_AI_OCR_READY", ready.toUtf8());
        qputenv("MR_TEST_AI_OCR_MODE", mode);
        QVERIFY(bench.engine.start({bench.screenshot()}));
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 1, 5000);
        QVERIFY(!bench.finished[0][0].toBool());
        QCOMPARE(bench.failures.size(), 1);
        QVERIFY(bench.recognized.isEmpty() && !bench.engine.busy());
        QVERIFY(parsed.isEmpty());
        const QString work = workDirectoryOf(ready);
        QVERIFY(!work.isEmpty());
        QVERIFY(!QFileInfo::exists(work));
    }

    void recognizedImageIsTheSnapshotEvenIfOriginalChanges_data()
    {
        QTest::addColumn<bool>("replace");
        QTest::newRow("removed") << false;
        QTest::newRow("replaced") << true;
    }

    void recognizedImageIsTheSnapshotEvenIfOriginalChanges()
    {
        QFETCH(bool, replace);
        EngineBench bench;
        QVERIFY(!bench.app.isEmpty());
        const QString path = bench.screenshot();
        QVERIFY(!path.isEmpty());
        const QString ready = bench.directory.filePath(QStringLiteral("ready"));
        qputenv("MR_TEST_AI_OCR_READY", ready.toUtf8());
        qputenv("MR_TEST_AI_OCR_MODE", "wait-for-source-change");

        QVERIFY(bench.engine.start({path}));
        QTRY_VERIFY(!workDirectoryOf(ready).isEmpty());
        const QString work = workDirectoryOf(ready);
        QVERIFY(QFile::remove(path));
        if (replace) {
            QImage replacement(16, 16, QImage::Format_RGB32);
            replacement.fill(Qt::red);
            QVERIFY(replacement.save(path));
        }
        QVERIFY(writeFile(QDir(work).filePath(QStringLiteral("source-changed")), "ready"));

        QTRY_COMPARE(bench.finished.size(), 1);
        QVERIFY(bench.finished.first().first().toBool());
        QVERIFY(bench.failures.isEmpty());
        QCOMPARE(bench.recognized.size(), 1);
        QCOMPARE(bench.recognized.first().at(0).toString(), path);
        QCOMPARE(bench.recognized.first().at(1).toByteArray(), wholeImageTsv());
        const QString snapshotPath = bench.recognized.first().at(2).value<mr::OcrImageSnapshot>().path();
        QCOMPARE(snapshotPath, QDir(work).filePath(QStringLiteral("input.png")));
        const QImage snapshot(snapshotPath);
        QCOMPARE(snapshot.size(), QSize(1851, 1082));
        QCOMPARE(snapshot.pixelColor(0, 0), QColor(45, 69, 38));
        QVERIFY(!QFileInfo::exists(QDir(work).filePath(QStringLiteral("recognized.tsv"))));
        bench.recognized.clear();
        QVERIFY(!QFileInfo::exists(work));
    }

    void cancelOrTimeoutKillsOwnedChild_data()
    {
        QTest::addColumn<bool>("timeout");
        QTest::newRow("cancel") << false;
        QTest::newRow("timeout") << true;
    }

    void cancelOrTimeoutKillsOwnedChild()
    {
        QFETCH(bool, timeout);
        EngineBench bench;
        const QString path = bench.screenshot();
        const QString ready = bench.directory.filePath(QStringLiteral("ready"));
        qputenv("MR_TEST_AI_OCR_READY", ready.toUtf8());
        qputenv("MR_TEST_AI_OCR_MODE", "sleep");
        // Leave cold process startup time before testing expiry. The worker must
        // outlive this deadline so a normal exit cannot masquerade as a timeout.
        bench.engine.setTimeoutForTesting(5000);
        QVERIFY(bench.engine.start({path}));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(ready), 3000);
        const QString work = workDirectoryOf(ready);
        QVERIFY(!work.isEmpty());
        if (!timeout)
            bench.engine.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 1, 5000);
        QVERIFY(!bench.finished[0][0].toBool());
        QCOMPARE(bench.failures.size(), timeout ? 1 : 0);
        if (timeout)
            QVERIFY(bench.failures[0][0].toString().contains(QStringLiteral("图片识别超时")));
        QVERIFY(bench.recognized.isEmpty() && !QFileInfo::exists(work) && !bench.engine.busy());
        qunsetenv("MR_TEST_AI_OCR_MODE");
        bench.engine.setTimeoutForTesting(5000);
        QVERIFY(bench.engine.start({path}));
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 2, 5000);
        QVERIFY(bench.finished[1][0].toBool());
        QCOMPARE(bench.recognized.size(), 1);
    }

    void destructionKillsChildAndRemovesOwnedImage()
    {
        QTemporaryDir directory;
        const QString ready = directory.filePath(QStringLiteral("ready"));
        qputenv("MR_TEST_AI_OCR_READY", ready.toUtf8());
        qputenv("MR_TEST_AI_OCR_MODE", "sleep");
        auto engine = std::make_unique<mr::OfflineOcrEngine>();
        engine->setApplicationDirectoryForTesting(installOcrStub(directory));
        QVERIFY(engine->start({createScreenshot(directory)}));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(ready), 3000);
        const QString work = workDirectoryOf(ready);
        QVERIFY(!work.isEmpty());
        QVERIFY(QFileInfo::exists(work));
        engine.reset();
        QVERIFY(!QFileInfo::exists(work));
    }

    void destructionDuringPreparationCannotLaunchProcess()
    {
        QTemporaryDir directory;
        const QString log = directory.filePath(QStringLiteral("workers.jsonl"));
        qputenv("MR_TEST_AI_OCR_LOG", log.toUtf8());
        {
            mr::OfflineOcrEngine engine;
            engine.setApplicationDirectoryForTesting(installOcrStub(directory));
            QVERIFY(engine.start({createScreenshot(directory)}));
            QCoreApplication::sendPostedEvents(&engine, QEvent::MetaCall);
            QVERIFY(engine.findChildren<QProcess *>().isEmpty());
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QVERIFY(!QFileInfo::exists(log));
    }

    void drainsNoisyPipesWithoutChangingRecognition()
    {
        EngineBench bench;
        qputenv("MR_TEST_AI_OCR_MODE", "noisy");
        QVERIFY(bench.engine.start({bench.screenshot()}));
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 1, 5000);
        QVERIFY(bench.finished[0][0].toBool());
        QCOMPARE(bench.recognized[0][1].toByteArray(), wholeImageTsv());
    }

    void failedCallbackMayStartNewBatchWithoutOldTerminalSignal()
    {
        EngineBench bench;
        const QString path = bench.screenshot();
        qputenv("MR_TEST_AI_OCR_MODE", "fail");
        bool restarted = false;
        connect(&bench.engine, &mr::OfflineOcrEngine::failed, &bench.engine, [&](const QString &) {
            qunsetenv("MR_TEST_AI_OCR_MODE");
            restarted = bench.engine.start({path});
        });
        QVERIFY(bench.engine.start({path}));
        QTRY_VERIFY_WITH_TIMEOUT(restarted, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 1, 5000);
        QCOMPARE(bench.failures.size(), 1);
        QCOMPARE(bench.recognized.size(), 1);
        QVERIFY(bench.finished[0][0].toBool() && !bench.engine.busy());
    }

    void cancellationBeforeQueuedLaunchStartsNoWorker()
    {
        EngineBench bench;
        QVERIFY(bench.engine.start({bench.screenshot()}));
        bench.engine.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 1, 1000);
        QVERIFY(!bench.finished[0][0].toBool());
        QVERIFY(bench.recognized.isEmpty() && bench.engine.findChildren<QProcess *>().isEmpty());
    }

    void cancellationAfterPreparationDispatchCannotLaunchAnOldProcess()
    {
        EngineBench bench;
        const QString first = bench.screenshot();
        const QString second = bench.screenshot(QStringLiteral("restart.png"));
        const QString log = bench.directory.filePath(QStringLiteral("workers.jsonl"));
        qputenv("MR_TEST_AI_OCR_LOG", log.toUtf8());
        QVERIFY(bench.engine.start({first}));
        // Deliver the queued start, but not its background completion.
        QCoreApplication::sendPostedEvents(&bench.engine, QEvent::MetaCall);
        QVERIFY(bench.engine.findChildren<QProcess *>().isEmpty());
        bench.engine.cancel();
        QVERIFY(bench.engine.start({second}));
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 2, 10000);
        QVERIFY(!bench.finished[0][0].toBool() && bench.finished[1][0].toBool());
        QCOMPARE(bench.recognized.size(), 1);
        QCOMPARE(bench.recognized[0][0].toString(), second);
        QFile file(log);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll().count('\n'), 1);
    }

    void cancellationAfterProcessExitDropsPendingParserResult()
    {
        EngineBench bench;
        QSignalSpy parsed(&bench.engine, &mr::OfflineOcrEngine::imageParsed);
        const QString first = bench.screenshot();
        const QString second = bench.screenshot(QStringLiteral("restart.png"));
        bool armed = false;
        connect(&bench.engine, &mr::OfflineOcrEngine::changed, this, [&] {
            auto *process = bench.engine.findChild<QProcess *>();
            if (armed || !process)
                return;
            armed = true;
            // The engine connected first, so parsing has been submitted when we cancel.
            // The process is the engine's own, so this connection ends with the engine; the path is copied.
            connect(process, &QProcess::finished, this, [engine = &bench.engine, second] {
                engine->cancel();
                QVERIFY(engine->start({second}));
            });
        });
        QVERIFY(bench.engine.start({first}));
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 2, 10000);
        QVERIFY(!bench.finished[0][0].toBool() && bench.finished[1][0].toBool());
        QVERIFY(bench.failures.isEmpty());
        QCOMPARE(parsed.size(), 1);
        QCOMPARE(bench.recognized.size(), 1);
        QCOMPARE(bench.recognized[0][0].toString(), second);
    }

    // Start, cancel and start again before either queued launch ran: the engine owns exactly one
    // running worker, and each start settles once.
    void rapidCancelRestartOwnsOnlyOneProcess()
    {
        EngineBench bench;
        const QString path = bench.screenshot();
        qputenv("MR_TEST_AI_OCR_MODE", "sleep");
        bench.engine.setTimeoutForTesting(5000);
        QVERIFY(bench.engine.start({path}));
        bench.engine.cancel();
        QVERIFY(!bench.engine.busy());
        QVERIFY(bench.engine.start({path})); // Before either queued start ran.
        const auto activeProcesses = [&bench] {
            int count = 0;
            const auto processes = bench.engine.findChildren<QProcess *>();
            for (auto *process : processes)
                if (process->state() != QProcess::NotRunning)
                    ++count;
            return count;
        };
        QTRY_COMPARE_WITH_TIMEOUT(activeProcesses(), 1, 3000);
        bench.engine.cancel();
        QTRY_VERIFY_WITH_TIMEOUT(!bench.engine.busy(), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(activeProcesses(), 0, 5000);
        QCOMPARE(bench.finished.size(), 2);
    }

    void imagesRunSeriallyAndSettleOnce()
    {
        EngineBench bench;
        const QString first = bench.screenshot();
        const QString second = bench.screenshot(QStringLiteral("第二张.png"));
        QVERIFY(bench.engine.start({first, second}));
        QTRY_COMPARE_WITH_TIMEOUT(bench.finished.size(), 1, 5000);
        QCOMPARE(bench.recognized.size(), 2);
        QCOMPARE(bench.recognized[0][0].toString(), first);
        QCOMPARE(bench.recognized[1][0].toString(), second);
        QCOMPARE(bench.engine.completedImages(), 2);
        QVERIFY(bench.finished[0][0].toBool());
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(OfflineOcrEngine)
{
    if (argc >= 3 && QFileInfo(QString::fromLocal8Bit(argv[0])).baseName() == QLatin1String("local-ai-ocr"))
        return worker(argc, argv);
    mrtest::passOcrStubEnvironment();
    QGuiApplication application(argc, argv);
    OfflineOcrEngineTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "OfflineOcrEngineTests.moc"
