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
// holds game text only (the names) and is bundled in every build; the PNGs come
// only with the game art (MR_BUNDLE_GAME_ICONS). A player's own icon file under
// %LOCALAPPDATA%\MentorRecorder\icons\ (the manifest's `file`) takes the bundled
// one's place, or stands in for it in a build without game art; a status with
// neither icon stays plain text.
//
// resources/status-terms.json (this project's own text, not game text) adds
// the shorthand players write for some statuses (易伤 for 受伤加重) and the
// groups of the reminder form's 插入状态 menu (owner, 2026-12-08).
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
    StatusCatalog(const QString &manifest, QString iconRoot, const QString &terms = {});

    /// The status names of a content language ("zh-Hans", "zh-Hant", "en" or "ja") whose icon
    /// is at hand, longest first: [{ name, source, ratio }], ratio being width / height. Empty
    /// for another language, or when the build has no game art. A status's shorthand counts as
    /// one of its names.
    QVariantList marks(const QString &language) const;

    /// The statuses of a content language for the 插入状态 menu, in the manifest's order:
    /// [{ key, group, name, aliases, source, ratio }], `name` the in-game name, `aliases` the
    /// shorthand also recognised, `source` the icon ("" when there is none at hand).
    QVariantList terms(const QString &language) const;

private:
    struct Status
    {
        QString key;                        // the manifest row's key: "vulnerability_up"
        QString group;                      // the 插入状态 menu group: "control", "damage", ...
        QHash<QString, QStringList> names; // content language -> in-game names
        QHash<QString, QStringList> aliases; // content language -> shorthand (status-terms.json)
        QStringList leftOut;                // names the manifest keeps out of matching
        QString file;                       // relative to the icon root: "statuses/icon_x.png"
        double ratio = 0.75;
    };

    void load(const QString &manifest);
    void loadTerms(const QString &terms);
    QString sourceFor(const QString &file) const;

    QString m_iconRoot;
    QList<Status> m_statuses;
    mutable QHash<QString, QVariantList> m_marks;
};

} // namespace mr
