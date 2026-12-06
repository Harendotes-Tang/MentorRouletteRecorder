#pragma once

// ---------------------------------------------------------------------------
// Status-effect icons for reminder text. QML reaches it through
// DutyCommunityController::statusMarks.
//
// Built from :/resources/icons/statuses.json, written by
// tools/duty-data-generator/generate.py --status-icons: about fifty statuses that
// mechanic write-ups
// name (眩晕, 受伤加重, ...), each with its in-game name in every client
// language and one icon. The PNGs are extracted FINAL FANTASY XIV assets:
// (C) SQUARE ENIX CO., LTD. - see resources/icons/LICENSE-NOTE.md. The manifest
// is bundled with the icons (MR_BUNDLE_GAME_ICONS), so a build without game
// art shows reminders as plain text; in one with it, a player's own icon file
// under %LOCALAPPDATA%\MentorRecorder\icons\ takes the bundled one's place.
//
// Display only: where a reminder is shown, its status names get their icon in
// front (owner, 2026-12-06). The stored text never holds an icon, so copying a
// reminder or making a macro from it carries the plain text.
// ---------------------------------------------------------------------------

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVariantList>

namespace mr {

class StatusCatalog
{
public:
    StatusCatalog();
    /// Reads \a manifest (a ":/" or file path) and looks for icons below \a iconRoot, the
    /// directory the manifest's `file` paths are relative to; for tests.
    StatusCatalog(const QString &manifest, const QString &iconRoot);

    /// The status names of a content language ("zh-Hans", "zh-Hant", "en" or "ja") whose icon
    /// is at hand, longest first: [{ name, source, ratio }], ratio being width / height. Empty
    /// for another language, or when the build has no game art.
    QVariantList marks(const QString &language) const;

private:
    struct Status
    {
        QHash<QString, QStringList> names; // content language -> in-game names
        QString file;                       // relative to the icon root: "statuses/icon_x.png"
        double ratio = 0.75;
    };

    void load(const QString &manifest);
    QString sourceFor(const QString &file) const;

    QString m_iconRoot;
    QList<Status> m_statuses;
    mutable QHash<QString, QVariantList> m_marks;
};

} // namespace mr
