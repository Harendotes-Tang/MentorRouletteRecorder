#include "BundledFonts.h"

#include <QDebug>
#include <QFontDatabase>
#include <QResource>
#include <QString>

namespace mr {

bool registerBundledFonts()
{
    bool loaded = true;
    for (const char *path : {":/resources/fonts/Cinzel-Regular.ttf",
                             ":/resources/fonts/Cinzel-Bold.ttf",
                             ":/resources/fonts/IBMPlexMono-Medium.ttf",
                             ":/resources/fonts/IBMPlexMono-SemiBold.ttf",
                             ":/resources/fonts/NotoSerifSC-Regular.otf",
                             ":/resources/fonts/NotoSerifSC-Bold.otf",
                             ":/resources/fonts/NotoSansSC-Regular.otf"}) {
        // The embedded resources live for the process. Let Qt keep a view of
        // uncompressed font bytes instead of reading each face into a heap buffer.
        const auto bytes = QResource(QString::fromLatin1(path)).uncompressedData();
        if (bytes.isEmpty() || QFontDatabase::addApplicationFontFromData(bytes) < 0) {
            qWarning("Cannot register bundled font %s", path);
            loaded = false;
        }
    }
    return loaded;
}

} // namespace mr
