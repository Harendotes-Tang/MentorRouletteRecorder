#pragma once

#include "OcrImageSnapshot.h"

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QSize>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>

#include <memory>

class QProcess;

namespace mr {

/// Runs only the packaged CPU neural OCR on owned PNG copies. Each image is processed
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

Q_SIGNALS:
    void changed();
    /// A successful consumer may hold the worker's PNG as preview evidence. sourcePath is provenance.
    void imageRecognized(const QString &sourcePath, const QByteArray &tsv, const mr::OcrImageSnapshot &snapshot);
    void failed(const QString &message);
    void finished(bool complete);

private:
    void startNext();
    void queueNext(quint64 generation);
    void launchProcess(const QString &input);
    void finishImage(const QByteArray &tsv);
    void stopWithError(const QString &message);
    void settle();
    void processFinished(int exitCode, bool crashed);

    QString m_applicationDirectory;
    QStringList m_files;
    QPointer<QProcess> m_process;
    std::unique_ptr<QTemporaryDir> m_work;
    QTimer m_timeout;
    QString m_outputFile;
    QSize m_imageSize;
    QString m_failure;
    QByteArray m_diagnostics;
    int m_timeoutMs = DefaultTimeoutMs;
    int m_index = 0;
    quint64 m_generation = 0;
    bool m_busy = false;
    bool m_cancelled = false;
};

} // namespace mr
