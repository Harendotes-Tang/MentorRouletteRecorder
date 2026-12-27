#include "OcrComponentJob.h"
#include "CollectorProcess.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPointer>
#include <QTimer>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace mr {

OcrComponentJob::OcrComponentJob(QObject *parent) : QObject(parent) {}

OcrComponentJob::~OcrComponentJob()
{
    cancel();
    // A dialog closing is asynchronous. Only destruction of the job itself
    // waits briefly for any cancelled children to finish their cleanup.
    QDeadlineTimer grace(3000);
    const auto children = findChildren<QProcess *>(Qt::FindDirectChildrenOnly);
    for (auto *child : children) {
        if (child->state() != QProcess::NotRunning && !child->waitForFinished(static_cast<int>(grace.remainingTime())))
            child->kill();
    }
}

void OcrComponentJob::start(const QString &action, const QString &file)
{
    cancel();
    auto *child = new QProcess(this);
    m_child = child;
    m_result = {};
    const auto executable = CollectorProcess::resolveDefaultExecutable();
    auto environment = CollectorProcess::childEnvironment(build::thisBuild(),
        CollectorProcess::collectorDataDirectory(), QProcessEnvironment::systemEnvironment());
    environment.remove(QString::fromLatin1(CollectorProcess::CommunityActionsTokenVariable));
    environment.insert(QStringLiteral("MR_OCR_SUPERVISED"), QStringLiteral("1"));
    child->setProcessEnvironment(environment);
    child->setWorkingDirectory(QFileInfo(executable).absolutePath());
    child->setStandardErrorFile(QProcess::nullDevice());
#ifdef Q_OS_WIN
    child->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#endif
    connect(child, &QProcess::readyReadStandardOutput, this, [this, child] { readMessages(child); });
    connect(child, &QProcess::errorOccurred, this, [this, child](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finish(child, false);
    });
    connect(child, &QProcess::finished, this,
            [guard = QPointer<OcrComponentJob>(this), child](int code, QProcess::ExitStatus status) {
        if (guard)
            guard->readMessages(child);
        // A progress handler can destroy the job while draining the final messages.
        if (guard)
            guard->finish(child, status == QProcess::NormalExit && code == 0);
    });
    QStringList args{QStringLiteral("--ocr-component"), action};
    if (action == QLatin1String("import"))
        args.append(file);
    const bool download = action == QLatin1String("github") || action == QLatin1String("gitcode");
    // Includes start-up, transfer and hashing. Collector also bounds idle reads.
    auto *timeout = new QTimer(child);
    timeout->setSingleShot(true);
    connect(timeout, &QTimer::timeout, this, [this, child] {
        if (child == m_child) {
            cancel();
            Q_EMIT failed(QStringLiteral("timeout"));
        }
    });
    timeout->start(download ? 32 * 60 * 1000 : 120 * 1000);
    child->start(executable, args);
}

void OcrComponentJob::readMessages(QProcess *child)
{
    constexpr qint64 maxLine = 64LL * 1024;
    const QPointer<OcrComponentJob> guard(this);
    while (!guard.isNull() && child == m_child && child->canReadLine()) {
        const QByteArray line = child->readLine(maxLine);
        const auto message = QJsonDocument::fromJson(line).object();
        const QString state = message.value(QStringLiteral("state")).toString();
        if (!line.endsWith('\n') || !m_result.isEmpty() || state.isEmpty()) {
            m_result = {{QStringLiteral("state"), QStringLiteral("invalid")}};
            child->kill();
            return;
        }
        if (state == QLatin1String("downloading"))
            Q_EMIT progress(message.value(QStringLiteral("bytes")).toInteger(),
                            message.value(QStringLiteral("total")).toInteger());
        else if (state == QLatin1String("verifying"))
            Q_EMIT verifying();
        else
            m_result = message;
    }
    if (!guard.isNull() && child == m_child && child->bytesAvailable() >= maxLine)
        child->kill();
}

void OcrComponentJob::finish(QProcess *child, bool success)
{
    if (m_child != child)
        return;
    m_child = nullptr;
    child->disconnect(this);
    child->deleteLater();
    const auto state = m_result.value(QStringLiteral("state")).toString();
    const auto root = QDir::fromNativeSeparators(m_result.value(QStringLiteral("root")).toString());
    if (success && !child->bytesAvailable() && state == QLatin1String("ready") && QDir::isAbsolutePath(root))
        Q_EMIT ready(root);
    else if (success && state == QLatin1String("missing"))
        Q_EMIT missing();
    else
        Q_EMIT failed(m_result.value(QStringLiteral("code")).toString(QStringLiteral("unavailable")));
}

void OcrComponentJob::cancel()
{
    auto *child = m_child;
    if (!child)
        return;
    m_child = nullptr;
    child->disconnect(this);
    if (child->state() == QProcess::NotRunning) {
        child->deleteLater();
        return;
    }
    // Let the owner remove its partial ZIP and staging files. Late signals
    // must not start recognition after the dialog closed or the user retried.
    connect(child, &QProcess::finished, child, &QObject::deleteLater);
    child->write("cancel\n");
    child->closeWriteChannel();
    QTimer::singleShot(3000, child, &QProcess::kill);
}

} // namespace mr
