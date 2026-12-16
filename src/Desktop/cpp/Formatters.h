#pragma once

// ---------------------------------------------------------------------------
// Display formatting helpers, exposed to QML as the `Fmt` singleton.
//
// Every label is tr() text, translated when it is asked for. A QML binding
// that shows one and calls no qsTr() itself wraps it in Theme.live() so a
// language switch re-evaluates it (qml/Theme.qml).
//
// Two rules from the specs are enforced here and nowhere else:
//   * an undefined statistic (null) always renders as an em dash, never 0
//     (docs/statistics-definitions.md 14);
//   * timestamps travel as UTC ISO-8601 and are displayed in local time
//     (docs/architecture.md 4.6) - the 显示时区 in force (DisplayTimeZone.h),
//     which is the system zone unless the player chose another. Runtime.fmt is
//     re-announced when that zone changes, so bindings that format through it
//     re-render by themselves.
// ---------------------------------------------------------------------------

#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QVariant>

namespace mr {

class Formatters : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Fmt)
    QML_SINGLETON

public:
    explicit Formatters(QObject *parent = nullptr);

    /// The placeholder shown for every undefined value.
    Q_INVOKABLE static QString dash() { return QStringLiteral("—"); }

    // -- time ---------------------------------------------------------------
    /// First valid match, entry or end timestamp. Source-site dates are not play times.
    Q_INVOKABLE static QString playedAtUtc(const QVariantMap &run);
    /// When \a run was played, for a label: { text, source }. text is playedAtUtc() in local
    /// time; for an import without a play time it is the source site's recorded time -
    /// source_recorded_at_utc in local time, else the source's own source_recorded_at - and
    /// source is true. With \a withTime false text is the day ("yyyy-MM-dd"); the source's own
    /// text then gives the day the Collector sorts and filters it by (a date with -, / or .,
    /// whatever follows it), or nothing. text is "" when no time is known: the caller words
    /// that, and its own prefix for a source time. One rule for every page (review 2026-12-16 A).
    Q_INVOKABLE static QVariantMap runTime(const QVariantMap &run, bool withTime);
    /// "HH:mm:ss" in local time, or an em dash.
    Q_INVOKABLE static QString localTime(const QVariant &utcIso);
    /// "yyyy-MM-dd" in local time, or an em dash.
    Q_INVOKABLE static QString localDate(const QVariant &utcIso);
    /// "yyyy-MM-dd HH:mm:ss" in local time, or an em dash.
    Q_INVOKABLE static QString localDateTime(const QVariant &utcIso);
    /// "yyyy-MM-dd" plus the weekday in the interface language, for page headers.
    Q_INVOKABLE static QString dateWithWeekday(const QVariant &utcIso);
    /// \a utcIso in local time in Qt's \a format ("MM-dd HH:mm"); "" when it is
    /// not a time, so the caller picks its own placeholder.
    Q_INVOKABLE static QString localFormat(const QVariant &utcIso, const QString &format);
    /// Today as "yyyy-MM-dd" in local time.
    Q_INVOKABLE static QString todayLocal();
    /// Now as "HH:mm:ss" in local time.
    Q_INVOKABLE static QString nowLocalTime();
    /// The UTC instant (ISO-8601, milliseconds) that starts the local day
    /// \a date ("yyyy-MM-dd") names, or with \a endOfDay its last millisecond;
    /// "" for a blank or impossible date.
    Q_INVOKABLE static QString dayBoundaryUtc(const QString &date, bool endOfDay);
    /// "UTC+08:00": the local zone's offset at \a utcIso, or now when it is empty.
    Q_INVOKABLE static QString localUtcOffset(const QVariant &utcIso = {});
    /// "UTC+09:00": the operating system's own zone now, whatever is chosen.
    Q_INVOKABLE static QString systemUtcOffset();
    /// 显示时区 choices after 跟随系统: [{ value: "Asia/Taipei", text: "UTC+08:00 · Asia/Taipei" }],
    /// ordered by their offset now (DisplayTimeZone::curatedIds()).
    Q_INVOKABLE static QVariantList displayTimeZoneOptions();

    // -- numbers ------------------------------------------------------------
    /// "mm:ss", or "hh:mm:ss" past an hour. Negative and null give an em dash.
    Q_INVOKABLE static QString duration(const QVariant &milliseconds);
    /// A [0,1] ratio as a percentage with one decimal, or an em dash.
    Q_INVOKABLE static QString percent(const QVariant &ratio, int decimals = 1);
    /// An integer, or an em dash when null.
    Q_INVOKABLE static QString count(const QVariant &value);

    // -- game version -------------------------------------------------------
    /// The client version as a player reads it: the date part of a game build
    /// (2026.09.01.0000.0000 -> 2026.09.01). The trailing revision groups are
    /// wire detail no player needs. Null and empty give an em dash; a value
    /// this build cannot split is returned unchanged rather than hidden.
    Q_INVOKABLE static QString gameVersionLabel(const QVariant &build);
    /// CaptureStatus.npcap_version as shown: "v1.88" for a version number, and a
    /// value that does not start with a digit as it is - the Collector reports
    /// "libpcap 1.10.6" when it can read only the bundled library's version
    /// (audit 2026-10-03, OB8-D1). Null and empty give an empty string.
    Q_INVOKABLE static QString npcapVersionLabel(const QVariant &version);

    Q_INVOKABLE static QString regionLabel(const QString &code);

    // -- enums --------------------------------------------------------------
    /// Chinese label for a RunResult code.
    Q_INVOKABLE static QString resultLabel(const QString &code);
    /// True for an automatic run that has not ended: UNKNOWN, no end time, not pending review -
    /// the test docs/statistics-definitions.md section 0 uses. Such a run has no result yet.
    Q_INVOKABLE static bool runInProgress(const QVariantMap &run);
    /// The result column of a run: 进行中 while it is in flight, its RunResult label after.
    Q_INVOKABLE static QString runResultLabel(const QVariantMap &run);
    /// $defs/Run.joined_in_progress as a label: 中途加入 / 开局进入, and 未知 for null or a
    /// missing key (an older Collector), never a guess.
    Q_INVOKABLE static QString joinedInProgressLabel(const QVariant &value);
    /// Palette token name for a RunResult code, resolved by Theme.token().
    Q_INVOKABLE static QString resultColorToken(const QString &code);
    /// Tag variant name for a RunResult code (ink / accent / outline / neutral).
    Q_INVOKABLE static QString resultTagVariant(const QString &code);
    /// Chinese label for a RunSource code.
    Q_INVOKABLE static QString sourceLabel(const QString &code);
    /// Chinese label for a RunState code.
    Q_INVOKABLE static QString stateLabel(const QString &code);
    /// Chinese label for a DetectionConfidence code (高 / 中 / 低 / 无).
    Q_INVOKABLE static QString confidenceLabel(const QString &code);
    /// confidenceLabel for a run, except that a run still in progress has not been graded yet.
    Q_INVOKABLE static QString runConfidenceLabel(const QVariantMap &run);
    /// Chinese label for a Role code.
    Q_INVOKABLE static QString roleLabel(const QString &code);

    /// Plain-Chinese explanation of a $defs/CaptureStatus.last_error_code.
    /// Players are never shown the raw ERR_ token as the explanation; an
    /// unknown code falls back to a generic sentence and the caller decides
    /// whether to trail the raw token for a maintainer.
    Q_INVOKABLE static QString captureErrorLabel(const QString &code);
    /// True when \a code is one this build can explain in Chinese.
    Q_INVOKABLE static bool captureErrorKnown(const QString &code);

    /// Chinese name of a $defs/CaptureStatus.last_valid_event_kind
    /// (DUTY_RESULT = 副本结算). Empty for null and for a token this build does
    /// not know: the contract says to read an unknown kind as "some event", so
    /// the capture page then shows the time alone.
    Q_INVOKABLE static QString eventKindLabel(const QString &code);
    /// Plain-Chinese sentence for a $defs/ParserErrorEntry.code. It never
    /// repeats the Collector's own message, which names opcodes in hex; an
    /// unknown code gets a generic sentence.
    Q_INVOKABLE static QString parserErrorLabel(const QString &code);

    // -- paths and audit ----------------------------------------------------
    /// The same folding the Collector applies before a path reaches a log file
    /// (docs/privacy-boundary.md section 5): the user's profile directory
    /// becomes %USERPROFILE%. Applied to every path this UI *renders*; the
    /// unfolded value is kept only for QDesktopServices::openUrl.
    Q_INVOKABLE static QString foldUserPath(const QString &path);
    /// Chinese label for a $defs/RunRevisionChange.field name, or the raw
    /// field when it is one this build does not know.
    Q_INVOKABLE static QString fieldLabel(const QString &field);
    /// One old_value / new_value as text. JSON null renders as 空, never as an
    /// empty cell that could be mistaken for "unchanged".
    Q_INVOKABLE static QString revisionValue(const QVariant &value);
    /// True for a revision field a player reads in 修正历史; identifiers and
    /// bookkeeping (run_id, content_id, protocol_profile_id …) and any field
    /// this build does not know are maintainer material.
    Q_INVOKABLE static bool revisionFieldVisible(const QString &field);
    /// revisionValue() in the player's words for \a field: result, role,
    /// source and confidence by their Chinese labels, a duration as mm:ss.
    Q_INVOKABLE static QString revisionFieldValue(const QString &field, const QVariant &value);
    /// Chinese label for a $defs/RunRevision.change_kind.
    Q_INVOKABLE static QString changeKindLabel(const QString &code);
    /// Chinese label for a $defs/RunRevision.actor (USER / SYSTEM).
    Q_INVOKABLE static QString revisionActorLabel(const QString &code);
    /// Chinese name of a $defs/RunEventEntry.event_type, for every type the
    /// Collector writes to a run's trail; 其他事件 for one this build does not know.
    Q_INVOKABLE static QString runEventLabel(const QString &code);
    /// Chinese description of GetStatus.oodle_mode.
    Q_INVOKABLE static QString oodleModeLabel(const QString &code);

    // -- Collector sentences (contracts/collector-texts.md) -----------------
    /// A sentence the Collector wrote, in the interface language: \a ref is
    /// the `*_ref` TextRef, \a chinese the field it accompanies, shown when
    /// \a ref cannot be rendered. Wrap the binding in Theme.live().
    Q_INVOKABLE static QString collectorText(const QVariant &ref, const QString &chinese);

private:
    static QString formatRegion(const QString &code, bool showCode);
    static QDateTime parse(const QVariant &utcIso);
};

} // namespace mr
