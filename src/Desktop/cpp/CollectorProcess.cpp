#include "CollectorProcess.h"

#include "BuildFlavour.h"
#include "CollectorText.h"
#include "PipeName.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QRegularExpression>

#include <algorithm>
#include <ranges>
#include <utility>

#ifdef Q_OS_WIN
// MinGW's libstdc++ already defines NOMINMAX (as 1) in its os_defines.h, so defining it again
// unguarded is a "redefined" warning on every build with that toolchain.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>
#endif

namespace {
Q_LOGGING_CATEGORY(lcCollector, "mr.collector")

// How long stop() waits after terminate(). On Windows terminate() only posts
// WM_CLOSE to top-level windows and to the main thread's message queue, and the
// Collector has neither, so this wait is nearly always spent in full before
// kill(). Deliberately short: the graceful request has already been made and
// answered by then, or there was no stop event to make it through.
constexpr int kStopGraceMs = 500;
/// Just long enough to reap the killed child, never long enough to be seen.
constexpr int kReapGraceMs = 200;

/// The Collector executable file name, as it appears in the system task list.
const char *kCollectorImageName = "MentorRecorder.Collector.exe";

/// Deadline for one system-tool call. Long enough for tasklist on a busy machine
/// or behind a virus scan; it runs asynchronously either way, so it never blocks
/// the GUI thread, and a list that misses it is asked again rather than believed.
constexpr int kToolTimeoutMs = 5000;

/// What a tool call reports when it could not be run or had to be killed.
constexpr int kToolFailedExitCode = -1;

/// How often the holder grace re-checks. Small enough that the ordinary
/// hand-off (the holder removes its serve.pid and goes) is picked up at once.
constexpr int kHolderProbeMs = 250;

/// Split one line of "tasklist /FO CSV" output into its fields.
///
/// The format is minimal CSV: every field is quoted, a quote inside a field is
/// doubled. Written out rather than pattern-matched because a misplaced field
/// boundary reads one pid's row as another's.
QStringList splitCsvRow(const QString &line)
{
    QStringList fields;
    QString field;
    bool inQuotes = false;
    for (int index = 0; index < line.size(); ++index) {
        const QChar character = line.at(index);
        if (inQuotes) {
            if (character != QLatin1Char('"')) {
                field.append(character);
            } else if (index + 1 < line.size() && line.at(index + 1) == QLatin1Char('"')) {
                field.append(QLatin1Char('"'));
                ++index;
            } else {
                inQuotes = false;
            }
            continue;
        }
        if (character == QLatin1Char('"'))
            inQuotes = true;
        else if (character == QLatin1Char(','))
            fields.append(std::exchange(field, QString()));
        else
            field.append(character);
    }
    fields.append(field);
    return fields;
}
} // namespace

namespace mr {

CollectorProcess::CollectorProcess(QObject *parent)
    : CollectorProcess(resolveDefaultExecutable(), parent)
{
}

/// Where the Collector is looked for.
///
/// In order:
///   1. next to the Desktop executable (release layout, scripts/build.ps1,
///      the CMake mr_stage_collector target);
///   2. a "collector" sub-directory next to the executable.
/// The first existing file wins. When nothing exists the path beside the
/// executable is returned so the "missing" state names where it was expected.
///
/// A build compiled with MR_DEV_COLLECTOR_DISCOVERY also honours
/// MR_COLLECTOR_PATH - authoritative and exclusive: it is returned whether or
/// not the file exists, so pointing it at nothing says "never launch a
/// Collector from this process" - and, after the two places above, the C#
/// build output inside a source checkout, walking up from the build directory
/// (plain IDE builds that never staged anything). A release build does neither
/// (review OH-8): installed under D:\MentorRecorder, that walk reaches the
/// drive root, which any local account can write, and the environment is not
/// the installer's to vouch for.
QString CollectorProcess::resolveDefaultExecutable()
{
    const QString exeName = QStringLiteral("MentorRecorder.Collector.exe");
    const QDir appDir(QCoreApplication::applicationDirPath());
    QString beside = appDir.absoluteFilePath(exeName);

#ifdef MR_DEV_COLLECTOR_DISCOVERY
    // An explicit override is the *only* candidate: falling back to a discovered
    // binary when the named one does not exist would launch something the
    // operator did not ask for - including the real Collector against the user's
    // production data directory during a test run.
    const QString overridePath = qEnvironmentVariable("MR_COLLECTOR_PATH");
    if (!overridePath.isEmpty()) {
        const QString resolved = QDir::cleanPath(overridePath);
        if (QFileInfo::exists(resolved))
            qCInfo(lcCollector) << "collector resolved at" << resolved << "(override)";
        else
            qCWarning(lcCollector) << "MR_COLLECTOR_PATH does not exist:" << resolved;
        return resolved;
    }
#endif

    QStringList candidates;
    candidates << beside;
    candidates << appDir.absoluteFilePath(QStringLiteral("collector/") + exeName);

#ifdef MR_DEV_COLLECTOR_DISCOVERY
    static const QStringList devLayouts = {
        QStringLiteral("src/Collector/bin/x64/Release/net8.0-windows/win-x64/"),
        QStringLiteral("src/Collector/bin/x64/Debug/net8.0-windows/win-x64/"),
        QStringLiteral("src/Collector/bin/Release/net8.0-windows/win-x64/"),
        QStringLiteral("src/Collector/bin/Debug/net8.0-windows/win-x64/"),
    };
    QDir probe = appDir;
    for (int depth = 0; depth < 6; ++depth) {
        for (const QString &layout : devLayouts)
            candidates << probe.absoluteFilePath(layout + exeName);
        if (!probe.cdUp())
            break;
    }
#endif

    for (const QString &candidate : std::as_const(candidates)) {
        if (QFileInfo::exists(candidate)) {
            qCInfo(lcCollector) << "collector resolved at" << candidate;
            return candidate;
        }
    }
    qCWarning(lcCollector) << "collector not found; looked at" << candidates;
    return beside;
}

CollectorProcess::CollectorProcess(QString executablePath, QObject *parent)
    : QObject(parent)
    , m_executablePath(std::move(executablePath))
{
    wireProcess();

    m_restartTimer.setSingleShot(true);
    connect(&m_restartTimer, &QTimer::timeout, this, [this] {
        if (m_stopRequested || isRunning())
            return;
        // Re-checked here, not only at exit time: our child can lose the race
        // with the pipe, exiting because another Collector already holds the
        // per-user serve lease before we ever saw the socket connect.
        if (m_backendConnected) {
            setState(State::Reused);
            return;
        }
        ++m_restartCount;
        qCInfo(lcCollector) << "restarting collector, attempt" << m_restartCount;
        start();
        // Windows can refuse the launch inside start() itself; that is reported
        // as a refusal, and 「已自动重启」 would be false on top of it.
        if (m_startRefused || !isRunning())
            return;
        // The delay that actually elapsed, not the one queued for next time.
        Q_EMIT restarted(m_restartCount, m_scheduledDelayMs);
    });

    // A refused exit 3 is tried again now and then, without a word: the file
    // another program held may be free by then (see isStartRefused).
    m_refusedRetryTimer.setSingleShot(true);
    m_refusedRetryTimer.setInterval(refusedRetryMs());
    connect(&m_refusedRetryTimer, &QTimer::timeout, this, [this] {
        if (m_startRefused && !m_stopRequested && !isRunning())
            start();
    });

    // After an exit 4 with no connection: the holder may be leaving. Once its
    // serve.pid is gone - it removes the file only after releasing the lease -
    // our own child is started again, a bounded number of times, instead of
    // waiting for the owner's reconnect loop to reach the takeover path.
    m_vacantWatchTimer.setInterval(vacantWatchMs());
    connect(&m_vacantWatchTimer, &QTimer::timeout, this, &CollectorProcess::onVacantWatchTick);

    // The takeover's waits are timers, not waitForFinished(): waiting on the GUI
    // thread freezes the window for seconds at a time, and exit code 6 repeats.
    m_holderGraceTimer.setInterval(kHolderProbeMs);
    connect(&m_holderGraceTimer, &QTimer::timeout, this, &CollectorProcess::onHolderGraceTick);
    m_toolTimeoutTimer.setSingleShot(true);
    connect(&m_toolTimeoutTimer, &QTimer::timeout, this, [this] {
        if (m_tool && m_tool->state() != QProcess::NotRunning) {
            qCWarning(lcCollector) << "system tool timed out:" << m_tool->program();
            m_tool->kill();
        }
    });

    m_state = isAvailable() ? State::Idle : State::Missing;
}

CollectorProcess::~CollectorProcess()
{
    stop();
}

namespace {

// Our own creation time as .NET UTC ticks (100 ns since 0001-01-01), the form the
// Collector's --parent-start-time accepts. Empty when the kernel refuses to say.
QString ownStartTimeUtcTicks()
{
#ifdef Q_OS_WIN
    FILETIME creation{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exited, &kernel, &user))
        return {};
    const quint64 fileTime =
        (static_cast<quint64>(creation.dwHighDateTime) << 32U) | static_cast<quint64>(creation.dwLowDateTime);
    // FILETIME counts 100 ns intervals since 1601-01-01; .NET ticks since 0001-01-01.
    constexpr quint64 kFileTimeEpochAsTicks = 504911232000000000ULL;
    return QString::number(fileTime + kFileTimeEpochAsTicks);
#else
    return {};
#endif
}

} // namespace

void CollectorProcess::wireProcess()
{
    m_process = new QProcess(this);
    m_process->setProgram(m_executablePath);
    // --parent-pid makes a hard kill of this process survivable: stop() covers the
    // orderly exit, but Task Manager, Stop-Process -Force and a crashed shell skip it,
    // and the child would keep serving the pipe and holding the per-user serve lease.
    // Told our pid, the Collector watches it and shuts down the way Ctrl+C would.
    // --parent-start-time lets that watchdog tell our pid from a recycled one, so a
    // Collector outliving a crashed Desktop cannot adopt an unrelated process
    // (src/Collector/Diagnostics/ParentProcessWatchdog.cs).
    QStringList arguments{QStringLiteral("--serve"),
                          QStringLiteral("--parent-pid"),
                          QString::number(QCoreApplication::applicationPid())};
    const QString startedAt = ownStartTimeUtcTicks();
    if (!startedAt.isEmpty())
        arguments << QStringLiteral("--parent-start-time") << startedAt;
    // A development build keeps its child off the installed software's pipe and
    // data root (BuildFlavour.h). A distribution build adds nothing here: its
    // Collector derives the per-user pipe itself, and MR_DATA_DIR stays whatever
    // the user set.
    const QString pipeName = ipc::currentUserPipeName();
    arguments << isolationArguments(build::thisBuild(), pipeName);
    m_process->setArguments(arguments);
    const QString dataDirectory = build::isDevelopmentBuild() ? collectorDataDirectory() : QString();
    if (build::isDevelopmentBuild()) {
        if (pipeName.isEmpty())
            qCWarning(lcCollector) << "development build: the user's SID is not readable, "
                                      "so the child cannot be given its own pipe";
        if (dataDirectory.isEmpty()) {
            qCWarning(lcCollector) << "development build: the data directory could not be "
                                      "resolved; the Collector will fall back to its own default";
        }
    }
    auto environment = childEnvironment(build::thisBuild(), dataDirectory, QProcessEnvironment::systemEnvironment());
    environment.remove(QString::fromLatin1(CommunityActionsTokenVariable));
    m_process->setProcessEnvironment(environment);
    m_process->setWorkingDirectory(QFileInfo(m_executablePath).absolutePath());

    connect(m_process, &QProcess::started, this, [this] {
        m_startedAt.start();
        m_failedLaunches = 0;
        setState(State::Running);
    });
    connect(m_process, &QProcess::finished, this, &CollectorProcess::onFinished);
    // A refused start is explained only on standard error (the pipe never
    // opens), so the end of it is kept for the sentence the player reads.
    connect(m_process, &QProcess::readyReadStandardError, this, &CollectorProcess::collectStderr);
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        // Once more, for a scanner that held the file for a moment; then it is
        // a broken installation, which no amount of retrying repairs.
        if (++m_failedLaunches > 1) {
            qCWarning(lcCollector) << "collector could not be launched:" << m_process->errorString();
            refuseStart(LiveText([] {
                            return tr("Windows 无法运行采集服务程序，安装可能已损坏，"
                                      "请重新安装本软件。");
                        }),
                        /*retryLater=*/false);
            return;
        }
        setState(State::Exited, LiveText::verbatim(m_process->errorString()));
        scheduleRestart();
    });
}

void CollectorProcess::collectStderr()
{
    m_stderrTail.append(m_process->readAllStandardError());
    if (m_stderrTail.size() > kStderrTailBytes)
        m_stderrTail = m_stderrTail.right(kStderrTailBytes);
}

bool CollectorProcess::isAvailable() const
{
    return QFileInfo::exists(m_executablePath);
}

QStringList CollectorProcess::processArguments() const
{
    return m_process ? m_process->arguments() : QStringList();
}

QProcessEnvironment CollectorProcess::processEnvironment() const
{
    return m_process ? m_process->processEnvironment() : QProcessEnvironment();
}

void CollectorProcess::setCommunityActionsToken(const QString &token)
{
    auto environment = m_process->processEnvironment();
    const QString key = QString::fromLatin1(CommunityActionsTokenVariable);
    if (token.isEmpty())
        environment.remove(key);
    else
        environment.insert(key, token);
    m_process->setProcessEnvironment(environment);
}

bool CollectorProcess::isRunning() const
{
    return m_process && m_process->state() != QProcess::NotRunning;
}

QString CollectorProcess::stateToken() const
{
    switch (m_state) {
    case State::Missing:  return QStringLiteral("missing");
    case State::Idle:     return QStringLiteral("idle");
    case State::Starting: return QStringLiteral("starting");
    case State::Running:  return QStringLiteral("running");
    case State::Reused:   return QStringLiteral("reused");
    case State::Exited:   return QStringLiteral("exited");
    case State::Stopped:  return QStringLiteral("stopped");
    }
    return QStringLiteral("idle");
}

QString CollectorProcess::statusText() const
{
    switch (m_state) {
    case State::Missing:
#ifdef MR_DEV_COLLECTOR_DISCOVERY
        return tr("未找到 Collector（期望位置：%1）。请运行 scripts/build.ps1、"
                  "在 CMake 中启用 MR_STAGE_COLLECTOR，或设置 MR_COLLECTOR_PATH")
            .arg(QDir::toNativeSeparators(m_executablePath));
#else
        // Shown to players (docs/ui-design.md §4.8): the installation is
        // incomplete, and reinstalling is the one thing they can do about it.
        return tr("缺少后台服务，软件可能没有安装完整。请重新安装后重试。");
#endif
    case State::Idle:
        return tr("后台服务尚未启动");
    case State::Starting:
        return tr("后台服务正在启动…");
    case State::Running:
        return tr("后台服务已启动");
    case State::Reused:
        if (!m_detail.isEmpty())
            return tr("检测到已有后台服务（%1）").arg(m_detail.text());
        return tr("检测到已有后台服务");
    case State::Exited:
        if (m_startRefused)
            return tr("后台服务无法启动：%1").arg(m_detail.text());
        if (m_restartTimer.isActive()) {
            return tr("后台服务已停止（%1），将在 %2 秒后重试启动（第 %3 次）")
                .arg(m_detail.text())
                .arg(static_cast<double>(m_scheduledDelayMs) / 1000.0, 0, 'f', 1)
                .arg(m_restartCount + 1);
        }
        return tr("后台服务已停止（%1）").arg(m_detail.text());
    case State::Stopped:
        return tr("后台服务已停止");
    }
    return {};
}

void CollectorProcess::setState(State state, const LiveText &detail)
{
    if (m_state == state && m_detail.text() == detail.text())
        return;
    m_state = state;
    m_detail = detail;
    Q_EMIT stateChanged();
}

void CollectorProcess::start()
{
    if (isRunning())
        return;
    if (!isAvailable()) {
        qCInfo(lcCollector) << "collector executable not present:" << m_executablePath;
        setState(State::Missing);
        return;
    }
    m_stopRequested = false;
    m_startRefused = false;
    m_childServed = false;
    m_stderrTail.clear();
    m_refusedRetryTimer.stop();
    m_vacantWatchTimer.stop();
    m_leaseAtLaunch = readHolderLease();
    m_generationAtLaunch = m_takeoverGeneration;
    setState(State::Starting);
    m_process->start();
}

QString CollectorProcess::stopEventName(const QString &pipeName)
{
    if (pipeName.isEmpty())
        return {};
    // The Local\ namespace is per-session, the same scope the pipe itself has:
    // two users on one machine never share either object.
    return QStringLiteral("Local\\%1.stop").arg(pipeName);
}

QString CollectorProcess::currentStopEventName()
{
    return stopEventName(ipc::currentUserPipeName());
}

bool CollectorProcess::childHoldsServeLease() const
{
    if (!m_process || m_process->state() == QProcess::NotRunning)
        return false;
    // No serve.pid yet is our child still opening the database: it writes the
    // file only once it serves. Quitting in that window has to ask it too, or
    // the fallback kills it in the middle of a migration (review OH-9).
    const qint64 recorded = readServeLeasePid();
    return recorded <= 0 || recorded == m_process->processId();
}

/// Set the Collector graceful-stop event.
///
/// This is the whole point of an orderly exit: the shutdown path behind that
/// event is what deletes the temporary copy of ffxiv_dx11.exe the decoder had
/// to load Oodle from, closes the capture_sessions row so the next start does
/// not read it as a crash, and writes the shutdown.stopped log line.
/// terminate() reaches none of it - Qt implements it as WM_CLOSE, and a console
/// child launched with CREATE_NO_WINDOW whose main thread is blocked inside
/// ServeAsync() never sees a window message.
bool CollectorProcess::signalStopEvent(bool requireOwnership)
{
#ifdef Q_OS_WIN
    const bool overridden = !m_stopEventName.isEmpty();
    // The event is named after the pipe, and the pipe is per user, not per
    // process. While another Collector holds the serve lease our child is only
    // checking on it before it exits, and the instance waiting on the event is
    // that other one, which is still recording.
    if (requireOwnership && !childHoldsServeLease())
        return false;
    // Only a Collector can own the user's stop event. A stand-in program - a
    // test stub, above all - never reaches the real one.
    if (requireOwnership && !overridden
        && QFileInfo(m_executablePath).fileName().compare(
               QLatin1String(kCollectorImageName), Qt::CaseInsensitive) != 0) {
        return false;
    }
    const QString name = overridden ? m_stopEventName : currentStopEventName();
    if (name.isEmpty())
        return false;
    // Opened, never created: when the event does not exist the child is an
    // older Collector without the handshake, and we fall back to terminate().
    HANDLE event = ::OpenEventW(EVENT_MODIFY_STATE, FALSE,
                                reinterpret_cast<const wchar_t *>(name.utf16()));
    if (event == nullptr)
        return false;
    // Hold this event handle while checking the marker: a replacement holder must
    // not be stopped on the strength of an earlier holder's failed probe.
    const bool signalled = (requireOwnership || (!m_backendConnected && takeoverHolderUnchanged()))
        && ::SetEvent(event) != 0;
    ::CloseHandle(event);
    if (signalled)
        qCInfo(lcCollector) << "graceful stop requested through" << name;
    return signalled;
#else
    return false;
#endif
}

void CollectorProcess::stop()
{
    m_stopRequested = true;
    m_restartTimer.stop();
    m_refusedRetryTimer.stop();
    m_vacantWatchTimer.stop();
    abortTakeover();
    m_lastStopWasGraceful = false;
    if (!isRunning()) {
        if (m_state != State::Missing)
            setState(State::Stopped);
        return;
    }

    // Ask first; fall back to terminate()/kill() only when there is no stop event
    // to ask through, or the child ignores it.
    if (signalStopEvent(/*requireOwnership=*/true)
        && m_process->waitForFinished(m_gracefulStopMs)) {
        m_lastStopWasGraceful = true;
        setState(State::Stopped);
        return;
    }

    m_process->terminate();
    if (!m_process->waitForFinished(kStopGraceMs)) {
        m_process->kill();
        m_process->waitForFinished(kReapGraceMs);
    }
    setState(State::Stopped);
}

// ---------------------------------------------------------------------------
// Serve-lease takeover
// ---------------------------------------------------------------------------

namespace {

/// %LOCALAPPDATA%, asked of Windows the way .NET's
/// GetFolderPath(LocalApplicationData) does, not through QStandardPaths: a
/// screenshot run puts that in test mode, and the folder it then names is not
/// the one the Collector writes serve.pid to (review OH-7).
QString localAppDataDirectory()
{
    QString local;
#ifdef Q_OS_WIN
    wchar_t path[MAX_PATH] = {};
    if (SUCCEEDED(::SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr,
                                     SHGFP_TYPE_CURRENT, path))) {
        local = QDir::fromNativeSeparators(QString::fromWCharArray(path));
    }
#endif
    if (local.isEmpty())
        local = QDir::fromNativeSeparators(qEnvironmentVariable("LOCALAPPDATA"));
    return local;
}

} // namespace

QString CollectorProcess::resolveDataDirectory(const QString &dataDirectoryOverride,
                                               const QString &localAppData,
                                               build::Flavour flavour)
{
    // Mirrors src/Collector/Storage/DatabasePaths.cs: MR_DATA_DIR wins, and the
    // managed location is a folder under %LOCALAPPDATA% - the installed
    // software's for a distribution build, MentorRecorder-dev for a development
    // build (BuildFlavour.h). The Collector knows only the former; a development
    // build hands it the latter through MR_DATA_DIR (childEnvironment).
    if (!dataDirectoryOverride.trimmed().isEmpty())
        return QDir::cleanPath(QDir(dataDirectoryOverride).absolutePath());
    if (localAppData.isEmpty())
        return {};
    return QDir(localAppData).absoluteFilePath(build::dataFolderName(flavour));
}

QString CollectorProcess::collectorDataDirectory()
{
    return resolveDataDirectory(qEnvironmentVariable("MR_DATA_DIR"), localAppDataDirectory(),
                                build::thisBuild());
}

QStringList CollectorProcess::isolationArguments(build::Flavour flavour, const QString &pipeName)
{
    if (flavour != build::Flavour::Development || pipeName.isEmpty())
        return {};
    return {QStringLiteral("--pipe"), pipeName};
}

QProcessEnvironment CollectorProcess::childEnvironment(build::Flavour flavour,
                                                       const QString &dataDirectory,
                                                       const QProcessEnvironment &inherited)
{
    if (flavour != build::Flavour::Development || dataDirectory.isEmpty())
        return inherited;
    QProcessEnvironment environment = inherited;
    environment.insert(QStringLiteral("MR_DATA_DIR"), QDir::toNativeSeparators(dataDirectory));
    return environment;
}

QString CollectorProcess::servePidFileName(build::Flavour flavour, const QString &pipeName)
{
    // The child is given a pipe exactly when isolationArguments() says so; without
    // one it serves the default per-user pipe and keeps the bare name.
    if (isolationArguments(flavour, pipeName).isEmpty())
        return QStringLiteral("serve.pid");
    QString sanitized;
    sanitized.reserve(pipeName.size());
    for (const QChar character : pipeName) {
        const char16_t unit = character.unicode();
        const bool kept = (unit >= u'a' && unit <= u'z') || (unit >= u'A' && unit <= u'Z')
                          || (unit >= u'0' && unit <= u'9') || unit == u'.' || unit == u'-'
                          || unit == u'_';
        sanitized.append(kept ? character : QLatin1Char('_'));
    }
    return QStringLiteral("serve.%1.pid").arg(sanitized);
}

QString CollectorProcess::servePidFileName()
{
    return servePidFileName(build::thisBuild(), ipc::currentUserPipeName());
}

QString CollectorProcess::serveLeasePidPath()
{
    const QString root = collectorDataDirectory();
    if (root.isEmpty())
        return {};
    // The Collector writes it beside its logs; the managed layout puts those in
    // a logs/ folder under the same root, so both places are looked at. Its name
    // follows the pipe our child serves (review I5-2).
    const QString name = servePidFileName();
    const QStringList candidates{
        QDir(root).absoluteFilePath(name),
        QDir(root).absoluteFilePath(QStringLiteral("logs/") + name),
    };
    for (const QString &candidate : candidates) {
        if (QFileInfo::exists(candidate))
            return candidate;
    }
    return {};
}

qint64 CollectorProcess::readServeLeasePid()
{
    const QString path = serveLeasePidPath();
    if (path.isEmpty())
        return 0;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return 0;
    bool numeric = false;
    const qint64 pid = QString::fromLatin1(file.read(64)).trimmed().toLongLong(&numeric);
    return numeric && pid > 0 ? pid : 0;
}

qint64 CollectorProcess::serveLeasePidAgeMs()
{
    const QString path = serveLeasePidPath();
    if (path.isEmpty())
        return -1;
    const QDateTime written = QFileInfo(path).lastModified();
    if (!written.isValid())
        return -1;
    // Clamp: a clock that moved backwards must not make a file look ancient.
    return qMax<qint64>(0, written.msecsTo(QDateTime::currentDateTime()));
}

bool CollectorProcess::serveLeasePidIsFresh()
{
    const qint64 age = serveLeasePidAgeMs();
    return age >= 0 && age < servePidProtectionMs();
}

bool CollectorProcess::serveLeaseLooksVacant() const
{
    const qint64 pid = readServeLeasePid();
    if (pid <= 0)
        return true;
    if (pid == QCoreApplication::applicationPid())
        return true;
    // Our own child is supervised by the restart logic above; ending it here
    // would race that, and it is never what a takeover means.
    if (m_process && m_process->state() != QProcess::NotRunning
        && pid == m_process->processId()) {
        return true;
    }
    return false;
}

bool CollectorProcess::taskkillSucceeded(int exitCode)
{
    // kTaskkillNoSuchProcess is deliberately not a success here: "no such
    // process" is answered earlier, from the task list, and reaching it from a
    // kill means the caller's picture of the holder was already wrong.
    return exitCode == 0;
}

bool CollectorProcess::tasklistNamesCollector(const QString &csvOutput, qint64 pid)
{
    if (pid <= 0)
        return false;
    const QString wanted = QString::number(pid);
    const auto lines = csvOutput.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    return std::ranges::any_of(lines, [&wanted](const QString &line) {
        const QString row = line.trimmed();
        if (row.isEmpty())
            return false;
        const QStringList fields = splitCsvRow(row);
        // "Image Name","PID","Session Name","Session#","Mem Usage"
        if (fields.size() < 2)
            return false;
        if (fields.at(1).trimmed() != wanted)
            return false;
        return fields.at(0).trimmed().compare(QLatin1String(kCollectorImageName),
                                              Qt::CaseInsensitive) == 0;
    });
}

void CollectorProcess::setTakeoverTimingsForTest(int holderGrace, int politeKillGrace)
{
    m_holderGraceMs = holderGrace;
    m_politeKillGraceMs = politeKillGrace;
}

QString CollectorProcess::systemToolPath(const QString &fileName)
{
#ifdef Q_OS_WIN
    // Never by bare name (that resolves through PATH) and never under %SystemRoot%:
    // HKCU\Environment is the user's to change, and a Desktop running elevated would
    // then start a binary planted there at high integrity (review I1-4). The system
    // directory comes from Windows itself.
    wchar_t buffer[MAX_PATH] = {};
    const UINT length = GetSystemDirectoryW(buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return {};
    const QDir system(QDir::fromNativeSeparators(QString::fromWCharArray(buffer, static_cast<int>(length))));
    const QString path = system.absoluteFilePath(fileName);
    return QFileInfo::exists(path) ? path : QString();
#else
    Q_UNUSED(fileName)
    return QString();
#endif
}

void CollectorProcess::runTool(const QString &tool, const QStringList &arguments,
                               std::function<void(int, const QString &)> then)
{
    const quint64 generation = m_takeoverGeneration;
    const auto deliver = [this, generation, then = std::move(then)](int code, const QString &output) {
        if (generation == m_takeoverGeneration && m_takeoverBusy && !m_stopRequested)
            then(code, output);
    };
    // A test answers the tools from a function. The answer is still delivered
    // through the event loop, so the state machine sees exactly the ordering it
    // sees in production.
    if (m_toolRunner) {
        const ToolResult result = m_toolRunner(tool, arguments);
        QTimer::singleShot(0, this, [deliver, result] {
            deliver(result.exitCode, result.output);
        });
        return;
    }

    const QString program = systemToolPath(tool);
    if (program.isEmpty()) {
        QTimer::singleShot(0, this, [deliver] { deliver(kToolFailedExitCode, QString()); });
        return;
    }

    if (m_tool) {
        m_tool->disconnect(this);
        m_tool->deleteLater();
    }
    m_tool = new QProcess(this);
    m_tool->setProgram(program);
    m_tool->setArguments(arguments);
    m_tool->setProcessChannelMode(QProcess::MergedChannels);
    QProcess *const process = m_tool;
    connect(m_tool, &QProcess::finished, this,
            [this, generation, process, deliver](int exitCode, QProcess::ExitStatus status) {
                if (generation != m_takeoverGeneration || process != m_tool)
                    return;
                m_toolTimeoutTimer.stop();
                const QString output = QString::fromLocal8Bit(process->readAll());
                const int code = status == QProcess::NormalExit ? exitCode : kToolFailedExitCode;
                // Never continue the sequence from inside finished(): the next
                // step deletes this very QProcess.
                QTimer::singleShot(0, this, [deliver, code, output] { deliver(code, output); });
            });
    connect(m_tool, &QProcess::errorOccurred, this, [this, generation, process, deliver](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || generation != m_takeoverGeneration || process != m_tool)
            return;
        m_toolTimeoutTimer.stop();
        QTimer::singleShot(0, this, [deliver] { deliver(kToolFailedExitCode, QString()); });
    });
    m_tool->start();
    m_toolTimeoutTimer.start(kToolTimeoutMs);
}

void CollectorProcess::onVacantWatchTick()
{
    if (m_stopRequested || m_backendConnected || isRunning() || m_state != State::Reused
        || m_vacantWatchUntil.hasExpired() || m_vacantRelaunches >= kMaxVacantRelaunches) {
        // Answered, superseded, or out of budget: the owner's reconnect loop
        // and requestServeLeaseTakeover() carry on from here.
        m_vacantWatchTimer.stop();
        return;
    }
    if (!serveLeaseLooksVacant())
        return; // still held: the holder has not finished leaving yet
    m_vacantWatchTimer.stop();
    ++m_vacantRelaunches;
    qCInfo(lcCollector) << "serve lease looks vacant after an exit 4; starting our own child, attempt"
                        << m_vacantRelaunches;
    // Not a takeover: nothing is ended, so the takeover cap is not spent on it.
    tryRelaunchForLease(/*counted=*/true);
}

/// Start our own child now that the lease is free (or believed to be). Clears
/// the backoff and the "another instance owns this" belief, and is bounded by
/// the attempt cap, because the child started here can exit on the same lease.
bool CollectorProcess::tryRelaunchForLease(bool counted)
{
    if (m_stopRequested)
        return false;
    // A takeover counted itself in continueTakeover(), under the same cap: its
    // relaunch is part of that one attempt (review I5-4).
    if (!counted) {
        if (m_takeoverAttempts >= kMaxTakeoverAttempts) {
            setState(State::Reused, LiveText([] { return tr("占用者无响应"); }));
            return false;
        }
        ++m_takeoverAttempts;
    }
    m_backendConnected = false;
    m_backoffMs = minBackoffMs();
    m_restartTimer.stop();
    start();
    return true;
}

void CollectorProcess::emitTakeoverOnce(bool ok, const QString &message)
{
    if (m_takeoverToasted)
        return;
    m_takeoverToasted = true;
    Q_EMIT leaseTakeover(ok, message);
}

void CollectorProcess::finishTakeover()
{
    ++m_takeoverGeneration;
    m_takeoverBusy = false;
    m_takeoverRequested = false;
    m_holderGraceTimer.stop();
    m_toolTimeoutTimer.stop();
}

CollectorProcess::HolderLease CollectorProcess::readHolderLease()
{
    HolderLease lease;
    lease.path = serveLeasePidPath();
    QFile file(lease.path);
    if (lease.path.isEmpty() || !file.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    bool numeric = false;
    lease.pid = QString::fromLatin1(file.read(64)).trimmed().toLongLong(&numeric);
    lease.written = QFileInfo(file).lastModified();
    return numeric && lease.pid > 0 && lease.written.isValid() ? lease : HolderLease{};
}

bool CollectorProcess::takeoverHolderUnchanged() const
{
    return m_holderLease.pid > 0 && readHolderLease() == m_holderLease;
}

bool CollectorProcess::validateTakeoverHolder()
{
    if (takeoverHolderUnchanged())
        return true;
    m_holderGraceDone = false;
    finishTakeover();
    return false;
}

void CollectorProcess::abortTakeover()
{
    m_takeoverRequested = false;
    if (m_tool) {
        m_tool->disconnect(this);
        if (m_tool->state() != QProcess::NotRunning)
            m_tool->kill();
        m_tool->deleteLater();
        m_tool = nullptr;
    }
    finishTakeover();
}

void CollectorProcess::beginHolderGrace(const HolderLease &lease)
{
    if (m_stopRequested || m_takeoverBusy || m_backendConnected || lease != readHolderLease())
        return;
    ++m_takeoverGeneration;
    m_holderLease = lease;
    m_holderGraceDone = false;
    m_takeoverBusy = true;
    m_takeoverToasted = false;
    if (!serveLeaseLooksVacant()) {
        if (serveLeasePidIsFresh()) {
            finishTakeover();
            return;
        }
        signalStopEvent(/*requireOwnership=*/false);
    }
    m_holderGraceUntil = QDeadlineTimer(m_holderGraceMs);
    m_holderGraceTimer.start();
    // Probe once straight away: the ordinary hand-off is already over by now.
    onHolderGraceTick();
}

void CollectorProcess::onHolderGraceTick()
{
    if (m_stopRequested) {
        abortTakeover();
        return;
    }
    if (m_backendConnected) {
        // Somebody is serving the pipe after all. Nothing to take over, and the
        // holder gets its politeness back: the next stall starts from scratch.
        m_holderGraceDone = false;
        finishTakeover();
        return;
    }
    if (serveLeaseLooksVacant()) {
        // The holder removed its serve.pid and left - the ordinary "the other
        // Desktop quit" hand-off. Take the lease, say nothing: there is nothing
        // here for the user to act on.
        m_holderGraceDone = false;
        finishTakeover();
        tryRelaunchForLease();
        return;
    }
    if (!validateTakeoverHolder())
        return;
    if (!m_holderGraceUntil.hasExpired())
        return;

    // It had its chance.
    m_holderGraceTimer.stop();
    m_holderGraceDone = true;
    if (!m_takeoverRequested) {
        // The owner's failed-connect counter has not tripped yet. Ending a
        // process needs both halves, so stop here and wait to be asked.
        finishTakeover();
        return;
    }
    continueTakeover();
}

void CollectorProcess::requestServeLeaseTakeover()
{
    if (m_stopRequested || m_backendConnected)
        return;
    m_takeoverRequested = true;
    if (m_takeoverBusy)
        return; // folded into the running grace; it will continue from there
    if (m_takeoverAttempts >= kMaxTakeoverAttempts) {
        // The cap bounds ending holders, and only a connection re-arms it. A
        // lease that reads vacant has nothing to end, so our own child is still
        // started, quietly and at the owner's pace; otherwise a holder that
        // left after the cap was spent would leave this Desktop without a
        // Collector until it is restarted (review 2026-12-02 I1-1).
        if (serveLeaseLooksVacant() && !isRunning()) {
            m_takeoverRequested = false;
            qCInfo(lcCollector) << "takeover attempts spent, but the serve lease looks vacant; "
                                   "starting our own child";
            tryRelaunchForLease(/*counted=*/true);
        }
        return;
    }

    if (serveLeaseLooksVacant()) {
        // No live holder to take the lease from: it exited, its serve.pid is
        // stale, or it is old enough not to write one. Our own child just tries
        // for the lease, which is also the ordinary "the first Desktop closed"
        // hand-off. If something is still holding it, that child exits with
        // ERR_ALREADY_RUNNING and the state returns to Reused; the attempt cap
        // and a successful connection bound this.
        m_takeoverRequested = false;
        m_takeoverToasted = false;
        if (tryRelaunchForLease()) {
            emitTakeoverOnce(
                true, tr("未找到占用采集服务的进程，已重新启动采集服务。"));
        }
        return;
    }

    if (serveLeasePidIsFresh()) {
        // It took the lease seconds ago and is never ended that young. Its
        // migrations are already behind it (the Collector writes serve.pid only
        // after them), so the notice claims nothing about the database.
        qCInfo(lcCollector) << "serve-lease holder" << readServeLeasePid() << "is only"
                            << serveLeasePidAgeMs() << "ms old; not ending it";
        if (!m_freshHolderReported) {
            m_freshHolderReported = true;
            m_takeoverToasted = false;
            emitTakeoverOnce(true, tr("采集服务刚刚启动，请稍候。"));
        }
        return;
    }

    if (!m_holderGraceDone || !takeoverHolderUnchanged()) {
        m_holderGraceDone = false;
        beginHolderGrace(readHolderLease());
        return;
    }

    m_takeoverBusy = true;
    m_takeoverToasted = false;
    continueTakeover();
}

void CollectorProcess::continueTakeover()
{
    m_takeoverRequested = false;
    if (m_stopRequested) {
        abortTakeover();
        return;
    }
    if (m_takeoverAttempts >= kMaxTakeoverAttempts) {
        finishTakeover();
        return;
    }
    ++m_takeoverAttempts;
    m_politeKillSent = false;
    if (serveLeaseLooksVacant()) {
        finishTakeover();
        if (tryRelaunchForLease(/*counted=*/true)) {
            emitTakeoverOnce(
                true, tr("未找到占用采集服务的进程，已重新启动采集服务。"));
        }
        return;
    }
    if (serveLeasePidIsFresh()) {
        finishTakeover();
        return;
    }
    if (!validateTakeoverHolder())
        return;
    m_takeoverPid = m_holderLease.pid;

    // serve.pid can be stale and Windows reuses pids, so the pid alone is not
    // evidence. The system task list answers "which image is this pid right
    // now" without this process opening a handle to it
    // (docs/privacy-boundary.md section 4.2).
    listTakeoverHolder(&CollectorProcess::onHolderListed);
}

void CollectorProcess::listTakeoverHolder(void (CollectorProcess::*listed)(const QString &), bool askedAgain)
{
    runTool(QStringLiteral("tasklist.exe"),
            {QStringLiteral("/FI"), QStringLiteral("PID eq %1").arg(m_takeoverPid),
             QStringLiteral("/FO"), QStringLiteral("CSV"), QStringLiteral("/NH")},
            [this, listed, askedAgain](int exitCode, const QString &output) {
        if (m_stopRequested || !m_takeoverBusy || !validateTakeoverHolder())
            return;
        if (exitCode == 0) {
            (this->*listed)(output);
            return;
        }
        // Failed, or killed at its deadline on a busy machine: the empty output
        // says neither that the holder left nor that it is no Collector.
        qCWarning(lcCollector) << "tasklist gave no answer for" << m_takeoverPid << "exit code" << exitCode;
        if (askedAgain) {
            abandonUncertainTakeover();
            return;
        }
        const quint64 generation = m_takeoverGeneration;
        QTimer::singleShot(kHolderProbeMs, this, [this, generation, listed] {
            if (generation == m_takeoverGeneration && !m_stopRequested && m_takeoverBusy
                && validateTakeoverHolder())
                listTakeoverHolder(listed, /*askedAgain=*/true);
        });
    });
}

void CollectorProcess::abandonUncertainTakeover()
{
    const qint64 pid = m_takeoverPid;
    const bool asked = m_politeKillSent;
    finishTakeover();
    if (!asked) {
        // Nothing was done to the holder. continueTakeover() counted this attempt
        // before anything was known, so it is given back.
        if (m_takeoverAttempts > 0)
            --m_takeoverAttempts;
        return;
    }
    // It was asked to leave, and whether it did is not known: the attempt stays
    // counted, so a holder that keeps the task list from answering is not asked
    // without end, and the player is told as much instead of nothing.
    emitTakeoverOnce(false,
                     tr("采集服务被一个没有响应的旧实例（进程 %1）占用，已请求它退出，"
                        "但暂时无法确认它是否已经退出。如果后台服务仍未恢复，请在任务管理器中结束它后重试。")
                         .arg(pid));
}

void CollectorProcess::onHolderListed(const QString &output)
{
    if (!tasklistNamesCollector(output, m_takeoverPid)) {
        // Whatever serve.pid named, it is not a Collector any more.
        finishTakeover();
        if (tryRelaunchForLease(/*counted=*/true)) {
            emitTakeoverOnce(
                true, tr("未找到占用采集服务的进程，已重新启动采集服务。"));
        }
        return;
    }
    // Politely first. taskkill without /F posts WM_CLOSE, which a console
    // Collector will usually ignore - but a holder that can act on it exits
    // through its own shutdown path instead of losing whatever it was writing.
    m_politeKillSent = true;
    runTool(QStringLiteral("taskkill.exe"),
            {QStringLiteral("/PID"), QString::number(m_takeoverPid)},
            [this](int code, const QString &out) { onPoliteKillFinished(code, out); });
}

void CollectorProcess::onPoliteKillFinished(int exitCode, const QString &output)
{
    Q_UNUSED(output)
    if (m_stopRequested || !m_takeoverBusy || !validateTakeoverHolder())
        return;
    if (exitCode == kTaskkillNoSuchProcess) {
        finishTakeover();
        if (tryRelaunchForLease(/*counted=*/true)) {
            emitTakeoverOnce(
                true, tr("未找到占用采集服务的进程，已重新启动采集服务。"));
        }
        return;
    }
    // Whether or not the tool claims to have delivered the request, only the
    // task list can say whether it was acted on.
    const quint64 generation = m_takeoverGeneration;
    QTimer::singleShot(m_politeKillGraceMs, this, [this, generation] {
        if (generation != m_takeoverGeneration || m_stopRequested || !m_takeoverBusy
            || !validateTakeoverHolder())
            return;
        listTakeoverHolder(&CollectorProcess::onHolderRelisted);
    });
}

void CollectorProcess::onHolderRelisted(const QString &output)
{
    if (!tasklistNamesCollector(output, m_takeoverPid)) {
        qCInfo(lcCollector) << "serve-lease holder" << m_takeoverPid
                            << "left on request; starting our own";
        finishTakeover();
        if (tryRelaunchForLease(/*counted=*/true)) {
            emitTakeoverOnce(true,
                             tr("采集服务被一个没有响应的旧实例（进程 %1）占用，"
                                "已请求它退出并重新启动采集服务。")
                                 .arg(m_takeoverPid));
        }
        return;
    }
    runTool(QStringLiteral("taskkill.exe"),
            {QStringLiteral("/PID"), QString::number(m_takeoverPid), QStringLiteral("/F")},
            [this](int code, const QString &out) { onForcedKillFinished(code, out); });
}

void CollectorProcess::onForcedKillFinished(int exitCode, const QString &output)
{
    Q_UNUSED(output)
    if (m_stopRequested || !m_takeoverBusy)
        return;
    const qint64 pid = m_takeoverPid;
    finishTakeover();
    if (!taskkillSucceeded(exitCode)) {
        // An elevated holder refuses access, and on a Chinese Windows it says
        // so in Chinese - which is why this is judged by the exit code.
        qCWarning(lcCollector) << "taskkill refused for" << pid << "exit code" << exitCode;
        emitTakeoverOnce(false,
                         tr("采集服务被没有响应的旧实例（进程 %1）占用，"
                            "本软件无法结束它。请在任务管理器中结束它后重试。")
                             .arg(pid));
        return;
    }
    qCInfo(lcCollector) << "stalled serve-lease holder" << pid << "ended; starting our own";
    if (tryRelaunchForLease(/*counted=*/true)) {
        emitTakeoverOnce(true,
                         tr("采集服务被一个没有响应的旧实例（进程 %1）占用，"
                            "已结束它并重新启动采集服务。")
                             .arg(pid));
    }
}

void CollectorProcess::noteBackendConnected(bool connected)
{
    m_backendConnected = connected;
    if (!connected)
        return;
    if (isRunning()) {
        m_childServed = true;
        m_lastRefusal.clear();
    }
    // A live pipe re-arms the takeover, so a holder that stalls later is asked
    // politely again before anything is ended. It does not reset the restart
    // backoff: a Collector that dies seconds after every connection would be
    // restarted every second (review OH-3); only a child that stayed up for
    // \ref stableRunMs earns that (onFinished).
    m_takeoverAttempts = 0;
    m_vacantRelaunches = 0;
    m_vacantWatchTimer.stop();
    m_holderGraceDone = false;
    m_freshHolderReported = false;
    // Anything still in flight was aimed at a holder that is now answering.
    abortTakeover();
    m_restartTimer.stop();
    if ((m_state == State::Reused || m_state == State::Exited || m_state == State::Idle || m_state == State::Starting)
        && !isRunning())
        setState(State::Reused);
}

void CollectorProcess::onFinished(int exitCode, QProcess::ExitStatus status)
{
    if (m_stopRequested) {
        setState(State::Stopped);
        return;
    }

    const qint64 lifetime = m_startedAt.isValid() ? m_startedAt.elapsed() : 0;

    // The Collector's own answer to "another instance already holds the per-user
    // serve lease". A distinct exit code, so this does not depend on our pipe
    // having connected first: our child can lose that race, and the lifetime
    // guess below would then read a correct refusal as a crash and restart.
    if (status == QProcess::NormalExit && exitCode == kAlreadyRunningExitCode) {
        setState(State::Reused);
        // With no connection up, the holder may be on its way out: it keeps
        // serve.pid until it has released the lease. Watch for that instead
        // of waiting out the owner's reconnect backoff (review 2026-12-02 I5-1).
        if (!m_backendConnected && !m_stopRequested) {
            // One window, opened by the first exit 4. A child the watch started
            // that exits 4 again found the lease held by an instance that has no
            // serve.pid - still migrating its database, or an older build - so
            // it neither extends the window nor is followed at once: each
            // further relaunch waits twice as long as the one before (review
            // 2026-12-02 RV-DC-3).
            if (m_vacantRelaunches == 0 && m_vacantWatchUntil.hasExpired())
                m_vacantWatchUntil = QDeadlineTimer(m_vacantWatchWindowMs);
            if (!m_vacantWatchUntil.hasExpired()) {
                const auto shift = static_cast<unsigned>(qMin(m_vacantRelaunches, kMaxVacantRelaunches));
                m_vacantWatchTimer.setInterval(static_cast<int>(static_cast<unsigned>(m_vacantWatchMs) << shift));
                m_vacantWatchTimer.start();
            }
        }
        return;
    }

    // The lease is held by an instance that did not answer a GetVersion probe:
    // nobody serves the pipe, so neither waiting nor restarting our child helps.
    // Silence is not evidence that the holder is dead - one that is still
    // starting up or shutting down looks the same - so this only asks through
    // the stop event and watches; ending it is left to the owner's
    // failed-connect counter.
    if (status == QProcess::NormalExit && exitCode == kUnresponsiveHolderExitCode) {
        const auto generation = m_generationAtLaunch;
        const auto lease = m_leaseAtLaunch;
        if (m_backendConnected || m_takeoverGeneration != generation || readHolderLease() != lease) {
            setState(State::Reused);
            return;
        }
        setState(State::Reused, LiveText([] { return tr("占用者无响应"); }));
        // Queued: the grace can start our own child, and starting a QProcess
        // from inside its own finished() slot is not a thing to rely on.
        QTimer::singleShot(0, this, [this, lease, generation] {
            if (generation == m_takeoverGeneration)
                beginHolderGrace(lease);
        });
        return;
    }

    // Older Collectors have no such code. A short-lived non-zero exit while our
    // pipe is connected means the same thing and must not trigger a restart loop.
    if (m_backendConnected && lifetime < shortLivedMs()) {
        setState(State::Reused);
        return;
    }

    // Exits no restart can cure: our own command line, or a database / data
    // folder the Collector refused before it ever served. Restarting reads the
    // same file again and only repeats the toast (review OH-3 / OF-1).
    collectStderr();
    if (status == QProcess::NormalExit
        && (exitCode == kBadArgumentsExitCode
            || (exitCode == kCannotServeExitCode && !m_childServed))) {
        refuseStart(LiveText([exitCode, tail = m_stderrTail] { return exitExplanation(exitCode, tail); }),
                    /*retryLater=*/exitCode == kCannotServeExitCode);
        return;
    }

    // A child that stayed up for a good while earns a fresh backoff; one that
    // keeps dying soon after every start keeps backing off further.
    if (lifetime >= m_stableRunMs)
        m_backoffMs = minBackoffMs();

    const bool crashed = status == QProcess::CrashExit;
    setState(State::Exited, LiveText([crashed, exitCode] {
        return crashed ? tr("崩溃") : tr("代码 %1").arg(exitCode);
    }));
    scheduleRestart();
}

QString CollectorProcess::exitExplanation(int exitCode, const QByteArray &stderrTail)
{
    if (exitCode == kBadArgumentsExitCode) {
        // The usage text that follows is for a person at a console; what the
        // player can do is reinstall, so both halves are the same version.
        return tr("采集服务无法识别本软件给出的启动参数，两部分的版本可能不一致，"
                  "请重新安装本软件。");
    }
    // The Collector prints "<ERR_CODE>: <sentence>" for its own refusals and
    // "failed: <sentence>" for an I/O failure, as its last line. A sentence from
    // its catalogue is announced on the line before by "MR-TEXT <TextRef JSON>"
    // (contracts/collector-texts.md §2.2), which renders it in the interface
    // language; the last line's Chinese is shown when that cannot be read.
    static const QLatin1String kTextPrefix("MR-TEXT ");
    const QStringList lines =
        QString::fromUtf8(stderrTail).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QString chinese;
    QVariant ref;
    for (const QString &line : lines | std::views::reverse) {
        QString text = line.trimmed();
        if (text.isEmpty())
            continue;
        if (text.startsWith(kTextPrefix)) {
            if (!ref.isValid()) {
                const QJsonDocument json = QJsonDocument::fromJson(text.mid(kTextPrefix.size()).toUtf8());
                // An unreadable announcement is skipped, never shown: it is not a sentence.
                ref = json.isObject() ? QVariant(json.object().toVariantMap()) : QVariant(false);
            }
            continue;
        }
        if (!chinese.isEmpty())
            continue;
        static const QRegularExpression kPrefix(QStringLiteral("^(?:ERR_[A-Z0-9_]+|failed)\\s*:\\s*"));
        text.remove(kPrefix);
        chinese = text;
    }
    if (!chinese.isEmpty())
        return collector_text::render(ref, chinese);
    // No Chinese line to fall back on: the announcement alone, when it renders.
    if (const QString rendered = collector_text::render(ref); !rendered.isEmpty())
        return rendered;
    return tr("采集服务无法打开数据库或数据目录（代码 %1），详情见本机日志。")
        .arg(exitCode);
}

void CollectorProcess::refuseStart(const LiveText &reason, bool retryLater)
{
    const QString text = reason.text();
    qCWarning(lcCollector) << "collector refused to start:" << text;
    m_restartTimer.stop();
    m_startRefused = true;
    m_state = State::Exited;
    m_detail = reason;
    if (retryLater)
        m_refusedRetryTimer.start();
    Q_EMIT stateChanged();
    // A quiet retry refused for the same reason has nothing new to say.
    if (text == m_lastRefusal)
        return;
    m_lastRefusal = text;
    Q_EMIT startRefused(text);
}

void CollectorProcess::scheduleRestart()
{
    if (m_stopRequested || !isAvailable() || m_restartTimer.isActive())
        return;
    m_scheduledDelayMs = m_backoffMs;
    m_restartTimer.start(m_scheduledDelayMs);
    // Emitted so the shell can re-render "N 秒后重启" while the timer runs.
    Q_EMIT stateChanged();
    m_backoffMs = qMin(m_backoffMs * 2, maxBackoffMs());
}

} // namespace mr
