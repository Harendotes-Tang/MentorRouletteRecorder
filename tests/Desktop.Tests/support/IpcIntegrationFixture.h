// The Collector-launch helpers of the IpcIntegration suite: where the staged Collector lives and
// a synchronous await() over a BackendReply. Everything is in an anonymous namespace.
#pragma once

#include "IBackend.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QObject>
#include <QString>
#include <QVariantMap>

namespace {

/// Absolute path of the Collector next to the test binary, or an empty string.
QString collectorPath()
{
    for (const QString &directory :
         {QCoreApplication::applicationDirPath(),
          QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(
              QStringLiteral("../../src/Desktop"))}) {
        const QString candidate =
            QDir(directory).absoluteFilePath(QStringLiteral("MentorRecorder.Collector.exe"));
        if (QFileInfo::exists(candidate))
            return QDir::cleanPath(candidate);
    }
    return {};
}

/// Runs one request to completion and returns the reply's outcome.
struct Outcome {
    bool finished = false;
    bool ok = false;
    QVariantMap payload;
    QString code;
    QString message;
};

Outcome await(mr::BackendReply *reply, int timeoutMs = 15000)
{
    Outcome outcome;
    // Destroy the subscription before outcome leaves scope, including on timeout.
    QObject subscription;
    reply->whenDone(&subscription,
                     [&outcome](bool ok, const QVariantMap &payload, const QString &code,
                                const QString &message) {
                         outcome.finished = true;
                         outcome.ok = ok;
                         outcome.payload = payload;
                         outcome.code = code;
                         outcome.message = message;
                     });
    // QTRY_VERIFY cannot be used here: it returns from the enclosing function,
    // which is not void. The loop does the same job and lets the caller assert.
    QElapsedTimer elapsed;
    elapsed.start();
    while (!outcome.finished && elapsed.elapsed() < timeoutMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
    return outcome;
}

} // namespace
