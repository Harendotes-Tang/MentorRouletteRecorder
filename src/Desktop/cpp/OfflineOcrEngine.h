#pragma once

#include "ScreenshotImportStaging.h"

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QProcessEnvironment>
#include <QStringList>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>

#include <memory>

class QProcess;
class QImage;

namespace mr {
class ScreenshotImportParser;

/// Runs the verified local CPU neural OCR on owned PNG copies. Each image is processed
/// serially; cancellation/timeout kills the owned process before deleting its work.
class OfflineOcrEngine final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString currentFile READ currentFile NOTIFY changed)
    Q_PROPERTY(int completedImages READ completedImages NOTIFY changed)
    Q_PROPERTY(int totalImages READ totalImages NOTIFY changed)

public:
    static constexpr qint64 MaxInputBytes = 20LL * 1024 * 1024;
    static constexpr qint64 MaxPixels = 50LL * 1000 * 1000;
    static constexpr qint64 MaxOutputBytes = 8LL * 1024 * 1024;
    static constexpr int MaxImages = 20;
    static constexpr int DefaultTimeoutMs = 90 * 1000;

    explicit OfflineOcrEngine(QObject *parent = nullptr);
    ~OfflineOcrEngine() override;

    bool busy() const { return m_busy; }
    QString currentFile() const;
    int completedImages() const { return m_index; }
    int totalImages() const { return static_cast<int>(m_files.size()); }
    bool start(const QStringList &files);
    void cancel();

    /// An absolute alternate application root for isolated tests, never PATH.
    void setApplicationDirectoryForTesting(const QString &directory);
    void setTimeoutForTesting(int milliseconds);
    static QString enginePath(const QString &applicationDirectory);
    static QString modelsPath(const QString &applicationDirectory);
    static QString dependencyError(const QString &applicationDirectory);
    /// The worker's environment, built from \a parent: SystemRoot, SystemDrive, windir, TEMP and
    /// TMP as they are, PATH set to the system directory, the thread caps, and the variables
    /// named in \a alsoInherited (tests only) as they are. Nothing else of the user's environment
    /// reaches the worker (docs/privacy-boundary.md section 5.3).
    static QProcessEnvironment workerEnvironment(const QProcessEnvironment &parent,
                                                 const QStringList &alsoInherited = {});
    /// For test executables that stand in for the worker: the variables they need besides the
    /// allow-list (their Qt runtime on PATH, their MR_TEST_* switches). Process-wide.
    static void setInheritedEnvironmentForTesting(const QStringList &names);

Q_SIGNALS:
    void changed();
    /// A successful consumer may hold the worker's PNG as preview evidence. sourcePath is provenance.
    void imageRecognized(const QString &sourcePath, const QByteArray &tsv, const mr::OcrImageSnapshot &snapshot);
    /// Optional import consumer. A valid TSV can still have no usable records.
    void imageParsed(const mr::ScreenshotImportBatch &batch, const QString &error);
    void failed(const QString &message);
    void finished(bool complete);

private:
    friend class ImportRecordsController;
    struct ImageWork;
    static QString inputFileError(const QStringList &files);
    bool startInput(const QStringList &files, const QImage &clipboardImage,
                    std::unique_ptr<QTemporaryDir> clipboardDirectory, const QString &runtimeRoot);
    void startNext();
    void queueNext(quint64 generation);
    void runStep(void (*task)(ImageWork &), void (OfflineOcrEngine::*ready)());
    static void prepareInput(ImageWork &work);
    static void parseOutput(ImageWork &work);
    void launchProcess();
    void rereadOrFinish();
    static void applyReread(ImageWork &work);
    void finishImage();
    void stopWithError(const QString &message);
    void settle();
    void processFinished(int exitCode, bool crashed);

    QString m_applicationDirectory;
    QStringList m_files;
    QPointer<QProcess> m_process;
    QThreadPool m_worker;
    std::shared_ptr<ImageWork> m_work;
    std::shared_ptr<ScreenshotImportParser> m_parser;
    QTimer m_timeout;
    QString m_failure;
    QByteArray m_diagnostics;
    int m_timeoutMs = DefaultTimeoutMs;
    int m_index = 0;
    quint64 m_generation = 0;
    bool m_busy = false;
    bool m_cancelled = false;
};

} // namespace mr
