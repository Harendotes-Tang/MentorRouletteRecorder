// The run id and the store on a temp root that the NoteImageStore and NoteImageWizard suites share.
// Everything is in an anonymous namespace: each suite gets its own copy inside its test executable.
#pragma once

#include "NoteImageStore.h"

#include <QColor>
#include <QDir>
#include <QImage>
#include <QString>
#include <QTemporaryDir>

namespace {

const QString &kRunId()
{
    static const QString value = QStringLiteral("0d3f6c2a-9b1e-4c7d-8a5f-1234567890ab");
    return value;
}

/// A real, decodable image at \a path; the format follows the suffix.
bool writeImage(const QString &path, const QColor &color = Qt::red)
{
    QImage image(24, 16, QImage::Format_RGB32);
    image.fill(color);
    return image.save(path);
}

/// One temp root for the store and one for the player's "pictures".
struct StoreFixture {
    QTemporaryDir root;
    QTemporaryDir pictures;
    mr::NoteImageStore store{root.path()};

    QString picture(const QString &name, const QColor &color = Qt::red) const
    {
        QString path = QDir(pictures.path()).absoluteFilePath(name);
        if (!writeImage(path, color))
            return {};
        return path;
    }

    QString runDir() const { return store.runDirectory(kRunId()); }
};

} // namespace
