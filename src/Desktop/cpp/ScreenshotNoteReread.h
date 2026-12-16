#pragma once

#include "ScreenshotOcrText.h"

#include <QImage>
#include <QJsonArray>
#include <QVariantList>

namespace mr::screenshot {

/// Only physical lines already attributed to a note may participate in a second pass.
class NoteReread final
{
public:
    void add(const QImage &image, const QRect &card, const QList<Word> &lines, const QString &body);
    QImage sheet(const QImage &image) const;
    void apply(const QByteArray &tsv, const QSize &size, QJsonArray &candidates, const QVariantList &evidence) const;

private:
    struct Sample {
        QRect crop;
        int cardTop = 0;
        qsizetype offset = 0;
        QString original;
        bool weak = false;
        int priority = 0;
    };
    QList<Sample> m_samples;
};

/// One physical line, before any joining of automatic wraps.
Word noteLine(const QList<Word> &words, const QString &text);

} // namespace mr::screenshot
