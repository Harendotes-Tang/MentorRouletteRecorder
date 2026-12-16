#pragma once

// ---------------------------------------------------------------------------
// Where a game icon comes from, for JobCatalog, RoleCatalog and StatusCatalog:
// a PNG the player extracted into %LOCALAPPDATA%\MentorRecorder\icons\<relative>,
// then the copy a personal build carries under its icon root
// (MR_BUNDLE_GAME_ICONS), else nothing - the QML components draw a text badge
// then. Distributed builds carry no game art (resources/icons/LICENSE-NOTE.md).
// One rule for all three, so a manifest path is held to the same checks
// wherever it is read (review 2026-12-16, C).
// ---------------------------------------------------------------------------

#include <QDir>
#include <QFile>
#include <QLatin1StringView>
#include <QString>
#include <QUrl>

namespace mr::icon_source {

/// The icon root a personal build carries in its resources.
inline constexpr QLatin1StringView kBundledRoot(":/resources/icons");

/// True when \a relative stays inside the icon directory: not empty, no "..", no
/// drive or scheme (':'), no leading separator, and written plainly - QDir::cleanPath
/// leaves it as it is, so no "./", no "//" and no backslash.
inline bool isContainedRelativePath(const QString &relative)
{
    if (relative.isEmpty() || relative.contains(QLatin1String("..")) || relative.startsWith(QLatin1Char('/'))
        || relative.startsWith(QLatin1Char('\\')) || relative.contains(QLatin1Char(':')))
        return false;
    return QDir::cleanPath(relative) == relative;
}

/// The URL of icon \a relative: the player's own copy (file:), else the one under
/// \a bundledRoot (qrc: for a ":/" root, file: otherwise), else "". "" as well for a
/// path isContainedRelativePath() refuses.
inline QString sourceUrl(const QString &relative, const QString &bundledRoot = QString(kBundledRoot))
{
    if (!isContainedRelativePath(relative))
        return {};
    const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
    if (!localAppData.isEmpty()) {
        const QString user = QDir(localAppData).filePath(QStringLiteral("MentorRecorder/icons/") + relative);
        if (QFile::exists(user))
            return QUrl::fromLocalFile(user).toString();
    }
    const QString bundled = bundledRoot + QLatin1Char('/') + relative;
    if (!QFile::exists(bundled))
        return {};
    return bundled.startsWith(QLatin1Char(':')) ? QStringLiteral("qrc") + bundled
                                                : QUrl::fromLocalFile(bundled).toString();
}

} // namespace mr::icon_source
