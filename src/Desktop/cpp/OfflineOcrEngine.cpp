#include "OfflineOcrEngine.h"
#include "ScreenshotImportParser.h"
#include "ScreenshotOcrText.h"
#include "ScreenshotNoteReread.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFuture>
#include <QImage>
#include <QImageReader>
#include <QMetaMethod>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPromise>

#include <algorithm>
#include <exception>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace mr {

namespace {

bool validImageSize(QSize size)
{
    return !size.isEmpty() && static_cast<qint64>(size.width()) * size.height() <= OfflineOcrEngine::MaxPixels;
}

bool validFileSize(qint64 bytes)
{
    return bytes > 0 && bytes <= OfflineOcrEngine::MaxInputBytes;
}

QString recognitionFailure(const QString &source)
{
    return OfflineOcrEngine::tr("图片未能完成识别：%1。请检查图片后重试。")
        .arg(QFileInfo(source).fileName());
}

// The worker reads and writes absolute paths only. Its current directory, which Windows also
// searches for DLLs, is the system directory Windows reports: never the user-writable work
// folder, and short however deep the installation is.
QString workerDirectory()
{
#ifdef Q_OS_WIN
    wchar_t buffer[MAX_PATH] = {};
    const UINT length = GetSystemDirectoryW(buffer, MAX_PATH);
    if (length > 0 && length < MAX_PATH)
        return QString::fromWCharArray(buffer, static_cast<int>(length));
#endif
    return QDir::rootPath();
}

// The variables of the user's environment the worker gets as they are: what Windows needs to start
// a process and to name its temporary folder. PATH, PYTHON*, proxies, keys and the rest stay out.
const QStringList &inheritedEnvironmentNames()
{
    static const QStringList names{QStringLiteral("SystemRoot"), QStringLiteral("SystemDrive"),
                                   QStringLiteral("windir"), QStringLiteral("TEMP"), QStringLiteral("TMP")};
    return names;
}

// setInheritedEnvironmentForTesting(): empty outside the test executables.
QStringList &testEnvironmentNames()
{
    static QStringList names;
    return names;
}

} // namespace

// One image at a time, shared only for lifetime. The worker owns the contents
// during each step. Cancellation releases the engine's reference immediately.
struct OfflineOcrEngine::ImageWork {
    QString source;
    std::unique_ptr<QTemporaryDir> directory;
    QImage image;
    QString outputFile;
    qint64 byteCount = 0;
    QByteArray tsv;
    QElapsedTimer elapsed;
    screenshot::NoteReread reread;
    QString retryInput;
    QSize retrySize;
    QString failure;
    std::shared_ptr<ScreenshotImportParser> parser;
    ScreenshotImportBatch batch;
    QString parseError;
};

OfflineOcrEngine::OfflineOcrEngine(QObject *parent)
    : QObject(parent), m_applicationDirectory(QCoreApplication::applicationDirPath())
{
    m_worker.setMaxThreadCount(1);
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, [this] {
        stopWithError(tr("图片识别超时，已停止。请裁切图片，只保留记录区域后重试。"));
    });
}

OfflineOcrEngine::~OfflineOcrEngine()
{
    ++m_generation;
    m_busy = false;
    m_worker.clear();
    m_timeout.stop();
    if (m_process) {
        m_process->disconnect(this);
        m_process->kill();
        m_process->waitForFinished(1000);
        delete m_process.data();
    }
}

QString OfflineOcrEngine::enginePath(const QString &applicationDirectory)
{
    return QDir(applicationDirectory).filePath(QStringLiteral("ocr/local-ai-ocr.exe"));
}

QString OfflineOcrEngine::modelsPath(const QString &applicationDirectory)
{
    return QDir(applicationDirectory).filePath(QStringLiteral("ocr/models"));
}

QString OfflineOcrEngine::dependencyError(const QString &applicationDirectory)
{
    if (!QFileInfo(enginePath(applicationDirectory)).isFile())
        return tr("缺少本机图片识别组件。请重新选择截图以获取组件，也可先导入表格或 JSON。");
    // Runtime deployment validates the complete pinned payload. The worker also
    // checks each fixed model hash before loading any inference session.
    for (const QString &name : {QStringLiteral("PP-OCRv6_det_small.onnx"),
                               QStringLiteral("PP-OCRv6_rec_small.onnx"),
                               QStringLiteral("ch_ppocr_mobile_v2.0_cls_mobile.onnx")}) {
        const QFileInfo file(QDir(modelsPath(applicationDirectory)).filePath(name));
        if (!file.isFile() || file.size() <= 0)
            return tr("本机图片识别文件不完整。请重新选择截图以修复组件。");
    }
    return {};
}

QProcessEnvironment OfflineOcrEngine::workerEnvironment(const QProcessEnvironment &parent,
                                                        const QStringList &alsoInherited)
{
    QProcessEnvironment environment;
    const auto inherit = [&environment, &parent](const QString &name) {
        if (parent.contains(name))
            environment.insert(name, parent.value(name));
    };
    for (const QString &name : inheritedEnvironmentNames())
        inherit(name);
    // Set, not left out: QProcess on Windows gives an environment without PATH the parent's PATH.
    environment.insert(QStringLiteral("PATH"), QDir::toNativeSeparators(workerDirectory()));
    for (const QString &name : {QStringLiteral("OMP_NUM_THREADS"), QStringLiteral("OPENBLAS_NUM_THREADS"), QStringLiteral("MKL_NUM_THREADS")})
        environment.insert(name, QStringLiteral("2"));
    for (const QString &name : alsoInherited)
        inherit(name);
    return environment;
}

void OfflineOcrEngine::setInheritedEnvironmentForTesting(const QStringList &names)
{
    testEnvironmentNames() = names;
}

void OfflineOcrEngine::setApplicationDirectoryForTesting(const QString &directory)
{
    if (!m_busy && QFileInfo(directory).isAbsolute())
        m_applicationDirectory = QDir::cleanPath(directory);
}

void OfflineOcrEngine::setTimeoutForTesting(int milliseconds)
{
    if (!m_busy)
        m_timeoutMs = qBound(1, milliseconds, DefaultTimeoutMs);
}

QString OfflineOcrEngine::currentFile() const
{
    return m_index < m_files.size() ? QFileInfo(m_files[m_index]).fileName() : QString();
}

bool OfflineOcrEngine::start(const QStringList &files)
{
    return startInput(files, {}, {}, m_applicationDirectory);
}

QString OfflineOcrEngine::inputFileError(const QStringList &files)
{
    // Validate only headers here. Neither probing nor recognition should start for oversized files.
    for (const QString &path : files) {
        const QFileInfo info(path);
        if (!info.isAbsolute() || !info.isFile() || !validFileSize(info.size())
            || !validImageSize(QImageReader(path).size()))
            return tr("图片无法读取或超过限制（20 MiB、5000 万像素）：%1").arg(info.fileName());
    }
    return {};
}

bool OfflineOcrEngine::startInput(const QStringList &files, const QImage &clipboardImage,
                                  std::unique_ptr<QTemporaryDir> clipboardDirectory, const QString &runtimeRoot)
{
    if (m_busy)
        return false;
    m_files = files;
    m_index = 0;
    m_cancelled = false;
    m_failure.clear();
    if (files.isEmpty() || files.size() > MaxImages) {
        Q_EMIT failed(tr("一次请选择 1 至 %1 张图片。").arg(MaxImages));
        return false;
    }
    const QString missing = dependencyError(runtimeRoot);
    if (!missing.isEmpty()) {
        Q_EMIT failed(missing);
        return false;
    }
    // A clipboard image is already decoded and checked by the GUI. Its unique
    // provenance file will be created alongside input.png by the same worker.
    if (clipboardDirectory) {
        m_work = std::make_shared<ImageWork>();
        m_work->directory = std::move(clipboardDirectory);
        m_work->image = clipboardImage;
    } else if (const QString error = inputFileError(files); !error.isEmpty()) {
        Q_EMIT failed(error);
        return false;
    }
    m_applicationDirectory = runtimeRoot;
    if (isSignalConnected(QMetaMethod::fromSignal(&OfflineOcrEngine::imageParsed)))
        m_parser = std::make_shared<ScreenshotImportParser>();
    m_busy = true;
    const quint64 generation = ++m_generation;
    const QPointer<OfflineOcrEngine> guard(this);
    Q_EMIT changed();
    if (!guard.isNull() && generation == m_generation)
        queueNext(generation);
    return true;
}

void OfflineOcrEngine::cancel()
{
    if (!m_busy)
        return;
    m_cancelled = true;
    if (m_process && m_process->state() != QProcess::NotRunning)
        m_process->kill();
    else
        settle();
}

void OfflineOcrEngine::stopWithError(const QString &message)
{
    if (!m_busy)
        return;
    // A failed optional pass must not discard the already parsed screenshot.
    if (m_process && !m_work->retryInput.isEmpty()) {
        if (m_process->state() != QProcess::NotRunning)
            m_process->kill();
        else
            processFinished(-1, true);
        return;
    }
    m_failure = message;
    if (m_process && m_process->state() != QProcess::NotRunning)
        m_process->kill();
    else
        settle();
}

void OfflineOcrEngine::queueNext(quint64 generation)
{
    QTimer::singleShot(0, this, [this, generation] {
        if (generation == m_generation)
            startNext();
    });
}

void OfflineOcrEngine::startNext()
{
    if (!m_busy || m_process)
        return;
    if (m_cancelled || !m_failure.isEmpty() || m_index >= m_files.size()) {
        settle();
        return;
    }
    if (!m_work)
        m_work = std::make_shared<ImageWork>();
    m_work->source = m_files[m_index];
    m_work->parser = m_parser;
    runStep(prepareInput, &OfflineOcrEngine::launchProcess);
}

void OfflineOcrEngine::runStep(void (*task)(ImageWork &), void (OfflineOcrEngine::*ready)())
{
    // Only the context-bound continuation touches the engine and its signals.
    // An old step may still finish after cancellation or destruction.
    QPromise<void> step;
    step.future().then(this, [this, generation = m_generation, ready] {
        if (!m_busy || generation != m_generation)
            return;
        if (!m_work->failure.isEmpty())
            stopWithError(m_work->failure);
        else
            (this->*ready)();
    });
    m_worker.start([work = m_work, task, step = std::move(step)]() mutable {
        step.start();
        try {
            task(*work);
        } catch (const std::exception &) {
            // A thread-pool runnable cannot propagate an allocation or processing exception.
            // Both preparing the retry sheet and reading it back are optional
            // once the complete first pass has been projected.
            if (work->batch.candidates.isEmpty())
                work->failure = recognitionFailure(work->source);
        }
        work.reset();
        step.finish();
    });
}

void OfflineOcrEngine::prepareInput(ImageWork &work)
{
    const bool clipboard = !work.image.isNull();
    if (!work.directory)
        work.directory = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/mentor-record-ocr-XXXXXX"));
    if (!work.directory->isValid()) {
        work.failure = tr("无法创建本地识别临时目录，请检查磁盘空间和权限。");
        return;
    }
    const QFileInfo source(work.source);
    if (!clipboard) {
        // Recheck the file actually opened: it may have changed since the batch header check.
        QFile file(work.source);
        if (file.open(QIODevice::ReadOnly) && validFileSize(file.size())) {
            QImageReader reader(&file);
            reader.setAutoTransform(true);
            if (validImageSize(reader.size()))
                work.image = reader.read();
        }
    }
    // PNG stores straight alpha. Match its colour samples even when the clipboard
    // supplied a premultiplied image, without decoding the PNG a second time.
    if (work.image.pixelFormat().premultiplied() == QPixelFormat::Premultiplied)
        work.image.convertTo(work.image.depth() > 32 ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
    const QString input = OcrImageSnapshot::pngPath(*work.directory);
    if (validImageSize(work.image.size()) && work.image.save(input, "PNG"))
        work.byteCount = QFileInfo(input).size();
    if (work.byteCount <= 0 || work.byteCount > (MaxPixels * 4) + (qint64{1024} * 1024)) {
        work.failure = clipboard
            ? QCoreApplication::translate("mr::ImportRecordsController", "无法保存剪贴板图片副本。")
            // Named explicitly: after the other branch's translate() lupdate files a bare tr() here
            // under a context the running code never asks for.
            : QCoreApplication::translate("mr::OfflineOcrEngine",
                  "无法读取图片或保存识别用的副本：%1。请重新保存图片，并检查临时目录是否可写。").arg(source.fileName());
        return;
    }
    if (clipboard) {
        if (work.byteCount > MaxInputBytes)
            work.failure = tr("图片无法读取或超过限制（20 MiB、5000 万像素）：%1").arg(source.fileName());
        else if (!QFile::copy(input, work.source))
            work.failure = QCoreApplication::translate("mr::ImportRecordsController", "无法保存剪贴板图片副本。");
    }
    work.outputFile = work.directory->filePath(QStringLiteral("recognized.tsv"));
}

void OfflineOcrEngine::launchProcess()
{
    const bool retry = !m_work->retryInput.isEmpty();
    const QString input = retry ? m_work->retryInput : OcrImageSnapshot::pngPath(*m_work->directory);
    if (!retry)
        m_work->elapsed.start();
    const qint64 remaining = m_timeoutMs - m_work->elapsed.elapsed();
    if (retry && remaining <= 0) {
        finishImage();
        return;
    }
    m_timeout.start(static_cast<int>(std::max<qint64>(1, remaining)));
    m_diagnostics.clear();
    auto *process = new QProcess(this);
    m_process = process;
    const quint64 generation = m_generation;
#ifdef Q_OS_WIN
    process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *arguments) {
        arguments->flags |= CREATE_NO_WINDOW;
    });
#endif
    process->setProcessEnvironment(workerEnvironment(QProcessEnvironment::systemEnvironment(), testEnvironmentNames()));
    process->setWorkingDirectory(workerDirectory());
    QString program = enginePath(m_applicationDirectory);
#ifdef Q_OS_WIN
    program = QDir::toNativeSeparators(QFileInfo(program).absoluteFilePath());
    // The frozen worker loads native dependencies below its executable root.
    // Keep that root extended even when it is shorter than MAX_PATH itself.
    if (!program.startsWith(QStringLiteral("\\\\?\\"))) {
        program = program.startsWith(QStringLiteral("\\\\"))
            ? QStringLiteral("\\\\?\\UNC\\") + program.mid(2)
            : QStringLiteral("\\\\?\\") + program;
    }
#endif
    process->setProgram(program);
    process->setArguments({QStringLiteral("--input"), input, QStringLiteral("--output"), m_work->outputFile,
                           QStringLiteral("--models"), modelsPath(m_applicationDirectory)});
    // Drain pipes without recording OCR text; diagnostic retention is bounded.
    connect(process, &QProcess::readyReadStandardError, this, [this, process, generation] {
        const QByteArray bytes = process->readAllStandardError();
        if (generation == m_generation && process == m_process && m_diagnostics.size() < 8192)
            m_diagnostics += bytes.left(8192 - m_diagnostics.size());
    });
    connect(process, &QProcess::readyReadStandardOutput, this, [process] { process->readAllStandardOutput(); });
    connect(process, &QProcess::errorOccurred, this, [this, process, generation](QProcess::ProcessError error) {
        if (generation == m_generation && process == m_process && error == QProcess::FailedToStart)
            stopWithError(tr("本机图片识别组件无法启动。请重新选择截图以检查组件。"));
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, process, generation](int exitCode, QProcess::ExitStatus status) {
        if (generation == m_generation && process == m_process)
            processFinished(exitCode, status == QProcess::CrashExit);
    });
    auto *outputCheck = new QTimer(process);
    outputCheck->setInterval(250);
    connect(outputCheck, &QTimer::timeout, this, [this, process, generation] {
        if (generation == m_generation && process == m_process
            && (QFileInfo(m_work->outputFile).size() > MaxOutputBytes
                || QFileInfo(m_work->outputFile + QStringLiteral(".partial")).size() > MaxOutputBytes))
            stopWithError(tr("识别结果超过 8 MiB，已停止。请裁切图片，只保留记录区域后重试。"));
    });
    outputCheck->start();
    const QPointer<OfflineOcrEngine> guard(this);
    process->start();
    if (!guard.isNull() && generation == m_generation)
        Q_EMIT changed();
}

void OfflineOcrEngine::processFinished(int exitCode, bool crashed)
{
    m_timeout.stop();
    if (m_process) {
        m_process->disconnect(this);
        m_process->deleteLater();
        m_process = nullptr;
    }
    if (m_cancelled || !m_failure.isEmpty()) {
        settle();
        return;
    }
    if (!m_work->retryInput.isEmpty()) {
        if (crashed || exitCode != 0)
            finishImage();
        else
            runStep(applyReread, &OfflineOcrEngine::finishImage);
        return;
    }
    if (crashed || exitCode != 0) {
        stopWithError(recognitionFailure(m_work->source));
        return;
    }
    runStep(parseOutput, &OfflineOcrEngine::rereadOrFinish);
}

void OfflineOcrEngine::parseOutput(ImageWork &work)
{
    QFile output(work.outputFile);
    if (!output.open(QIODevice::ReadOnly) || output.size() > MaxOutputBytes) {
        work.failure = recognitionFailure(work.source);
        return;
    }
    work.tsv = output.read(MaxOutputBytes + 1);
    if (output.error() != QFileDevice::NoError) {
        work.failure = recognitionFailure(work.source);
        return;
    }
    output.close();
    QFile::remove(work.outputFile);
    if (work.tsv.size() > MaxOutputBytes) {
        work.failure = tr("识别结果过大，已停止。请裁切图片，只保留记录区域后重试。");
        return;
    }
    QString invalidTsv;
    if (work.parser) {
        // parseImage validates the TSV once, retaining both mobile and full-width web rows.
        const auto rows = work.parser->parseImage(work.image, work.tsv, work.source, &work.parseError,
                                                  &invalidTsv, &work.reread);
        if (!rows.isEmpty()) {
            work.batch = ScreenshotImportStaging::project(rows, work.parser->eligibleJobs());
            const QImage sheet = work.reread.sheet(work.image);
            if (!sheet.isNull()) {
                const QString path = work.directory->filePath(QStringLiteral("notes.png"));
                if (sheet.save(path, "PNG")) {
                    work.retrySize = sheet.size();
                    work.outputFile = work.directory->filePath(QStringLiteral("notes.tsv"));
                    work.retryInput = path;
                }
            }
        }
    } else {
        QList<screenshot::Line> lines;
        screenshot::readLines(work.tsv, work.image.size(), lines, invalidTsv);
    }
    work.image = {};
    if (!invalidTsv.isEmpty())
        work.failure = tr("图片识别结果无法读取。%1").arg(invalidTsv);
}

void OfflineOcrEngine::rereadOrFinish()
{
    if (m_work->retryInput.isEmpty())
        finishImage();
    else
        launchProcess();
}

void OfflineOcrEngine::applyReread(ImageWork &work)
{
    QFile output(work.outputFile);
    if (!output.open(QIODevice::ReadOnly) || output.size() > MaxOutputBytes)
        return;
    const auto tsv = output.read(MaxOutputBytes + 1);
    if (output.error() == QFileDevice::NoError && tsv.size() <= MaxOutputBytes) {
        auto candidates = work.batch.candidates;
        work.reread.apply(tsv, work.retrySize, candidates, work.batch.evidence);
        work.batch.candidates = std::move(candidates);
    }
}

void OfflineOcrEngine::finishImage()
{
    if (!m_work->retryInput.isEmpty()) {
        QFile::remove(m_work->retryInput);
        QFile::remove(m_work->outputFile);
        QFile::remove(m_work->outputFile + QStringLiteral(".partial"));
    }
    const quint64 generation = m_generation;
    auto work = std::move(m_work);
    ++m_index;
    const OcrImageSnapshot snapshot(std::move(work->directory), work->byteCount);
    const QPointer<OfflineOcrEngine> guard(this);
    Q_EMIT imageRecognized(work->source, work->tsv, snapshot);
    if (guard.isNull() || !m_busy || generation != m_generation)
        return;
    if (work->parser) {
        if (!work->batch.candidates.isEmpty())
            work->batch.snapshots.insert(work->source, snapshot);
        Q_EMIT imageParsed(work->batch, work->parseError);
    }
    if (guard.isNull() || !m_busy || generation != m_generation)
        return;
    Q_EMIT changed();
    if (!guard.isNull() && generation == m_generation)
        queueNext(generation);
}

void OfflineOcrEngine::settle()
{
    const quint64 terminalGeneration = ++m_generation;
    m_worker.clear();
    m_timeout.stop();
    if (m_process) {
        m_process->disconnect(this);
        m_process->deleteLater();
        m_process = nullptr;
    }
    m_work.reset();
    m_parser.reset();
    const bool complete = !m_cancelled && m_failure.isEmpty() && m_index == m_files.size();
    const QString failure = m_failure;
    m_busy = false;
    const QPointer<OfflineOcrEngine> guard(this);
    Q_EMIT changed();
    if (guard.isNull() || terminalGeneration != m_generation)
        return;
    if (!failure.isEmpty()) {
        Q_EMIT failed(failure);
        if (guard.isNull() || terminalGeneration != m_generation)
            return;
    }
    Q_EMIT finished(complete);
}

} // namespace mr
