#pragma once

#include <QMetaType>
#include <QString>
#include <QTemporaryDir>

#include <memory>
#include <utility>

namespace mr {

/// Owns one frozen OCR input. Copies share ownership of the same PNG until the last preview releases it.
class OcrImageSnapshot
{
public:
    OcrImageSnapshot() = default;

    QString path() const { return m_work ? pngPath(*m_work) : QString(); }
    qint64 byteCount() const { return m_byteCount; }

private:
    friend class OfflineOcrEngine;

    OcrImageSnapshot(std::unique_ptr<QTemporaryDir> work, qint64 byteCount)
        : m_work(std::move(work)), m_byteCount(byteCount)
    {
    }

    static QString pngPath(const QTemporaryDir &work) { return work.filePath(QStringLiteral("input.png")); }

    std::shared_ptr<QTemporaryDir> m_work;
    qint64 m_byteCount = 0;
};

} // namespace mr

Q_DECLARE_METATYPE(mr::OcrImageSnapshot)
