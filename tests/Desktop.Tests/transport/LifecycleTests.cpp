// Collector startup, restart backoff, IPC connections and compatibility with older settings.
#include "DesktopTestRunner.h"
#include "TestNamedPipe.h"
#include "ScopedEnvironmentVariable.h"
#include "CollectorStubTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "BuildFlavour.h"
#include "CollectorProcess.h"
#include "CollectorText.h"
#include "CollectorTextTestSupport.h"
#include "IBackend.h"
#include "IpcClient.h"
#include "PipeName.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QPointer>
#include <QProcess>
#include <QTemporaryDir>
#include <QMetaEnum>
#include <QTest>
#include <QVariant>

#include <array>
#include <chrono>
#include <utility>

namespace {

/// A program that exists, starts, and exits immediately.
///
/// CollectorProcess always passes "--serve", so the stub has to be something
/// that refuses an unknown switch and quits rather than waiting for input;
/// hostname.exe prints a usage line and exits in well under a second. It stands
/// in for a Collector that dies right after launch.
QString shortLivedProgram()
{
#ifdef Q_OS_WIN
    const QString candidate =
        QDir(qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows")))
            .absoluteFilePath(QStringLiteral("System32/hostname.exe"));
    return QFileInfo::exists(candidate) ? candidate : QString();
#else
    return QStringLiteral("/bin/true");
#endif
}

/// A Collector stand-in that runs until its standard input is closed and then
/// exits with code 1 - a crash at a moment the test chooses.
QString crashOnRequestProgram(const QString &directory)
{
#ifdef Q_OS_WIN
    return mrtest::writeStubScript(directory, QStringLiteral("crash-on-request.cmd"),
                                   QByteArrayLiteral("pause > nul\r\nexit /b 1\r\n"));
#else
    Q_UNUSED(directory)
    return QString();
#endif
}

/// Make the supervised child crash now: close the standard input its stub
/// waits on.
void crashChild(mr::CollectorProcess &collector)
{
    if (auto *process = collector.findChild<QProcess *>())
        process->closeWriteChannel();
}

using mrtest::launchesIn;
using mrtest::refusingProgram;

/// A backend whose *child* fails every request still in flight when it is
/// destroyed - which is exactly the shape IpcBackend has: the IpcClient that
/// owns the pending table is a child object, and QObject deletes children from
/// inside ~QObject, after the backend's own destructor body has run.
class ClosingChannel : public QObject
{
public:
    using QObject::QObject;
    ~ClosingChannel() override
    {
        for (const QPointer<mr::BackendReply> &reply : std::as_const(pending)) {
            if (reply) {
                reply->fail(QStringLiteral("ERR_INTERNAL"),
                            QString::fromUtf8("与后台服务的连接已关闭。"));
            }
        }
    }
    QList<QPointer<mr::BackendReply>> pending;
};

class ClosingBackend final : public mr::IBackend
{
public:
    ClosingBackend() : m_channel(new ClosingChannel(this)) {}
    QString backendName() const override { return QStringLiteral("ipc"); }
    bool isConnected() const override { return true; }
    mr::BackendReply *request(const QString &messageType,
                              const QJsonObject & = {}) override
    {
        auto *reply = new mr::BackendReply(QStringLiteral("test"), messageType, this);
        m_channel->pending.append(reply);
        return reply;
    }

private:
    ClosingChannel *m_channel;
};

class LifecycleTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void settingsAreOnlyEverWrittenInsideTheTestRoot();
    void missingExecutableNeverLaunchesAnything();
    void theCollectorIsAlwaysToldOurProcessIdSoItCannotBeOrphaned();
    void unexpectedExitRestartsWithAGrowingBackoff();
    void aConnectedBackendStopsTheRestartLoop();
    void stopCancelsAPendingRestart();
    void aFailedRequestFromADestroyedBackendNeverReachesAController();
    void aReleaseBuildLaunchesOnlyTheCollectorBesideIt();
    void theMissingStateSpeaksToPlayers();
    void theCollectorDataDirectoryIsTheRealOneEvenInQtTestMode();
    void thisBuildLaunchesItsChildTheWayItsFlavourSays();
    void aRefusedStartIsReportedInsteadOfRestarted_data();
    void aRefusedStartIsReportedInsteadOfRestarted();
    void exitReasonsAreTheCollectorsOwnWords_data();
    void exitReasonsAreTheCollectorsOwnWords();
    void anMrTextLineShowsTheSentenceInTheInterfaceLanguage();
    void aChildThatCannotBeStartedIsTriedOnceMore();
    void aRefusedStartIsTriedAgainQuietlyUntilItSucceeds();
    void aCollectorThatKeepsDyingAfterConnectingBacksOffFurther();
    void aCollectorThatStayedUpStartsTheBackoffAgain();
    void theClientConnectsToAPipeThisUserServes();
    void theClientRefusesAPipeServedByAnotherAccount();
    void aRequestThatNeverLeftTheClientSaysSo();
    void aMockRunNeverTouchesThePlayersSettings();
    void exportsAndBackupsGetTheirOwnDeadline();
    void everyAnswerTheCollectorDefersGetsAnExtendedDeadline();
    void aSettingsFileWithTheRetiredConfirmationStillLoads();
};
} // namespace

/// Two slots below remove AppSettings::filePath(). This is the guard that the
/// path they remove is the throw-away one and never the user's own settings.
void LifecycleTests::settingsAreOnlyEverWrittenInsideTheTestRoot()
{
    QVERIFY(QStandardPaths::isTestModeEnabled());
    const QString settingsFile = QDir::fromNativeSeparators(mr::AppSettings::filePath());
    const QString testRoot = QDir::fromNativeSeparators(
        QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation));
    QVERIFY(!testRoot.isEmpty());
    QVERIFY2(settingsFile.startsWith(testRoot, Qt::CaseInsensitive),
             qPrintable(QStringLiteral("settings resolve to %1, outside the test root %2")
                            .arg(settingsFile, testRoot)));
}

void LifecycleTests::missingExecutableNeverLaunchesAnything()
{
    // Collector states remain visible to Qt by the established names and numbers.
    const QMetaEnum states = QMetaEnum::fromType<mr::CollectorProcess::State>();
    QVERIFY(states.isValid());
    constexpr std::array<const char *, 7> keys{
        "Missing", "Idle", "Starting", "Running", "Reused", "Exited", "Stopped"};
    QCOMPARE(states.keyCount(), static_cast<int>(keys.size()));
    for (std::size_t index = 0; index < keys.size(); ++index) {
        const int expected = static_cast<int>(index);
        QCOMPARE(states.keyToValue(keys.at(index)), expected);
        const auto state = static_cast<mr::CollectorProcess::State>(index);
        QCOMPARE(QVariant::fromValue(state).toInt(), expected);
        QCOMPARE(QVariant::fromValue(state).value<mr::CollectorProcess::State>(), state);
    }

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString absent =
        QDir(directory.path()).absoluteFilePath(QStringLiteral("no-such-collector.exe"));

    mr::CollectorProcess collector(absent, nullptr);
    QVERIFY(!collector.isAvailable());
    QCOMPARE(collector.stateToken(), QStringLiteral("missing"));

    collector.start();
    QVERIFY(!collector.isRunning());
    QCOMPARE(collector.stateToken(), QStringLiteral("missing"));
    QCOMPARE(collector.restartCount(), 0);
    // A missing binary is a layout problem, not something to retry forever.
    QVERIFY(!collector.restartPending());
}

void LifecycleTests::theCollectorIsAlwaysToldOurProcessIdSoItCannotBeOrphaned()
{
    // stop() covers the orderly exit. Nothing covers a hard kill, so the child
    // is handed our pid at launch and watches it: that is the only thing
    // standing between "Desktop force-killed" and "Collector still serving a
    // pipe nobody is connected to, holding the per-user serve lease".
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub =
        QDir(directory.path()).absoluteFilePath(QStringLiteral("collector-stub.exe"));

    mr::CollectorProcess collector(stub, nullptr);
    const QStringList arguments = collector.processArguments();

    QVERIFY(arguments.contains(QStringLiteral("--serve")));
    const qsizetype flag = arguments.indexOf(QStringLiteral("--parent-pid"));
    QVERIFY2(flag >= 0, "the collector must be launched with --parent-pid");
    QVERIFY(flag + 1 < arguments.size());

    bool numeric = false;
    const qint64 pid = arguments.at(flag + 1).toLongLong(&numeric);
    QVERIFY(numeric);
    QCOMPARE(pid, QCoreApplication::applicationPid());

    // The watchdog's pid-recycling guard needs our start time as well.
    const qsizetype startFlag = arguments.indexOf(QStringLiteral("--parent-start-time"));
    QVERIFY2(startFlag >= 0, "the collector must be told the parent's start time");
    QVERIFY(startFlag + 1 < arguments.size());
    bool ticksNumeric = false;
    const qulonglong ticks = arguments.at(startFlag + 1).toULongLong(&ticksNumeric);
    QVERIFY(ticksNumeric);
    // Later than 2020-01-01 as .NET UTC ticks and not in the future.
    QVERIFY(ticks > 637134336000000000ULL);
    const qulonglong nowTicks =
        (static_cast<qulonglong>(QDateTime::currentDateTimeUtc().toMSecsSinceEpoch()) * 10000ULL)
        + 621355968000000000ULL;
    QVERIFY(ticks <= nowTicks);
}

void LifecycleTests::unexpectedExitRestartsWithAGrowingBackoff()
{
    const QString program = shortLivedProgram();
    if (program.isEmpty())
        QSKIP("No short-lived stub program available on this machine.");

    mr::CollectorProcess collector(program, nullptr);
    QVERIFY(collector.isAvailable());

    QSignalSpy restarts(&collector, &mr::CollectorProcess::restarted);
    collector.start();

    // The stub exits on its own; the supervisor must schedule a restart rather
    // than leaving the Desktop permanently without a Collector.
    QTRY_VERIFY_WITH_TIMEOUT(collector.restartPending(), 10000);
    QCOMPARE(collector.stateToken(), QStringLiteral("exited"));
    QVERIFY(collector.statusText().contains(QStringLiteral("重试启动")));

    QTRY_VERIFY_WITH_TIMEOUT(restarts.count() >= 2, 15000);
    QCOMPARE(restarts.at(0).at(0).toInt(), 1);
    QCOMPARE(restarts.at(0).at(1).toInt(), mr::CollectorProcess::minBackoffMs());
    // Exponential, and never below the first delay.
    QCOMPARE(restarts.at(1).at(0).toInt(), 2);
    QVERIFY(restarts.at(1).at(1).toInt() > restarts.at(0).at(1).toInt());
    QVERIFY(restarts.at(1).at(1).toInt() <= mr::CollectorProcess::maxBackoffMs());

    collector.stop();
    QVERIFY(!collector.isRunning());
}

void LifecycleTests::aConnectedBackendStopsTheRestartLoop()
{
    const QString program = shortLivedProgram();
    if (program.isEmpty())
        QSKIP("No short-lived stub program available on this machine.");

    mr::CollectorProcess collector(program, nullptr);
    QSignalSpy restarts(&collector, &mr::CollectorProcess::restarted);

    // This is the "another instance already holds the serve lease" case: our
    // child exits immediately, but the pipe is served, so restarting would be
    // a pointless loop.
    collector.noteBackendConnected(true);
    collector.start();

    QTRY_COMPARE_WITH_TIMEOUT(collector.stateToken(), QStringLiteral("reused"), 10000);
    QTest::qWait(mr::CollectorProcess::minBackoffMs() * 3);
    QCOMPARE(restarts.count(), 0);
    QCOMPARE(collector.restartCount(), 0);
    QVERIFY(collector.statusText().contains(QStringLiteral("已有后台服务")));
}

void LifecycleTests::stopCancelsAPendingRestart()
{
    const QString program = shortLivedProgram();
    if (program.isEmpty())
        QSKIP("No short-lived stub program available on this machine.");

    mr::CollectorProcess collector(program, nullptr);
    QSignalSpy restarts(&collector, &mr::CollectorProcess::restarted);
    collector.start();

    QTRY_VERIFY_WITH_TIMEOUT(collector.restartPending(), 10000);
    collector.stop();

    QVERIFY(!collector.restartPending());
    QCOMPARE(collector.stateToken(), QStringLiteral("stopped"));
    QTest::qWait(mr::CollectorProcess::minBackoffMs() * 3);
    // A deliberate stop is never undone by the backoff.
    QCOMPARE(restarts.count(), 0);
}

/// IpcClient fails every request still in flight from its own destructor, and
/// that destructor runs from inside ~QObject of the backend - after the
/// backend's own destructor body. A controller callback that reached for
/// m_backend there was calling a pure virtual on an object whose dynamic type
/// was already QObject (review finding M-1).
void LifecycleTests::aFailedRequestFromADestroyedBackendNeverReachesAController()
{
    QFile::remove(mr::AppSettings::filePath());
    mr::AppSettings settings;

    auto *backend = new ClosingBackend;
    auto *controller = new mr::AppController(backend, &settings);
    // Let the start-up refresh put its requests on the wire; none of them are
    // ever answered, so they are all still pending.
    QTest::qWait(60);

    // The backend goes first, as it does when both are children of the
    // application object.
    delete backend;
    QTest::qWait(60);
    delete controller;
    QTest::qWait(20);

    // Reaching here at all is the assertion: the failure callbacks ran with a
    // half-destroyed backend and must not have touched it.
    QVERIFY(true);
    QFile::remove(mr::AppSettings::filePath());
}

/// A release build starts the Collector that was installed beside it and
/// nothing else (review OH-8): not one named by the environment, and not one
/// found by walking up into a source tree - on an install under D:\ that walk
/// reaches a user-writable drive root, where anybody can plant a program.
void LifecycleTests::aReleaseBuildLaunchesOnlyTheCollectorBesideIt()
{
#ifdef MR_DEV_COLLECTOR_DISCOVERY
    QSKIP("compiled with MR_DEV_COLLECTOR_DISCOVERY: a developer build, which honours the override");
#endif
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString planted =
        QDir(directory.path()).absoluteFilePath(QStringLiteral("planted.exe"));
    QFile file(planted);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();

    const QString resolved = [&planted] {
        const mrtest::ScopedEnvironmentVariable collectorPath("MR_COLLECTOR_PATH", QFile::encodeName(planted));
        return mr::CollectorProcess::resolveDefaultExecutable();
    }();

    QCOMPARE(QFileInfo(resolved).fileName(), QStringLiteral("MentorRecorder.Collector.exe"));
    const QString folder = QDir::cleanPath(QFileInfo(resolved).absolutePath());
    const QString appDir = QDir::cleanPath(QCoreApplication::applicationDirPath());
    QVERIFY2(folder.compare(appDir, Qt::CaseInsensitive) == 0
                 || folder.compare(appDir + QStringLiteral("/collector"), Qt::CaseInsensitive) == 0,
             qPrintable(resolved));
}

/// The title bar shows this to players: no build script, CMake option or
/// environment variable (review OH-8, docs/ui-design.md §4.8).
void LifecycleTests::theMissingStateSpeaksToPlayers()
{
#ifdef MR_DEV_COLLECTOR_DISCOVERY
    QSKIP("compiled with MR_DEV_COLLECTOR_DISCOVERY: a developer build names its build steps");
#endif
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    mr::CollectorProcess collector(
        QDir(directory.path()).absoluteFilePath(QStringLiteral("MentorRecorder.Collector.exe")),
        nullptr);
    QCOMPARE(collector.stateToken(), QStringLiteral("missing"));
    const QString text = collector.statusText();
    QVERIFY2(text.contains(QString::fromUtf8("重新安装")), qPrintable(text));
    for (const char *developerWord : {"build.ps1", "CMake", "MR_COLLECTOR_PATH",
                                      "MR_STAGE_COLLECTOR", "scripts/"}) {
        QVERIFY2(!text.contains(QLatin1String(developerWord)), qPrintable(text));
    }
}

/// QStandardPaths' test mode - which every screenshot run switches on so it
/// cannot touch the user's desktop.ini - must not move where the Desktop looks
/// for the Collector's serve.pid (review OH-7). The Collector writes it under
/// the real %LOCALAPPDATA%; looking under ...\qttest made a screenshot run's
/// quit kill a Collector holding the user's database.
void LifecycleTests::theCollectorDataDirectoryIsTheRealOneEvenInQtTestMode()
{
#ifndef Q_OS_WIN
    QSKIP("%LOCALAPPDATA% is a Windows location.");
#else
    QVERIFY(QStandardPaths::isTestModeEnabled());
    const QString directory = [] {
        const mrtest::ScopedEnvironmentVariable noDataDirectory("MR_DATA_DIR", std::nullopt);
        return mr::CollectorProcess::collectorDataDirectory();
    }();

    const QString local = qEnvironmentVariable("LOCALAPPDATA");
    QVERIFY(!local.isEmpty());
    QVERIFY2(!directory.contains(QStringLiteral("qttest"), Qt::CaseInsensitive),
             qPrintable(directory));
    // The flavour's own folder: MentorRecorder-dev for a development build.
    QCOMPARE(QDir::cleanPath(directory).toLower(),
             QDir::cleanPath(QDir(local).absoluteFilePath(mr::build::dataFolderName()))
                 .toLower());
#endif
}

/// A development build hands its child the development data root and names
/// its own pipe; a distribution build launches the child exactly as before,
/// with nothing added to the command line or the environment. The rules
/// themselves are covered for both flavours in BuildFlavourTests; this pins
/// what the real supervisor does in the flavour it was compiled as.
void LifecycleTests::thisBuildLaunchesItsChildTheWayItsFlavourSays()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub =
        QDir(directory.path()).absoluteFilePath(QStringLiteral("collector-stub.exe"));

    mr::CollectorProcess collector(stub, nullptr);
    const QStringList arguments = collector.processArguments();
    const QProcessEnvironment environment = collector.processEnvironment();
    const qsizetype pipeFlag = arguments.indexOf(QStringLiteral("--pipe"));

    if (mr::build::isDevelopmentBuild()) {
        // CTest points MR_DATA_DIR at a throw-away folder; whatever it is, the
        // child is told the same root we would read serve.pid from, on top of
        // our own environment rather than instead of it.
        QCOMPARE(environment.value(QStringLiteral("MR_DATA_DIR")),
                 QDir::toNativeSeparators(mr::CollectorProcess::collectorDataDirectory()));
        QVERIFY(environment.contains(QStringLiteral("PATH")));

        const QString pipe = mr::ipc::currentUserPipeName();
        if (pipe.isEmpty())
            QSKIP("The user's SID is not readable here.");
        QVERIFY2(pipeFlag >= 0, "a development build must name its own pipe to the child");
        QVERIFY(pipeFlag + 1 < arguments.size());
        QCOMPARE(arguments.at(pipeFlag + 1), pipe);
        QVERIFY2(pipe.endsWith(QStringLiteral(".dev.v1")), qPrintable(pipe));
    } else {
        QCOMPARE(pipeFlag, -1);
        QVERIFY(!arguments.contains(QStringLiteral("--db")));
        QCOMPARE(environment.value(QStringLiteral("PATH")), qEnvironmentVariable("PATH"));
    }
}

void LifecycleTests::aRefusedStartIsReportedInsteadOfRestarted_data()
{
    QTest::addColumn<int>("exitCode");
    QTest::addColumn<QByteArray>("stderrLine");
    QTest::addColumn<QString>("expected");
    // ERR_DB_INTEGRITY and friends: the database or the data folder refused
    // the start, and a restart reads the same file again.
    QTest::newRow("database")
        << 3 << QByteArrayLiteral("ERR_DB_INTEGRITY: database check failed, copy the file first")
        << QStringLiteral("database check failed, copy the file first");
    // The command line is ours; it is the same on every restart.
    QTest::newRow("arguments")
        << 2 << QByteArrayLiteral("unknown option --serve")
        << QString::fromUtf8("重新安装");
}

/// Exit codes no restart can cure stop the loop, and the Collector's own
/// explanation reaches the player instead of 「已退出（代码 3），N 秒后重启」
/// forever (review OH-3 / OF-1).
void LifecycleTests::aRefusedStartIsReportedInsteadOfRestarted()
{
    QFETCH(int, exitCode);
    QFETCH(QByteArray, stderrLine);
    QFETCH(QString, expected);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub = refusingProgram(directory.path(), exitCode, stderrLine);
    if (stub.isEmpty())
        QSKIP("No way to fake a refused start on this machine.");

    mr::CollectorProcess collector(stub, nullptr);
    QSignalSpy refused(&collector, &mr::CollectorProcess::startRefused);
    QSignalSpy restarts(&collector, &mr::CollectorProcess::restarted);
    collector.start();

    QTRY_COMPARE_WITH_TIMEOUT(refused.count(), 1, 10000);
    QTest::qWait(mr::CollectorProcess::minBackoffMs() * 3);
    QCOMPARE(restarts.count(), 0);
    QVERIFY(!collector.restartPending());
    QVERIFY(collector.isStartRefused());
    QCOMPARE(launchesIn(directory.path()), 1);
    QCOMPARE(collector.stateToken(), QStringLiteral("exited"));
    const QString message = refused.at(0).at(0).toString();
    QVERIFY2(message.contains(expected), qPrintable(message));
    QVERIFY2(!message.contains(QLatin1String("ERR_")), qPrintable(message));
    QVERIFY2(collector.statusText().contains(expected), qPrintable(collector.statusText()));
}

void LifecycleTests::exitReasonsAreTheCollectorsOwnWords_data()
{
    QTest::addColumn<int>("exitCode");
    QTest::addColumn<QByteArray>("stderrTail");
    QTest::addColumn<QString>("expected");
    QTest::newRow("collector-exception")
        << 3
        << QByteArray("collector v1\r\nERR_DB_INTEGRITY: "
                      + QString::fromUtf8("数据库完整性校验失败：D:\\data\\mentor.db。请先复制一份留底。")
                            .toUtf8()
                      + "\r\n")
        << QString::fromUtf8("数据库完整性校验失败：D:\\data\\mentor.db。请先复制一份留底。");
    QTest::newRow("io-failure")
        << 3 << QByteArray("failed: " + QString::fromUtf8("无法写入日志目录，采集服务未启动。").toUtf8())
        << QString::fromUtf8("无法写入日志目录，采集服务未启动。");
    QTest::newRow("silent-refusal") << 3 << QByteArray() << QString::fromUtf8("本机日志");
    QTest::newRow("bad-arguments")
        << 2 << QByteArrayLiteral("Unknown option.\nUsage: ...") << QString::fromUtf8("重新安装");
    // contracts/collector-texts.md §2.2: the catalogue reference on the line before.
    // Simplified Chinese renders exactly the Collector's sentence; the MR-TEXT line
    // itself is never shown.
    const QByteArray busy = QString::fromUtf8("数据库正忙，请稍后重试。").toUtf8();
    QTest::newRow("mr-text")
        << 3 << QByteArray("MR-TEXT {\"key\":\"database.busy\"}\r\nERR_DB_BUSY: " + busy + "\r\n")
        << QString::fromUtf8("数据库正忙，请稍后重试。");
    // A key this build does not know (a newer Collector), or a line that is not a
    // reference at all: the last line's Chinese, as before the catalogue.
    QTest::newRow("mr-text-unknown-key")
        << 3 << QByteArray("MR-TEXT {\"key\":\"startup.brand_new\"}\nERR_DB_BUSY: " + busy)
        << QString::fromUtf8("数据库正忙，请稍后重试。");
    QTest::newRow("mr-text-malformed")
        << 3 << QByteArray("MR-TEXT {\"key\":\nERR_DB_BUSY: " + busy)
        << QString::fromUtf8("数据库正忙，请稍后重试。");
    QTest::newRow("mr-text-missing-argument")
        << 3 << QByteArray("MR-TEXT {\"key\":\"ipc.field.missing\"}\nERR_DB_BUSY: " + busy)
        << QString::fromUtf8("数据库正忙，请稍后重试。");
}

/// What the player reads after a refused start: the Collector's sentence with
/// its error token and prefix dropped, or a sentence of ours when it said
/// nothing usable.
void LifecycleTests::exitReasonsAreTheCollectorsOwnWords()
{
    QFETCH(int, exitCode);
    QFETCH(QByteArray, stderrTail);
    QFETCH(QString, expected);
    const QString reason = mr::CollectorProcess::exitExplanation(exitCode, stderrTail);
    QVERIFY2(reason.contains(expected), qPrintable(reason));
    QVERIFY2(!reason.contains(QLatin1String("ERR_")), qPrintable(reason));
    QVERIFY2(!reason.startsWith(QLatin1String("failed")), qPrintable(reason));
    QVERIFY2(!reason.contains(QLatin1String("MR-TEXT")), qPrintable(reason));
}

/// The last MR-TEXT line of the tail names the sentence by key, so a refused
/// start reads in the interface language - and, kept as a recipe, follows a
/// later switch, because the tail is read again whenever the text is shown.
void LifecycleTests::anMrTextLineShowsTheSentenceInTheInterfaceLanguage()
{
    const QByteArray tail = QByteArray(
        "MR-TEXT {\"key\":\"ipc.internal_error\"}\r\n"
        "ERR_INTERNAL: old\r\n"
        "MR-TEXT {\"key\":\"ipc.field.missing\",\"args\":{\"field\":\"database_path\"}}\r\n"
        "ERR_BAD_REQUEST: ")
        + QString::fromUtf8("缺少必填字段 database_path。").toUtf8() + "\r\n";
    QCOMPARE(mr::CollectorProcess::exitExplanation(3, tail), QString::fromUtf8("缺少必填字段 database_path。"));

    QString translated;
    QString unknown;
    QString alone;
    {
        const mrtest::MarkedLanguage language;
        translated = mr::CollectorProcess::exitExplanation(3, tail);
        // Unknown to this build: the Chinese, never a guess.
        unknown = mr::CollectorProcess::exitExplanation(
            3, QByteArray("MR-TEXT {\"key\":\"no.such_key\"}\nERR_X: ") + QString::fromUtf8("中文。").toUtf8());
        // An announcement with no sentence after it still has its words.
        alone = mr::CollectorProcess::exitExplanation(3, QByteArray(R"(MR-TEXT {"key":"database.busy"})"));
    }

    QCOMPARE(translated, mrtest::marked("ipc.field.missing", QString::fromUtf8("缺少必填字段 database_path。")));
    QCOMPARE(unknown, QString::fromUtf8("中文。"));
    QCOMPARE(alone, mrtest::marked("database.busy", QString::fromUtf8("数据库正忙，请稍后重试。")));
    QVERIFY(mr::collector_text::knows(QStringLiteral("ipc.field.missing")));

    // The shape of contracts/collector-texts.md §2.2, with a path argument that is
    // shown as written in every language. Kept as a recipe by refuseStart(), the
    // tail is read again on every reading, so a later switch is followed too.
    const QString path = QStringLiteral("D:\\MentorRecorder\\data\\mentor.db");
    const QVariantMap locked = mrtest::textRef("startup.db_locked", {{QStringLiteral("path"), path}});
    const QString lockedChinese = mr::collector_text::chinese(locked);
    QVERIFY(lockedChinese.endsWith(path));
    const QByteArray lockedTail =
        QByteArray("MR-TEXT {\"key\":\"startup.db_locked\",\"args\":{\"path\":\"D:\\\\MentorRecorder\\\\data\\\\mentor.db\"}}\r\n"
                   "ERR_DB_LOCKED: ")
        + lockedChinese.toUtf8() + "\r\n";
    QCOMPARE(mr::CollectorProcess::exitExplanation(3, lockedTail), lockedChinese);
    const mrtest::MarkedLanguage language;
    QCOMPARE(mr::CollectorProcess::exitExplanation(3, lockedTail), mrtest::marked("startup.db_locked", lockedChinese));
}

/// A launch Windows refuses outright is retried once - a scanner may have held
/// the file - and then reported rather than retried every half minute.
void LifecycleTests::aChildThatCannotBeStartedIsTriedOnceMore()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString notAProgram =
        QDir(directory.path()).absoluteFilePath(QStringLiteral("not-a-program.exe"));
    QFile file(notAProgram);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("this is not an executable");
    file.close();

    mr::CollectorProcess collector(notAProgram, nullptr);
    QSignalSpy refused(&collector, &mr::CollectorProcess::startRefused);
    // Both signals end up as a toast, and the later one replaces the earlier:
    // nothing may claim 「已自动重启」 after the launch was refused.
    QStringList order;
    QObject::connect(&collector, &mr::CollectorProcess::restarted, &collector,
                     [&order] { order << QStringLiteral("restarted"); });
    QObject::connect(&collector, &mr::CollectorProcess::startRefused, &collector,
                     [&order] { order << QStringLiteral("refused"); });
    collector.start();

    QTRY_COMPARE_WITH_TIMEOUT(refused.count(), 1, 10000);
    QTest::qWait(mr::CollectorProcess::minBackoffMs() * 4);
    QCOMPARE(refused.count(), 1);
    QCOMPARE(order.last(), QStringLiteral("refused"));
    QVERIFY(order.count(QStringLiteral("restarted")) <= 1);
    QVERIFY(!collector.restartPending());
    QVERIFY(collector.isStartRefused());
}

/// Exit 3 is not always permanent: the database or the log folder can be held
/// for a while by a scanner or a backup program. A refused start is therefore
/// tried again, minutes apart and without telling the player the same thing
/// again, and the program records again once the cause is gone - without a
/// restart of the Desktop.
void LifecycleTests::aRefusedStartIsTriedAgainQuietlyUntilItSucceeds()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub = refusingProgram(
        directory.path(), 3, QByteArrayLiteral("ERR_DB_BUSY: the database is held by another program"));
    if (stub.isEmpty())
        QSKIP("No way to fake a refused start on this machine.");

    mr::CollectorProcess collector(stub, nullptr);
    collector.setRefusedRetryMsForTest(400);
    QSignalSpy refused(&collector, &mr::CollectorProcess::startRefused);
    QSignalSpy restarts(&collector, &mr::CollectorProcess::restarted);
    collector.start();
    QTRY_COMPARE_WITH_TIMEOUT(refused.count(), 1, 10000);

    // Tried again, refused again: once on screen is enough.
    QTRY_VERIFY_WITH_TIMEOUT(launchesIn(directory.path()) >= 2, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(collector.isStartRefused(), 5000);
    QCOMPARE(refused.count(), 1);
    QCOMPARE(restarts.count(), 0);

    // The cause goes away; the next quiet retry starts it for good.
    QVERIFY(!mrtest::writeStubScript(directory.path(), QFileInfo(stub).fileName(),
                                     QByteArrayLiteral("pause > nul\r\n")).isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(collector.stateToken() == QStringLiteral("running"), 10000);
    QVERIFY(!collector.isStartRefused());
    QCOMPARE(restarts.count(), 0);
    collector.stop();
}

/// A Collector that crashes a few seconds after the Desktop connected to it
/// must not be restarted every second forever: the connection is not evidence
/// that the child is healthy, so it must not reset the backoff (review OH-3).
void LifecycleTests::aCollectorThatKeepsDyingAfterConnectingBacksOffFurther()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub = crashOnRequestProgram(directory.path());
    if (stub.isEmpty())
        QSKIP("No crash-on-request stub available on this machine.");

    mr::CollectorProcess collector(stub, nullptr);
    QSignalSpy restarts(&collector, &mr::CollectorProcess::restarted);
    collector.start();
    for (int cycle = 0; cycle < 2; ++cycle) {
        QTRY_VERIFY_WITH_TIMEOUT(collector.isRunning(), 10000);
        // Our child serves the pipe and the Desktop connects to it...
        collector.noteBackendConnected(true);
        QTest::qWait(mr::CollectorProcess::shortLivedMs() + 300);
        // ...and then it dies, taking the pipe with it.
        crashChild(collector);
        QTRY_COMPARE_WITH_TIMEOUT(collector.stateToken(), QStringLiteral("exited"), 10000);
        collector.noteBackendConnected(false);
        QTRY_COMPARE_WITH_TIMEOUT(restarts.count(), cycle + 1, 15000);
    }
    QVERIFY2(restarts.at(1).at(1).toInt() > restarts.at(0).at(1).toInt(),
             qPrintable(QStringLiteral("backoff %1 ms then %2 ms")
                            .arg(restarts.at(0).at(1).toInt())
                            .arg(restarts.at(1).at(1).toInt())));
    collector.stop();
}

/// A child that stayed up for a good while earns a fresh backoff: an isolated
/// crash days later is restarted quickly again.
void LifecycleTests::aCollectorThatStayedUpStartsTheBackoffAgain()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub = crashOnRequestProgram(directory.path());
    if (stub.isEmpty())
        QSKIP("No crash-on-request stub available on this machine.");

    mr::CollectorProcess collector(stub, nullptr);
    collector.setStableRunMsForTest(400);
    QSignalSpy restarts(&collector, &mr::CollectorProcess::restarted);
    collector.start();
    for (int cycle = 0; cycle < 2; ++cycle) {
        QTRY_VERIFY_WITH_TIMEOUT(collector.isRunning(), 10000);
        QTest::qWait(700);
        crashChild(collector);
        QTRY_COMPARE_WITH_TIMEOUT(restarts.count(), cycle + 1, 15000);
    }
    QCOMPARE(restarts.at(0).at(1).toInt(), mr::CollectorProcess::minBackoffMs());
    QCOMPARE(restarts.at(1).at(1).toInt(), mr::CollectorProcess::minBackoffMs());
    collector.stop();
}

/// The real owner check on a real pipe this user created: the Desktop must
/// still connect to its own Collector after the check was added.
void LifecycleTests::theClientConnectsToAPipeThisUserServes()
{
#ifndef Q_OS_WIN
    QSKIP("Named pipe ownership is a Windows check.");
#else
    mrtest::TestPipe pipe("owner");
    QVERIFY(pipe.isValid());
    QVERIFY(mr::IpcClient::pipeOwnedByCurrentUser(qintptr(pipe.handle)));

    mr::IpcClient client;
    client.setServerName(pipe.serverName);
    client.start();
    QTRY_VERIFY_WITH_TIMEOUT(client.isConnected(), 5000);
    QVERIFY(client.lastError().isEmpty());
    client.stop();
#endif
}

/// The pipe name is derived from the user's SID but is machine-global, so
/// another local account can create it first. The client must refuse such a
/// server before a single request - an online-speech key among them - is sent
/// to it (review OH-4 / OF-2).
void LifecycleTests::theClientRefusesAPipeServedByAnotherAccount()
{
#ifndef Q_OS_WIN
    QSKIP("Named pipe ownership is a Windows check.");
#else
    mrtest::TestPipe pipe("owner");
    QVERIFY(pipe.isValid());

    mr::IpcClient client;
    client.setServerName(pipe.serverName);
    int checks = 0;
    client.setServerOwnerCheckForTest([&checks](qintptr) {
        ++checks;
        return false;
    });
    bool everConnected = false;
    QObject::connect(&client, &mr::IpcClient::connectionChanged, &client,
                     [&client, &everConnected] { everConnected |= client.isConnected(); });
    client.start();

    QTRY_VERIFY_WITH_TIMEOUT(checks >= 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!client.lastError().isEmpty(), 5000);
    QVERIFY(!client.isConnected());
    QVERIFY(!everConnected);
    QVERIFY2(client.lastError().contains(QString::fromUtf8("属于另一个 Windows 用户")),
             qPrintable(client.lastError()));

    // Nothing is ever written to it: a request fails locally.
    auto *reply = new mr::BackendReply(QStringLiteral("11111111-2222-4333-8444-555555555555"),
                                       QStringLiteral("GetVersion"), &client);
    QString code;
    reply->whenDone(&client, [&code](bool, const QVariantMap &, const QString &errorCode,
                                     const QString &) { code = errorCode; });
    client.send(reply, QStringLiteral("GetVersion"), {});
    QCOMPARE(code, QStringLiteral("ERR_INTERNAL"));
    client.stop();
#endif
}

/// A request the client never wrote cannot have been applied, so the form that
/// sent it may stay editable; one that was written and then got no answer may
/// have been. Both fail with ERR_INTERNAL, and the reply says which it was
/// (review V4-1).
void LifecycleTests::aRequestThatNeverLeftTheClientSaysSo()
{
    {
        // No connection: refused inside send(), nothing written.
        mr::IpcClient client;
        auto *reply = new mr::BackendReply(QStringLiteral("11111111-2222-4333-8444-555555555551"),
                                           QStringLiteral("CreateManualRun"), &client);
        const QPointer<mr::BackendReply> unsent(reply);
        client.send(reply, QStringLiteral("CreateManualRun"), {});
        QVERIFY(unsent && unsent->isFinished());
        QCOMPARE(unsent->errorCode(), QStringLiteral("ERR_INTERNAL"));
        QVERIFY(unsent->neverSent());
    }
#ifdef Q_OS_WIN
    // Written to a server that never answers, then the connection closes.
    mrtest::TestPipe pipe("owner");
    QVERIFY(pipe.isValid());
    mr::IpcClient client;
    client.setServerName(pipe.serverName);
    client.start();
    QTRY_VERIFY_WITH_TIMEOUT(client.isConnected(), 5000);
    auto *reply = new mr::BackendReply(QStringLiteral("11111111-2222-4333-8444-555555555552"),
                                       QStringLiteral("CreateManualRun"), &client);
    const QPointer<mr::BackendReply> sent(reply);
    QString code;
    bool neverSent = true;
    reply->whenDone(&client, [&code, &neverSent, sent](bool, const QVariantMap &,
                                                      const QString &errorCode, const QString &) {
        code = errorCode;
        neverSent = sent && sent->neverSent();
    });
    client.send(reply, QStringLiteral("CreateManualRun"), {});
    QVERIFY(code.isEmpty());
    client.stop();
    QCOMPARE(code, QStringLiteral("ERR_INTERNAL"));
    QVERIFY(!neverSent);
#endif
}

/// Which runs keep away from the player's desktop.ini, backup date and note
/// images (review OH-7 / OJ-1). A mock run without --screenshot used to share
/// them: its fake backup stamped today's date, so the real daily backup was
/// skipped, and --mock-speech rewrote the chosen voice.
void LifecycleTests::aMockRunNeverTouchesThePlayersSettings()
{
    QVERIFY(mr::AppSettings::isHarnessRun(true, QStringLiteral("mock")));
    QVERIFY(mr::AppSettings::isHarnessRun(false, QStringLiteral("mock")));
    // A screenshot of real data still keeps the player's settings out of it.
    QVERIFY(mr::AppSettings::isHarnessRun(true, QStringLiteral("ipc")));
    // The program as the player runs it.
    QVERIFY(!mr::AppSettings::isHarnessRun(false, QStringLiteral("ipc")));
}

/// A backup or an export walks the whole database. Sharing a status poll's
/// deadline makes the Desktop report a failure while the Collector is still
/// working, then discard the eventual success as an unknown request_id.
void LifecycleTests::exportsAndBackupsGetTheirOwnDeadline()
{
    const int ordinary = mr::IpcClient::kDefaultRequestTimeoutMs;
    const QStringList longRunning{QStringLiteral("BackupDatabase"),
                                  QStringLiteral("ExportCsv"),
                                  QStringLiteral("ExportJson"),
                                  QStringLiteral("ExportDiagnosticsReport"),
                                  QStringLiteral("ExportCandidateEvidence")};
    for (const QString &type : longRunning) {
        QCOMPARE(mr::IpcClient::timeoutForMessageType(type, ordinary),
                 mr::IpcClient::kLongRequestTimeoutMs);
    }
    static_assert(std::chrono::milliseconds{mr::IpcClient::kLongRequestTimeoutMs}
                  >= std::chrono::minutes{2});

    const QStringList ordinaryTypes{QStringLiteral("GetStatus"),
                                    QStringLiteral("QueryRuns"),
                                    QStringLiteral("CorrectRun"),
                                    QStringLiteral("GetRunEvents"),
                                    QStringLiteral("SetRunReflection")};
    for (const QString &type : ordinaryTypes)
        QCOMPARE(mr::IpcClient::timeoutForMessageType(type, ordinary), ordinary);

    // Shortening the ordinary deadline must not shorten the exports with it.
    QCOMPARE(mr::IpcClient::timeoutForMessageType(QStringLiteral("ExportCsv"), 50),
             mr::IpcClient::kLongRequestTimeoutMs);
    QCOMPARE(mr::IpcClient::timeoutForMessageType(QStringLiteral("GetStatus"), 50), 50);
}

/// The Collector's IpcHardeningTests checks the same samples against ShouldDefer
/// and requires a sample for every type the connection can defer.
void LifecycleTests::everyAnswerTheCollectorDefersGetsAnExtendedDeadline()
{
    QFile file(QString::fromUtf8(MR_SOURCE_DIR) + QStringLiteral("/tests/Fixtures/ipc-policy/request-deadlines.json"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto samples = QJsonDocument::fromJson(file.readAll()).array();
    QVERIFY(!samples.isEmpty());
    for (const auto &value : samples) {
        const auto sample = value.toObject();
        const auto type = sample.value(QStringLiteral("type")).toString();
        const int deadline = mr::IpcClient::timeoutForMessageType(type, mr::IpcClient::kDefaultRequestTimeoutMs,
            sample.value(QStringLiteral("payload")).toObject());
        QCOMPARE(deadline, sample.value(QStringLiteral("timeout_ms")).toInt());
        if (sample.value(QStringLiteral("deferred")).toBool())
            QVERIFY2(deadline > mr::IpcClient::kDefaultRequestTimeoutMs, qPrintable(type));
    }
}

void LifecycleTests::aSettingsFileWithTheRetiredConfirmationStillLoads()
{
    // Until 2026-10-04 a first start had to confirm 这个软件做什么、不做什么, and
    // desktop.ini kept that as ui/disclosure_acknowledged_version and _at. The
    // window is no gate any more; a file written by such a build is read without
    // complaint, the keys are simply not used, and what else it holds is kept.
    QFile::remove(mr::AppSettings::filePath());
    {
        QSettings old(mr::AppSettings::filePath(), QSettings::IniFormat);
        old.setValue(QStringLiteral("ui/disclosure_acknowledged_version"), 5);
        old.setValue(QStringLiteral("ui/disclosure_acknowledged_at"),
                     QStringLiteral("2026-09-04T11:00:00.000Z"));
        old.setValue(QStringLiteral("ui/first_run_completed"), true);
        old.setValue(QStringLiteral("ui/theme"), QStringLiteral("light"));
        old.sync();
        QCOMPARE(old.status(), QSettings::NoError);
    }

    QTest::failOnWarning();
    {
        mr::AppSettings settings;
        QVERIFY(settings.firstRunCompleted());
        QCOMPARE(settings.themeMode(), QStringLiteral("light"));
        ClosingBackend backend;
        mr::AppController controller(&backend, &settings, nullptr, nullptr,
                                     mr::TtsService::EngineMode::Mock);
        QVERIFY(!controller.firstRun());
        QCOMPARE(controller.themeMode(), QStringLiteral("light"));
    }
    // A file that never confirmed anything starts a first run like any other.
    QFile::remove(mr::AppSettings::filePath());
    {
        QSettings old(mr::AppSettings::filePath(), QSettings::IniFormat);
        old.setValue(QStringLiteral("ui/disclosure_acknowledged_version"), 0);
        old.sync();
    }
    {
        mr::AppSettings settings;
        ClosingBackend backend;
        mr::AppController controller(&backend, &settings, nullptr, nullptr,
                                     mr::TtsService::EngineMode::Mock);
        QVERIFY(controller.firstRun());
    }
    QFile::remove(mr::AppSettings::filePath());
}

MR_DESKTOP_TEST_SUITE(Lifecycle)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    // Once, before anything runs: a slot that aborts on a QVERIFY never reaches
    // its own cleanup, so a per-slot toggle could leave this off with a
    // QFile::remove still to come.
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    LifecycleTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "LifecycleTests.moc"
