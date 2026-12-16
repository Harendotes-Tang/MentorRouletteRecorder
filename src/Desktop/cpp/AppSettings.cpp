#include "AppSettings.h"

#include "BuildFlavour.h"
#include "DisplayTimeZone.h"

#include <QCoreApplication>
#include <QDate>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <algorithm>
#include <limits>
#include <utility>

namespace {

constexpr int kDefaultUiScale = 100;

#ifdef Q_OS_WIN
constexpr char kRunKey[] = "HKEY_CURRENT_USER\\Software\\Microsoft\\Windows"
                           "\\CurrentVersion\\Run";
constexpr char kRunValue[] = "MentorRecorder";
// Positional, never an option: see AppSettings::autostartArgument().
constexpr char kAutostartArgument[] = "autostart";
#endif

/// The folder a test run keeps its settings in under the test root, or empty for none.
/// Each CTest entry names its own (MR_TEST_SETTINGS_SCOPE, tests/Desktop.Tests/CMakeLists.txt),
/// so runs side by side never read each other's desktop.ini. Only a plain folder name counts,
/// and only in test mode: the player's own settings never move.
QString testRunScope()
{
    if (!QStandardPaths::isTestModeEnabled())
        return {};
    QString scope = qEnvironmentVariable("MR_TEST_SETTINGS_SCOPE");
    static const QRegularExpression plainName(QStringLiteral("^[A-Za-z0-9_][A-Za-z0-9_.-]{0,119}$"));
    if (!plainName.match(scope).hasMatch() || scope.contains(QStringLiteral("..")))
        return {};
    return scope;
}

QString settingsDirectory()
{
    // QStandardPaths::AppLocalDataLocation depends on the application name;
    // the path is pinned here so it is the same for the app and the tests.
    // The folder is the flavour's own (MentorRecorder, or MentorRecorder-dev for
    // a development build), so a development build never reads or rewrites the
    // installed software's settings (BuildFlavour.h).
    const QString base =
        QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QString scope = testRunScope();
    const QString folder = mr::build::dataFolderName();
    return QDir(base).absoluteFilePath(scope.isEmpty() ? folder : scope + QLatin1Char('/') + folder);
}

// The five announcement lines as shipped, in Simplified Chinese; the other
// interface languages read their own default through the translation, so a
// player who never edits a template hears it in the interface language.
struct TemplateDefault
{
    const char *leaf;
    const char *text;
};
const TemplateDefault kTemplateDefaults[] = {
    {.leaf = "tpl_matched", .text = QT_TRANSLATE_NOOP("mr::AppSettings", "指导者任务匹配成功")},
    {.leaf = "tpl_entered", .text = QT_TRANSLATE_NOOP("mr::AppSettings", "进入 {duty}")},
    {.leaf = "tpl_completed", .text = QT_TRANSLATE_NOOP("mr::AppSettings", "导随完成，当前 {progress} 次，剩余 {remaining}")},
    {.leaf = "tpl_finished", .text = QT_TRANSLATE_NOOP("mr::AppSettings", "导随结束，请确认是否通关，已确认 {progress} 次")},
    {.leaf = "tpl_aborted", .text = QT_TRANSLATE_NOOP("mr::AppSettings", "导随异常结束")},
};

QString templateDefault(const char *leaf)
{
    for (const TemplateDefault &entry : kTemplateDefaults) {
        if (qstrcmp(entry.leaf, leaf) == 0)
            return QCoreApplication::translate("mr::AppSettings", entry.text);
    }
    return {};
}

int clampScale(int percent)
{
    for (int allowed : {100, 125, 150, 175}) {
        if (percent == allowed)
            return percent;
    }
    return kDefaultUiScale;
}

} // namespace

namespace mr {

QString AppSettings::filePath()
{
    return QDir(settingsDirectory()).absoluteFilePath(QStringLiteral("desktop.ini"));
}

QString AppSettings::instanceFilePath() const
{
    return QFileInfo(m_settings.fileName()).absoluteFilePath();
}

bool AppSettings::isHarnessRun(bool screenshotMode, const QString &backend)
{
    return screenshotMode || backend == QLatin1String("mock");
}

AppSettings::AppSettings(QObject *parent)
    : AppSettings(filePath(), parent)
{
}

AppSettings::AppSettings(const QString &iniPath, QObject *parent)
    : AppSettings(iniPath, build::thisBuild(), parent)
{
}

AppSettings::AppSettings(const QString &iniPath, build::Flavour flavour, QObject *parent)
    : QObject(parent)
    , m_settings(iniPath, QSettings::IniFormat)
    , m_flavour(flavour)
{
    QDir().mkpath(QFileInfo(iniPath).absolutePath());
    // A file Qt could not read in full is copied aside before anything is written
    // back over it: the next save keeps only what was read.
    if (m_settings.status() == QSettings::FormatError) {
        const QString unreadable = m_settings.fileName();
        const QString copy = unreadable + QStringLiteral(".unreadable-")
                             + QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMddHHmmss"));
        if (QFile::copy(unreadable, copy))
            qWarning().noquote() << "settings file could not be read in full; kept a copy at" << copy;
        else
            qWarning().noquote() << "settings file could not be read in full, nor copied to" << copy;
    }
    // A 显示时区 Qt does not know (an edited file, a zone retired from the
    // machine's database) is the system's, and is not kept as a choice.
    const QString zoneKey = QStringLiteral("general/displayTimeZone");
    if (m_settings.contains(zoneKey) && displayTimeZone().isEmpty())
        m_settings.remove(zoneKey);
}

void AppSettings::persist()
{
    // QSettings keeps the first error it met for the rest of the session and has no
    // result per sync(). So a save failed when this sync() turned a clean status into
    // AccessError, or when the file (before it exists, its folder) cannot be written.
    // FormatError is about reading: a file that could not be read in full at start-up
    // was copied aside then (constructor), and its saves still reach the disk.
    // Not caught: a write refused while the file stays writable (another program
    // holding it, say) once QSettings already holds an error from earlier.
    const QSettings::Status before = m_settings.status();
    m_settings.sync();
    const bool refusedNow = before == QSettings::NoError && m_settings.status() == QSettings::AccessError;
    const QFileInfo file(m_settings.fileName());
    const bool writable = file.exists() ? file.isWritable() : QFileInfo(file.absolutePath()).isWritable();
    if (!refusedNow && writable) {
        m_saveFailureReported = false;
        return;
    }
    // Said once while it lasts; a save that gets through makes the next failure news again.
    if (std::exchange(m_saveFailureReported, true))
        return;
    qWarning().noquote() << "settings could not be saved to" << m_settings.fileName()
                         << "status" << static_cast<int>(m_settings.status()) << "writable" << writable;
    Q_EMIT saveFailed();
}

bool AppSettings::hasRawOption(const QStringList &arguments, const QString &name)
{
    const QString attached = name + QLatin1Char('=');
    for (qsizetype index = 1; index < arguments.size(); ++index) {
        const QString &argument = arguments.at(index);
        if (argument == name || argument.startsWith(attached))
            return true;
    }
    return false;
}

QRect AppSettings::statisticsOverlayGeometry() const
{
    return m_settings.value(QStringLiteral("statistics_overlay/geometry")).toRect();
}

bool AppSettings::dungeonCategoryChartVisible() const
{
    return m_settings.value(QStringLiteral("dungeon_charts/category_visible"), true).toBool();
}

void AppSettings::setDungeonCategoryChartVisible(bool visible)
{
    if (dungeonCategoryChartVisible() == visible)
        return;
    m_settings.setValue(QStringLiteral("dungeon_charts/category_visible"), visible);
    Q_EMIT dungeonChartsChanged();
}

bool AppSettings::dungeonSpecialChartVisible() const
{
    return m_settings.value(QStringLiteral("dungeon_charts/special_visible"), true).toBool();
}

void AppSettings::setDungeonSpecialChartVisible(bool visible)
{
    if (dungeonSpecialChartVisible() == visible)
        return;
    m_settings.setValue(QStringLiteral("dungeon_charts/special_visible"), visible);
    Q_EMIT dungeonChartsChanged();
}

QStringList AppSettings::dungeonCategoryHiddenBuckets() const
{
    return m_settings.value(QStringLiteral("dungeon_charts/category_hidden")).toStringList();
}

QStringList AppSettings::dungeonSpecialHiddenBuckets() const
{
    return m_settings.value(QStringLiteral("dungeon_charts/special_hidden")).toStringList();
}

namespace {
QStringList normalizedBucketKeys(const QStringList &keys)
{
    QStringList normalized;
    for (const QString &key : keys) {
        const QString trimmed = key.trimmed();
        if (!trimmed.isEmpty() && !normalized.contains(trimmed))
            normalized.append(trimmed);
    }
    normalized.sort();
    return normalized;
}
} // namespace

void AppSettings::setDungeonCategoryHiddenBuckets(const QStringList &keys)
{
    const QStringList normalized = normalizedBucketKeys(keys);
    if (dungeonCategoryHiddenBuckets() == normalized)
        return;
    m_settings.setValue(QStringLiteral("dungeon_charts/category_hidden"), normalized);
    Q_EMIT dungeonChartsChanged();
}

void AppSettings::setDungeonSpecialHiddenBuckets(const QStringList &keys)
{
    const QStringList normalized = normalizedBucketKeys(keys);
    if (dungeonSpecialHiddenBuckets() == normalized)
        return;
    m_settings.setValue(QStringLiteral("dungeon_charts/special_hidden"), normalized);
    Q_EMIT dungeonChartsChanged();
}

QVariantMap AppSettings::dutyCommunityView() const
{
    const QByteArray stored = m_settings.value(QStringLiteral("duty_community/view")).toString().toUtf8();
    return QJsonDocument::fromJson(stored).object().toVariantMap();
}

void AppSettings::setDutyCommunityView(const QVariantMap &view)
{
    if (dutyCommunityView() == view)
        return;
    m_settings.setValue(QStringLiteral("duty_community/view"),
                        QString::fromUtf8(QJsonDocument(QJsonObject::fromVariantMap(view)).toJson(QJsonDocument::Compact)));
    Q_EMIT dutyCommunityViewChanged();
}

void AppSettings::resetDungeonCharts()
{
    m_settings.remove(QStringLiteral("dungeon_charts"));
    Q_EMIT dungeonChartsChanged();
}
void AppSettings::setStatisticsOverlayGeometry(QRect geometry)
{
    m_settings.setValue(QStringLiteral("statistics_overlay/geometry"), geometry);
}
double AppSettings::statisticsOverlayOpacity() const
{
    // NaN when absent or unreadable: the overlay controller supplies the default.
    bool ok = false;
    const double opacity = m_settings.value(QStringLiteral("statistics_overlay/opacity")).toDouble(&ok);
    return ok ? opacity : std::numeric_limits<double>::quiet_NaN();
}
void AppSettings::setStatisticsOverlayOpacity(double opacity)
{
    m_settings.setValue(QStringLiteral("statistics_overlay/opacity"), opacity);
}
QStringList AppSettings::statisticsOverlayModules(const QStringList &fallback) const
{
    return m_settings.value(QStringLiteral("statistics_overlay/modules"), fallback).toStringList();
}
void AppSettings::setStatisticsOverlayModules(const QStringList &modules)
{
    m_settings.setValue(QStringLiteral("statistics_overlay/modules"), modules);
}
QStringList AppSettings::statisticsOverlayModuleOrder(const QStringList &fallback) const
{
    return m_settings.value(QStringLiteral("statistics_overlay/module_order"), fallback).toStringList();
}
void AppSettings::setStatisticsOverlayModuleOrder(const QStringList &order)
{
    m_settings.setValue(QStringLiteral("statistics_overlay/module_order"), order);
}
QString AppSettings::statisticsOverlayForm() const
{
    return m_settings.value(QStringLiteral("statistics_overlay/form")).toString();
}
void AppSettings::setStatisticsOverlayForm(const QString &form)
{
    m_settings.setValue(QStringLiteral("statistics_overlay/form"), form);
}
bool AppSettings::statisticsOverlayLabels() const
{
    return m_settings.value(QStringLiteral("statistics_overlay/labels"), false).toBool();
}
void AppSettings::setStatisticsOverlayLabels(bool labels)
{
    m_settings.setValue(QStringLiteral("statistics_overlay/labels"), labels);
}
QString AppSettings::statisticsOverlayAttemptPeriod() const
{
    return m_settings.value(QStringLiteral("statistics_overlay/attempt_period"), QStringLiteral("all")).toString();
}
void AppSettings::setStatisticsOverlayAttemptPeriod(const QString &period)
{
    m_settings.setValue(QStringLiteral("statistics_overlay/attempt_period"), period);
}
int AppSettings::statisticsOverlayModuleVersion() const
{
    return m_settings.value(QStringLiteral("statistics_overlay/module_version"), 0).toInt();
}
void AppSettings::setStatisticsOverlayModuleVersion(int version)
{
    m_settings.setValue(QStringLiteral("statistics_overlay/module_version"), version);
}

QStringList AppSettings::historyColumnOrder() const
{
    return m_settings.value(QStringLiteral("history/column_order")).toStringList();
}
void AppSettings::setHistoryColumnOrder(const QStringList &order)
{
    if (order.isEmpty())
        m_settings.remove(QStringLiteral("history/column_order"));
    else
        m_settings.setValue(QStringLiteral("history/column_order"), order);
}
QStringList AppSettings::historyHiddenColumns() const
{
    return m_settings.value(QStringLiteral("history/hidden_columns")).toStringList();
}
void AppSettings::setHistoryHiddenColumns(const QStringList &keys)
{
    if (keys.isEmpty())
        m_settings.remove(QStringLiteral("history/hidden_columns"));
    else
        m_settings.setValue(QStringLiteral("history/hidden_columns"), keys);
}
QVariantMap AppSettings::historyColumnWidths() const
{
    // allKeys() is const; beginGroup() is not.
    const QString prefix = QStringLiteral("history/column_width/");
    QVariantMap widths;
    const QStringList keys = m_settings.allKeys();
    for (const QString &key : keys)
        if (key.startsWith(prefix))
            widths.insert(key.mid(prefix.size()), m_settings.value(key));
    return widths;
}
void AppSettings::setHistoryColumnWidths(const QVariantMap &widths)
{
    // Removing the group drops every column's width; the given ones are written back.
    m_settings.remove(QStringLiteral("history/column_width"));
    for (auto it = widths.cbegin(); it != widths.cend(); ++it)
        m_settings.setValue(QStringLiteral("history/column_width/") + it.key(), it.value().toInt());
}

QString AppSettings::themeMode() const
{
    QString mode =
        m_settings.value(QStringLiteral("ui/theme"), QStringLiteral("system")).toString();
    if (mode == QLatin1String("dark") || mode == QLatin1String("light"))
        return mode;
    return QStringLiteral("system");
}

QString AppSettings::shareGameIdentity() const
{
    return m_settings.value(QStringLiteral("share/game_identity")).toString();
}

void AppSettings::setShareGameIdentity(const QString &identity)
{
    const QString trimmed = identity.trimmed();
    if (shareGameIdentity() == trimmed)
        return;
    m_settings.setValue(QStringLiteral("share/game_identity"), trimmed);
    persist();
    Q_EMIT sharingChanged();
}

void AppSettings::setThemeMode(const QString &mode)
{
    m_settings.setValue(QStringLiteral("ui/theme"), mode);
}

int AppSettings::uiScale() const
{
    return clampScale(m_settings.value(QStringLiteral("ui/scale"), kDefaultUiScale).toInt());
}

void AppSettings::setUiScale(int percent)
{
    m_settings.setValue(QStringLiteral("ui/scale"), clampScale(percent));
}

bool AppSettings::firstRunCompleted() const
{
    return m_settings.value(QStringLiteral("ui/first_run_completed"), false).toBool();
}

QString AppSettings::releaseNotesSeenVersion() const
{
    return m_settings.value(QStringLiteral("ui/release_notes_seen_version")).toString();
}

void AppSettings::setReleaseNotesSeenVersion(const QString &version)
{
    m_settings.setValue(QStringLiteral("ui/release_notes_seen_version"), version);
    persist();
}

void AppSettings::setFirstRunCompleted(bool completed)
{
    m_settings.setValue(QStringLiteral("ui/first_run_completed"), completed);
}

// ---------------------------------------------------------------------------
// 通用
// ---------------------------------------------------------------------------

QString AppSettings::autostartUnavailableReason() const
{
#ifdef Q_OS_WIN
    // The account has one Run value and it is the installed copy's. A
    // development build (BuildFlavour.h) never registers itself, and never
    // rewrites or removes that value either: it does not open the key at all.
    if (m_flavour == build::Flavour::Development)
        return QStringLiteral("development");
    // Mock/screenshot runs use Qt test paths, but an explicit HKCU path would
    // bypass that isolation.
    if (QStandardPaths::isTestModeEnabled())
        return QStringLiteral("harness");
    return {};
#else
    return QStringLiteral("platform");
#endif
}

bool AppSettings::autostartWritable() const
{
    return autostartUnavailableReason().isEmpty();
}

bool AppSettings::applyAutostartRegistration(bool enabled, bool onlyWhenDifferent) const
{
#ifdef Q_OS_WIN
    if (!autostartWritable())
        return false;
    // Per-user Run key only. Never HKLM, never a service, never a scheduled
    // task - uninstalling the app by deleting it must not leave anything that
    // survives outside this one value.
    QSettings run(QString::fromLatin1(kRunKey), QSettings::NativeFormat);
    const QString valueName = QString::fromLatin1(kRunValue);
    // The switch keeps a login start in the tray (main.cpp).
    const QString command =
        QStringLiteral("\"%1\" %2")
            .arg(QDir::toNativeSeparators(QCoreApplication::applicationFilePath()),
                 autostartArgument());
    if (!enabled) {
        run.remove(valueName);
    } else {
        if (onlyWhenDifferent && run.value(valueName).toString() == command)
            return true;
        run.setValue(valueName, command);
    }
    run.sync();
    // Security software guarding the Run key may refuse the write, or claim
    // success and drop it, so the value is read back as well (review I5-5).
    if (run.status() != QSettings::NoError)
        return false;
    return enabled ? run.value(valueName).toString() == command : !run.contains(valueName);
#else
    Q_UNUSED(enabled)
    Q_UNUSED(onlyWhenDifferent)
    return false;
#endif
}

QString AppSettings::autostartArgument()
{
    return QString::fromLatin1(kAutostartArgument);
}

bool AppSettings::isAutostartLaunch(const QStringList &positionalArguments, bool autostartOptionSet)
{
    return autostartOptionSet || positionalArguments.contains(autostartArgument());
}

void AppSettings::refreshAutostartRegistration()
{
    // Only the real program refreshes (autostartWritable excludes development
    // builds and harness runs), and only while the player wants it: an absent
    // value is never recreated behind a setting that says off.
    if (!autostartWritable() || !autostart())
        return;
    const bool failed = !applyAutostartRegistration(true, /*onlyWhenDifferent=*/true);
    if (failed == m_autostartRegistrationFailed)
        return;
    m_autostartRegistrationFailed = failed;
    Q_EMIT generalChanged();
}

bool AppSettings::refreshAutostartRegistrationAtStartUp(bool primaryInstance)
{
    if (!primaryInstance || !autostartWritable() || !autostart())
        return false;
    refreshAutostartRegistration();
    return true;
}

bool AppSettings::autostart() const
{
    return m_settings.value(QStringLiteral("general/autostart"), false).toBool();
}

void AppSettings::setAutostart(bool enabled)
{
    // Reject direct writes as well as disabling the UI (autostartWritable).
    if (!autostartWritable() || autostart() == enabled)
        return;
    // The setting follows what Windows accepted: a refused write or removal
    // leaves the switch where it was and the settings row says why.
    const bool accepted = applyAutostartRegistration(enabled);
    if (accepted)
        m_settings.setValue(QStringLiteral("general/autostart"), enabled);
    m_autostartRegistrationFailed = !accepted;
    Q_EMIT generalChanged();
}

bool AppSettings::followFfxiv() const
{
    return m_settings.value(QStringLiteral("general/follow_ffxiv"), true).toBool();
}

void AppSettings::setFollowFfxiv(bool enabled)
{
    if (followFfxiv() == enabled)
        return;
    m_settings.setValue(QStringLiteral("general/follow_ffxiv"), enabled);
    Q_EMIT generalChanged();
}

bool AppSettings::minimizeToTray() const
{
    return m_settings.value(QStringLiteral("general/minimize_to_tray"), true).toBool();
}

void AppSettings::setMinimizeToTray(bool enabled)
{
    if (minimizeToTray() == enabled)
        return;
    m_settings.setValue(QStringLiteral("general/minimize_to_tray"), enabled);
    Q_EMIT generalChanged();
}

bool AppSettings::preferIntegratedGraphics() const
{
    return m_settings.value(QStringLiteral("general/prefer_integrated_graphics"), true).toBool();
}

void AppSettings::setPreferIntegratedGraphics(bool enabled)
{
    if (preferIntegratedGraphics() == enabled)
        return;
    m_settings.setValue(QStringLiteral("general/prefer_integrated_graphics"), enabled);
    Q_EMIT generalChanged();
}

bool AppSettings::excludeStatisticsFromCapture() const
{
    return m_settings.value(QStringLiteral("statistics_overlay/exclude_from_capture"), false).toBool();
}

void AppSettings::setExcludeStatisticsFromCapture(bool enabled)
{
    if (excludeStatisticsFromCapture() == enabled)
        return;
    m_settings.setValue(QStringLiteral("statistics_overlay/exclude_from_capture"), enabled);
    Q_EMIT overlayCaptureChanged();
}

bool AppSettings::reflectPrompt() const
{
    return m_settings.value(QStringLiteral("general/reflectPrompt"), true).toBool();
}

void AppSettings::setReflectPrompt(bool enabled)
{
    if (reflectPrompt() == enabled)
        return;
    m_settings.setValue(QStringLiteral("general/reflectPrompt"), enabled);
    Q_EMIT generalChanged();
}

bool AppSettings::confirmPrompt() const
{
    return m_settings.value(QStringLiteral("general/confirmPrompt"), true).toBool();
}

void AppSettings::setConfirmPrompt(bool enabled)
{
    if (confirmPrompt() == enabled)
        return;
    m_settings.setValue(QStringLiteral("general/confirmPrompt"), enabled);
    Q_EMIT generalChanged();
}

QString AppSettings::promptPresentation() const
{
    const QString stored = m_settings.value(QStringLiteral("general/promptPresentation"),
                                            QStringLiteral("window")).toString();
    return stored == QLatin1String("floating") || stored == QLatin1String("inbox")
        ? stored : QStringLiteral("window");
}

void AppSettings::setPromptPresentation(const QString &presentation)
{
    if ((presentation != QLatin1String("window") && presentation != QLatin1String("floating")
         && presentation != QLatin1String("inbox")) || presentation == promptPresentation())
        return;
    m_settings.setValue(QStringLiteral("general/promptPresentation"), presentation);
    Q_EMIT generalChanged();
}

QString AppSettings::displayTimeZone() const
{
    return DisplayTimeZone::normalized(
        m_settings.value(QStringLiteral("general/displayTimeZone")).toString());
}

void AppSettings::setDisplayTimeZone(const QString &id)
{
    const QString next = DisplayTimeZone::normalized(id);
    // In force first, so whatever the signal re-evaluates already reads the new zone.
    DisplayTimeZone::set(next);
    if (displayTimeZone() == next)
        return;
    if (next.isEmpty())
        m_settings.remove(QStringLiteral("general/displayTimeZone"));
    else
        m_settings.setValue(QStringLiteral("general/displayTimeZone"), next);
    Q_EMIT displayTimeZoneChanged();
}

// ---------------------------------------------------------------------------
// 外观
//
// Only the two styles this build ships are accepted: an INI edited by hand, or
// written by a newer build, keeps the previous value rather than leaving the UI
// bound to a theme that has no tokens.
//
// The default is "classic" (the workbench skin); "eorzea" and "harendotes" are
// the two gilded styles. setUiStyle() never writes the value that is already
// current, so a stored non-default style is always a user's choice.
namespace {
bool isKnownUiStyle(const QString &style)
{
    return style == QLatin1String("classic") || style == QLatin1String("eorzea")
           || style == QLatin1String("harendotes");
}
} // namespace
// ---------------------------------------------------------------------------

QString AppSettings::uiStyle() const
{
    const QString style =
        m_settings.value(QStringLiteral("appearance/uiStyle"), QStringLiteral("classic"))
            .toString();
    return isKnownUiStyle(style) ? style : QStringLiteral("classic");
}

void AppSettings::setUiStyle(const QString &style)
{
    if (!isKnownUiStyle(style))
        return;
    if (uiStyle() == style)
        return;
    m_settings.setValue(QStringLiteral("appearance/uiStyle"), style);
    Q_EMIT appearanceChanged();
}

// ---------------------------------------------------------------------------
// 本地 TTS
// ---------------------------------------------------------------------------

bool AppSettings::ttsEnabled() const
{
    return m_settings.value(QStringLiteral("tts/enabled"), true).toBool();
}

void AppSettings::setTtsEnabled(bool enabled)
{
    if (ttsEnabled() == enabled)
        return;
    m_settings.setValue(QStringLiteral("tts/enabled"), enabled);
    Q_EMIT ttsChanged();
}

int AppSettings::ttsRate() const
{
    return qBound(50, m_settings.value(QStringLiteral("tts/rate"), 100).toInt(), 200);
}

void AppSettings::setTtsRate(int percent)
{
    const int clamped = qBound(50, percent, 200);
    if (ttsRate() == clamped)
        return;
    m_settings.setValue(QStringLiteral("tts/rate"), clamped);
    Q_EMIT ttsChanged();
}

int AppSettings::ttsVolume() const
{
    return qBound(0, m_settings.value(QStringLiteral("tts/volume"), 80).toInt(), 100);
}

void AppSettings::setTtsVolume(int percent)
{
    const int clamped = qBound(0, percent, 100);
    if (ttsVolume() == clamped)
        return;
    m_settings.setValue(QStringLiteral("tts/volume"), clamped);
    Q_EMIT ttsChanged();
}

void AppSettings::setSpeechLanguage(const QString &code)
{
    m_speechLanguage = code.isEmpty() ? QStringLiteral("zh-CN") : code;
}

QString AppSettings::ttsKey(const char *leaf) const
{
    // 简体中文 keeps the keys every earlier build wrote (tts/voice, tts/tpl_*), so
    // an existing desktop.ini reads as before; another language gets its own set.
    if (m_speechLanguage == QLatin1String("zh-CN"))
        return QStringLiteral("tts/") + QLatin1String(leaf);
    return QStringLiteral("tts/%1/%2").arg(m_speechLanguage, QLatin1String(leaf));
}

QString AppSettings::ttsVoice() const
{
    return m_settings.value(ttsKey("voice"), QString()).toString().trimmed();
}

void AppSettings::setTtsVoice(const QString &id)
{
    const QString trimmed = id.trimmed();
    if (ttsVoice() == trimmed)
        return;
    if (trimmed.isEmpty())
        m_settings.remove(ttsKey("voice"));
    else
        m_settings.setValue(ttsKey("voice"), trimmed);
    Q_EMIT ttsChanged();
}

QString AppSettings::templateValue(const char *leaf) const
{
    return m_settings.value(ttsKey(leaf), templateDefault(leaf)).toString();
}

void AppSettings::setTemplateValue(const char *leaf, const QString &value)
{
    if (templateValue(leaf) == value)
        return;
    // A line put back to the default is stored as "not edited", so it keeps
    // following the default's wording (and 恢复默认模板 has nothing to undo).
    if (value == templateDefault(leaf))
        m_settings.remove(ttsKey(leaf));
    else
        m_settings.setValue(ttsKey(leaf), value);
    Q_EMIT ttsChanged();
}

bool AppSettings::templatesCustomised() const
{
    return std::ranges::any_of(kTemplateDefaults, [this](TemplateDefault entry) {
        return m_settings.contains(ttsKey(entry.leaf));
    });
}

void AppSettings::resetTemplates()
{
    if (!templatesCustomised())
        return;
    for (const TemplateDefault &entry : kTemplateDefaults)
        m_settings.remove(ttsKey(entry.leaf));
    Q_EMIT ttsChanged();
}

bool AppSettings::ttsOnlineConfirmed() const
{
    return m_settings.value(QStringLiteral("tts/online_confirmed"), false).toBool();
}

void AppSettings::setTtsOnlineConfirmed(bool confirmed)
{
    if (ttsOnlineConfirmed() == confirmed)
        return;
    if (confirmed)
        m_settings.setValue(QStringLiteral("tts/online_confirmed"), true);
    else
        m_settings.remove(QStringLiteral("tts/online_confirmed"));
    Q_EMIT ttsChanged();
}

QString AppSettings::templateMatched() const
{
    return templateValue("tpl_matched");
}

void AppSettings::setTemplateMatched(const QString &value)
{
    setTemplateValue("tpl_matched", value);
}

QString AppSettings::templateEntered() const
{
    return templateValue("tpl_entered");
}

void AppSettings::setTemplateEntered(const QString &value)
{
    setTemplateValue("tpl_entered", value);
}

QString AppSettings::templateCompleted() const
{
    return templateValue("tpl_completed");
}

void AppSettings::setTemplateCompleted(const QString &value)
{
    setTemplateValue("tpl_completed", value);
}

QString AppSettings::templateFinished() const
{
    return templateValue("tpl_finished");
}

void AppSettings::setTemplateFinished(const QString &value)
{
    setTemplateValue("tpl_finished", value);
}

QString AppSettings::templateAborted() const
{
    return templateValue("tpl_aborted");
}

void AppSettings::setTemplateAborted(const QString &value)
{
    setTemplateValue("tpl_aborted", value);
}

// ---------------------------------------------------------------------------
// 数据
// ---------------------------------------------------------------------------

bool AppSettings::autoBackup() const
{
    return m_settings.value(QStringLiteral("data/auto_backup"), true).toBool();
}

void AppSettings::setAutoBackup(bool enabled)
{
    if (autoBackup() == enabled)
        return;
    m_settings.setValue(QStringLiteral("data/auto_backup"), enabled);
    Q_EMIT dataChanged();
}

int AppSettings::logRetentionDays() const
{
    return qBound(1, m_settings.value(QStringLiteral("data/log_days"), 14).toInt(), 365);
}

void AppSettings::setLogRetentionDays(int days)
{
    const int clamped = qBound(1, days, 365);
    if (logRetentionDays() == clamped)
        return;
    m_settings.setValue(QStringLiteral("data/log_days"), clamped);
    Q_EMIT dataChanged();
}

bool AppSettings::diagnosticsMode() const
{
    return m_settings.value(QStringLiteral("data/diagnostics_mode"), false).toBool();
}

void AppSettings::setDiagnosticsMode(bool enabled)
{
    if (diagnosticsMode() == enabled)
        return;
    m_settings.setValue(QStringLiteral("data/diagnostics_mode"), enabled);
    Q_EMIT dataChanged();
}

QString AppSettings::lastAutoBackupDate() const
{
    return m_settings.value(QStringLiteral("data/last_auto_backup"), QString()).toString();
}

void AppSettings::setLastAutoBackupDate(const QString &isoDate)
{
    m_settings.setValue(QStringLiteral("data/last_auto_backup"), isoDate);
}

QString AppSettings::dismissedUpdateVersion() const
{
    return m_settings.value(QStringLiteral("ui/update_dismissed_version"), QString()).toString();
}

void AppSettings::setDismissedUpdateVersion(const QString &version)
{
    m_settings.setValue(QStringLiteral("ui/update_dismissed_version"), version);
}

QDateTime AppSettings::securityReminderAt(const QString &version) const
{
    const auto reminder = m_settings.value(QStringLiteral("ui/security_update_reminder")).toMap();
    return reminder.value(QStringLiteral("version")).toString() == version
               ? reminder.value(QStringLiteral("at_utc")).toDateTime() : QDateTime();
}

void AppSettings::setSecurityReminderAt(const QString &version, const QDateTime &atUtc)
{
    m_settings.setValue(QStringLiteral("ui/security_update_reminder"),
                        QVariantMap{{QStringLiteral("version"), version},
                                    {QStringLiteral("at_utc"), atUtc.toUTC()}});
    persist();
}

// ---------------------------------------------------------------------------
// Raw access
// ---------------------------------------------------------------------------

bool AppSettings::value(const QString &key, bool defaultValue) const
{
    return m_settings.value(key, defaultValue).toBool();
}

int AppSettings::value(const QString &key, int defaultValue) const
{
    return m_settings.value(key, defaultValue).toInt();
}

QString AppSettings::value(const QString &key, const QString &defaultValue) const
{
    return m_settings.value(key, defaultValue).toString();
}

QVariantMap AppSettings::candidateRoundFinishDraft() const
{
    return m_settings.value(QStringLiteral("candidate_round/finish_draft")).toMap();
}

void AppSettings::setCandidateRoundFinishDraft(const QVariantMap &draft)
{
    const auto key = QStringLiteral("candidate_round/finish_draft");
    if (draft.isEmpty())
        m_settings.remove(key);
    else
        m_settings.setValue(key, draft);
    persist();
}

void AppSettings::setValue(const QString &key, const QVariant &value)
{
    m_settings.setValue(key, value);
}

int readPersistedUiScale()
{
    QSettings settings(AppSettings::filePath(), QSettings::IniFormat);
    return clampScale(settings.value(QStringLiteral("ui/scale"), kDefaultUiScale).toInt());
}

} // namespace mr
