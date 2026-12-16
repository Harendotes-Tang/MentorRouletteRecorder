#include "DesktopTestRunner.h"
#include "FileTestSupport.h"
#include "MockBackendTestSupport.h"
#include "ScopedEnvironmentVariable.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "ExportController.h"
#include "Formatters.h"
#include "MockBackend.h"

#include <QApplication>
#include <QDesktopServices>
#include <QJsonArray>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QTest>

#include <memory>
#include <utility>

namespace {

/// Stands in for the shell: records the folders that would have been opened.
class OpenedFolders final : public QObject
{
    Q_OBJECT
public:
    QList<QUrl> urls;
public Q_SLOTS:
    void open(const QUrl &url) { urls.append(url); }
};

class BackupReplyBackend final : public mr::MockBackend
{
public:
    QJsonObject result;

    mr::BackendReply *request(const QString &messageType,
                              const QJsonObject &payload = {}) override
    {
        if (messageType != QLatin1String("BackupDatabase") && messageType != QLatin1String("ExportCsv"))
            return MockBackend::request(messageType, payload);
        auto *reply = new mr::BackendReply(QStringLiteral("backup-test"), messageType, this);
        reply->succeed(result);
        return reply;
    }
};

/// Keeps every export and backup request, and leaves the backup unanswered until told.
class RecordingExportBackend final : public mr::MockBackend
{
public:
    bool online = true;
    bool isConnected() const override { return online; }
    void reconnect()
    {
        online = false;
        Q_EMIT connectionChanged();
        online = true;
        Q_EMIT connectionChanged();
    }
    QHash<QString, QJsonObject> exports;
    int backups = 0;
    QPointer<mr::BackendReply> pendingBackup;

    mr::BackendReply *request(const QString &messageType,
                              const QJsonObject &payload = {}) override
    {
        if (messageType == QLatin1String("BackupDatabase")) {
            ++backups;
            pendingBackup = new mr::BackendReply(QStringLiteral("backup-pending"), messageType, this);
            return pendingBackup.data();
        }
        if (messageType.startsWith(QLatin1String("Export")))
            exports.insert(messageType, payload);
        return MockBackend::request(messageType, payload);
    }
};

/// Refuses a diagnostics report that carries the desktop section the way it is told to: by
/// default as a Collector from before the section does, naming the field as unknown.
class DesktopSectionRefusingBackend final : public mr::MockBackend
{
public:
    QList<QJsonObject> reports;
    QString code = QStringLiteral("ERR_BAD_REQUEST");
    QString key = QStringLiteral("ipc.field.unknown");
    QString field = QStringLiteral("desktop");
    bool reconnectBeforeRefusal = false;
    /// Also refuse the request without the section, with this code; empty accepts it.
    QString plainRefusal;

    mr::BackendReply *request(const QString &messageType,
                              const QJsonObject &payload = {}) override
    {
        if (messageType != QLatin1String("ExportDiagnosticsReport"))
            return MockBackend::request(messageType, payload);
        reports.append(payload);
        const bool withDesktop = payload.contains(QStringLiteral("desktop"));
        if (!withDesktop && plainRefusal.isEmpty())
            return MockBackend::request(messageType, payload);
        auto *reply = new mr::BackendReply(QStringLiteral("refusing-collector"), messageType, this);
        if (reconnectBeforeRefusal)
            Q_EMIT connectionChanged();
        if (withDesktop)
            reply->fail(code, QStringLiteral("refused: %1").arg(field), {},
                        QJsonObject{{QStringLiteral("key"), key},
                                    {QStringLiteral("args"), QJsonObject{{QStringLiteral("field"), field}}}});
        else
            reply->fail(plainRefusal, QString::fromUtf8("无法写入诊断报告。"));
        return reply;
    }
};

/// 设置 · 数据 on its own, with a stand-in for the application object.
constexpr auto kDataTabApp = R"(import QtQuick
QtObject {
    property bool dark: false
    property var collectorStatus: ({})
    property bool backupRunning: false
    property bool integrityCheckRunning: false
    property var integrityCheckResult: ({})
    property bool captureSettingsSupported: true
    property bool captureSettingsLoaded: true
    property var captureSettings: ({ log_retention_days: 14 })
    property bool historyRetentionLoaded: true
    property int historyRetentionDays: 30
    property bool historyRetentionSaving: false
    property string historyRetentionFeedback: ""
    property string historyImageCleanupFeedback: ""
    property bool historyImageCleanupRunning: false
    property bool backendConnected: true
    property int backupRequests: 0
    function refreshHistoryRetentionSettings() {}
    function backupDatabase() { ++backupRequests }
})";

using mrtest::Answer;
using mrtest::ask;

} // namespace

namespace {
class ExportFailureTests final : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void unverifiedBackupDoesNotSignalSuccess_data()
    {
        QTest::addColumn<QJsonObject>("result");
        QTest::newRow("failed-integrity")
            << QJsonObject{{QStringLiteral("integrity_check_passed"), false}};
        QTest::newRow("missing-integrity") << QJsonObject{};
    }

    void unverifiedBackupDoesNotSignalSuccess()
    {
        QFETCH(QJsonObject, result);
        BackupReplyBackend backend;
        backend.result = result;
        mr::ExportController controller;
        controller.setBackend(&backend);
        QSignalSpy succeeded(&controller, &mr::ExportController::backupSucceeded);
        QSignalSpy toast(&controller, &mr::ExportController::toastRequested);

        controller.backupDatabase();

        QCOMPARE(succeeded.count(), 0);
        QCOMPARE(toast.count(), 1);
        QVERIFY(toast.first().first().toString().contains(QString::fromUtf8("备份的数据检查未通过")));
    }

    void verifiedBackupSignalsSuccess()
    {
        BackupReplyBackend backend;
        backend.result = {{QStringLiteral("integrity_check_passed"), true}};
        mr::ExportController controller;
        controller.setBackend(&backend);
        QSignalSpy succeeded(&controller, &mr::ExportController::backupSucceeded);

        controller.backupDatabase();

        QCOMPARE(succeeded.count(), 1);
    }

    // A path the player chose may hold "%2" or "%3": the toasts show it as it is. A chained
    // QString::arg replaced it with the row or backup count (Qt 6.12 adoption, multi-argument arg).
    void toastsShowAPathHoldingAPercentSignAsItIs()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = QDir(directory.path()).filePath(QStringLiteral("a%2b%3/runs.csv"));
        BackupReplyBackend backend;
        backend.result = {{QStringLiteral("integrity_check_passed"), true}, {QStringLiteral("target_path"), path},
                          {QStringLiteral("row_count"), 7}, {QStringLiteral("pruned_count"), 4},
                          {QStringLiteral("byte_count"), 2048}};
        mr::ExportController controller;
        controller.setBackend(&backend);
        controller.setTargetOverride(directory.path());
        QSignalSpy toast(&controller, &mr::ExportController::toastRequested);

        controller.exportCsv();
        controller.backupDatabase();

        QCOMPARE(toast.count(), 2);
        const QString native = QDir::toNativeSeparators(path);
        QVERIFY2(toast.at(0).first().toString().startsWith(QString::fromUtf8("已导出 %1 · 7 行 · ").arg(native)),
                 qPrintable(toast.at(0).first().toString()));
        QVERIFY2(toast.at(1).first().toString().startsWith(QString::fromUtf8("备份已保存到 %1 · ").arg(native))
                     && toast.at(1).first().toString().endsWith(QString::fromUtf8("已清理 4 份旧备份")),
                 qPrintable(toast.at(1).first().toString()));
    }

    // Audit 2026-10-20 I3-7: before the Collector has named its database, 打开目录 opens the
    // folder the Collector uses - MR_DATA_DIR or %LOCALAPPDATA%\MentorRecorder - and never
    // creates one of its own.
    void databaseFolderFallbackIsTheCollectorDataDirectory()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString dataDirectory = QDir(root.path()).filePath(QStringLiteral("collector-data"));
        const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", dataDirectory.toUtf8());
        OpenedFolders opened;
        QDesktopServices::setUrlHandler(QStringLiteral("file"), &opened, "open");
        const auto restore = qScopeGuard([] { QDesktopServices::unsetUrlHandler(QStringLiteral("file")); });
        mr::ExportController controller;
        QSignalSpy toast(&controller, &mr::ExportController::toastRequested);

        controller.openDatabaseFolder({});
        QVERIFY(!QFileInfo::exists(dataDirectory));
        QVERIFY(opened.urls.isEmpty());
        QCOMPARE(toast.count(), 1);
        QVERIFY(toast.last().first().toString().contains(QDir::toNativeSeparators(dataDirectory)));

        QVERIFY(QDir().mkpath(dataDirectory));
        controller.openDatabaseFolder(QDir(root.path()).filePath(QStringLiteral("gone/mentor.db")));
        QCOMPARE(opened.urls, QList<QUrl>{QUrl::fromLocalFile(QDir::cleanPath(dataDirectory))});
    }

    // A folder the shell does not open is not reported as opened (review 2026-12-16, 4.2): the
    // toast names the folder to open by hand. The handler's missing slot is a refusal of the URL.
    void aFolderTheShellDoesNotOpenIsNotReportedOpened()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString dataDirectory = QDir(root.path()).filePath(QStringLiteral("collector-data"));
        QVERIFY(QDir().mkpath(QDir(dataDirectory).filePath(QStringLiteral("logs"))));
        const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", dataDirectory.toUtf8());
        OpenedFolders refusing;
        QDesktopServices::setUrlHandler(QStringLiteral("file"), &refusing, "noSuchSlot");
        const auto restore = qScopeGuard([] { QDesktopServices::unsetUrlHandler(QStringLiteral("file")); });
        mr::ExportController controller;
        QSignalSpy toast(&controller, &mr::ExportController::toastRequested);

        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("noSuchSlot")));
        controller.openDatabaseFolder(QDir(dataDirectory).filePath(QStringLiteral("mentor.db")));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("noSuchSlot")));
        controller.openLogsFolder();
        QCOMPARE(toast.count(), 2);
        for (const auto &message : std::as_const(toast)) {
            const QString text = message.first().toString();
            QVERIFY2(!text.startsWith(QString::fromUtf8("已打开")), qPrintable(text));
            QVERIFY2(text.contains(QDir::toNativeSeparators(QDir::cleanPath(dataDirectory))), qPrintable(text));
        }
    }

    // Each export requires a separate yes before replacing an existing file.
    void confirmedSaveTargetIsReplacedAndAnUnconfirmedOneIsNot()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        RecordingExportBackend backend;
        mr::ExportController controller;
        controller.setBackend(&backend);
        QStringList suggested;
        QStringList confirmed;
        controller.setSaveDialogForTesting([&](const QString &name, const QString &) {
            suggested.append(QFileInfo(name).fileName());
            const QString path = directory.filePath(QFileInfo(name).fileName());
            return mrtest::writeFile(path, "existing") ? path : QString();
        }, [&](const QString &path) {
            confirmed.append(QFileInfo(path).fileName());
            return true;
        });
        controller.exportCsv();
        controller.exportJson();
        controller.exportDiagnosticsReport();
        QCOMPARE(suggested.size(), 3);
        QCOMPARE(confirmed, suggested);
        for (const QString &type : {QStringLiteral("ExportCsv"), QStringLiteral("ExportJson"),
                                   QStringLiteral("ExportDiagnosticsReport")}) {
            QVERIFY2(backend.exports.contains(type), qPrintable(type));
            QCOMPARE(backend.exports.value(type).value(QStringLiteral("overwrite")), QJsonValue(true));
        }

        backend.exports.clear();
        controller.setTargetOverride(directory.path());
        controller.exportCsv();
        controller.exportJson();
        controller.exportDiagnosticsReport();
        QCOMPARE(suggested.size(), 3); // No dialog for the harness target.
        QCOMPARE(confirmed.size(), 3);
        for (const QString &type : {QStringLiteral("ExportCsv"), QStringLiteral("ExportJson"),
                                   QStringLiteral("ExportDiagnosticsReport")}) {
            QVERIFY2(backend.exports.contains(type), qPrintable(type));
            QVERIFY2(!backend.exports.value(type).contains(QStringLiteral("overwrite")), qPrintable(type));
        }
    }

    void newSaveTargetKeepsAtomicCreationForAllExports()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        RecordingExportBackend backend;
        mr::ExportController controller;
        controller.setBackend(&backend);
        bool prompted = false;
        controller.setSaveDialogForTesting([&](const QString &name, const QString &) {
            return directory.filePath(QFileInfo(name).fileName());
        }, [&](const QString &) {
            prompted = true;
            return true;
        });
        controller.exportCsv();
        controller.exportJson();
        controller.exportDiagnosticsReport();
        QVERIFY(!prompted);
        QCOMPARE(backend.exports.size(), 3);
        for (const auto &payload : std::as_const(backend.exports))
            QVERIFY(!payload.contains(QStringLiteral("overwrite")));
    }

    void reconnectInvalidatesExportTarget_data()
    {
        QTest::addColumn<bool>("duringConfirmation");
        QTest::newRow("choose-path") << false;
        QTest::newRow("confirm-replacement") << true;
    }

    void reconnectInvalidatesExportTarget()
    {
        QFETCH(bool, duringConfirmation);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QString target = directory.filePath(QStringLiteral("export.json"));
        if (duringConfirmation)
            QVERIFY(mrtest::writeFile(target, "existing"));
        RecordingExportBackend backend;
        mr::ExportController controller;
        controller.setBackend(&backend);
        QSignalSpy toast(&controller, &mr::ExportController::toastRequested);
        controller.setSaveDialogForTesting([&](const QString &, const QString &) {
            if (!duringConfirmation)
                backend.reconnect();
            return target;
        }, [&](const QString &) {
            backend.reconnect();
            return true;
        });
        controller.exportCsv();
        controller.exportJson();
        controller.exportDiagnosticsReport();
        QVERIFY(backend.exports.isEmpty());
        QCOMPARE(toast.count(), 3);
        controller.setTargetOverride(directory.path());
        controller.exportJson();
        QVERIFY(backend.exports.contains(QStringLiteral("ExportJson")));
    }

    void replacementPromptDefaultsToCancellation()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QString path = directory.filePath(QStringLiteral("export %2 & copy.csv"));
        QVERIFY(mrtest::writeFile(path, "an existing export"));
        RecordingExportBackend backend;
        mr::ExportController controller;
        controller.setBackend(&backend);
        controller.setSaveDialogForTesting([&](const QString &, const QString &) { return path; });

        bool displayedPath = false;
        bool safeDefault = false;
        QTimer probe;
        probe.setSingleShot(true);
        connect(&probe, &QTimer::timeout, this, [&] {
            auto *dialog = QApplication::activeModalWidget();
            auto *prompt = qobject_cast<QMessageBox *>(dialog);
            if (prompt) {
                displayedPath = prompt->textFormat() == Qt::PlainText
                    && prompt->text().contains(QDir::toNativeSeparators(path));
                const auto *cancel = prompt->defaultButton();
                safeDefault = cancel && cancel->text() == QStringLiteral("取消") && cancel == prompt->escapeButton();
            }
            if (dialog)
                dialog->close();
        });
        probe.start(0);
        controller.exportCsv();
        QVERIFY(displayedPath);
        QVERIFY(safeDefault);
        QVERIFY(backend.exports.isEmpty());
    }

    void replacementPermissionExpiresWhenTargetDisappearsOrChanges_data()
    {
        QTest::addColumn<bool>("replaced");
        QTest::newRow("removed") << false;
        QTest::newRow("recreated") << true;
    }

    void replacementPermissionExpiresWhenTargetDisappearsOrChanges()
    {
        QFETCH(bool, replaced);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QString path = directory.filePath(QStringLiteral("export.csv"));
        QVERIFY(mrtest::writeFile(path, "old"));
        RecordingExportBackend backend;
        mr::ExportController controller;
        controller.setBackend(&backend);
        bool changed = false;
        controller.setSaveDialogForTesting([&](const QString &, const QString &) { return path; },
                                          [&](const QString &target) {
            changed = QFile::remove(target) && (!replaced || mrtest::writeFile(target, "new export"));
            return true;
        });
        controller.exportCsv();
        QVERIFY(changed);
        const QJsonObject request = backend.exports.value(QStringLiteral("ExportCsv"));
        QCOMPARE(request.value(QStringLiteral("target_path")).toString(), path);
        QVERIFY(!request.contains(QStringLiteral("overwrite")));
    }

    // Audit 2026-11-03 K1-8: 立即备份 pressed again while a backup runs writes no second copy,
    // which would also push the oldest kept backup out of the managed folder.
    void backupNowIgnoresPressesWhileOneRuns()
    {
        RecordingExportBackend backend;
        mr::ExportController controller;
        controller.setBackend(&backend);
        QSignalSpy running(&controller, &mr::ExportController::backupRunningChanged);
        QVERIFY(!controller.backupRunning());
        controller.backupDatabase();
        QVERIFY(controller.backupRunning());
        controller.backupDatabase();
        controller.backupDatabase();
        QCOMPARE(backend.backups, 1);
        QVERIFY(backend.pendingBackup);
        backend.pendingBackup->succeed({{QStringLiteral("integrity_check_passed"), true}});
        QVERIFY(!controller.backupRunning());
        QCOMPARE(running.count(), 2);
        controller.backupDatabase(); // The next press after the answer is a new backup.
        QCOMPARE(backend.backups, 2);
        backend.pendingBackup->failTransport(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("后台服务暂时没有响应"));
        QVERIFY(!controller.backupRunning()); // A failure releases the button as well.
    }

    // The save dialog spins its own event loop: a backend gone or replaced
    // meanwhile is not used for the diagnostics report (audit 2026-12-02, I3-2).
    void aDiagnosticsReportNeverUsesABackendThatChangedDuringTheDialog()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto first = std::make_unique<RecordingExportBackend>();
        RecordingExportBackend second;
        mr::ExportController controller;
        controller.setBackend(first.get());
        QSignalSpy toast(&controller, &mr::ExportController::toastRequested);
        controller.setSaveDialogForTesting([&](const QString &name, const QString &) {
            first.reset();
            return directory.filePath(QFileInfo(name).fileName());
        });
        controller.exportDiagnosticsReport();
        QCOMPARE(toast.count(), 0);

        controller.setBackend(&second);
        controller.setSaveDialogForTesting([&](const QString &name, const QString &) {
            controller.setBackend(nullptr);
            return directory.filePath(QFileInfo(name).fileName());
        });
        controller.exportDiagnosticsReport();
        QVERIFY(second.exports.isEmpty());
        QCOMPARE(toast.count(), 1);
        QVERIFY(toast.first().first().toString().contains(QString::fromUtf8("后台服务已切换")));
    }

    // Issue #69: the report says how this Desktop draws and whether the 统计浮窗 is open, as
    // things stand when the report is asked for. Without a provider no desktop field travels.
    void aDiagnosticsReportCarriesTheDesktopStateOfTheMomentItIsAskedFor()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        RecordingExportBackend backend;
        mr::ExportController controller;
        controller.setBackend(&backend);
        controller.setTargetOverride(directory.path());
        const QString type = QStringLiteral("ExportDiagnosticsReport");

        controller.exportDiagnosticsReport();
        QVERIFY(backend.exports.contains(type));
        QVERIFY(!backend.exports.value(type).contains(QStringLiteral("desktop")));

        mr::DesktopReportReading reading;
        reading.graphicsApi = QSGRendererInterface::Direct3D11;
        reading.gpuVendorId = 0x10DE;
        int asked = 0;
        controller.setDesktopStateProvider([&] {
            ++asked;
            return mr::ExportController::describeDesktop(reading);
        });
        QCOMPARE(asked, 0);
        reading.floatingWindowVisible = true; // Opened after the provider was set.
        controller.exportDiagnosticsReport();
        QCOMPARE(asked, 1);
        QCOMPARE(backend.exports.value(type).value(QStringLiteral("desktop")).toObject(),
                 (QJsonObject{{QStringLiteral("graphics_api"), QStringLiteral("DIRECT3D11")},
                              {QStringLiteral("gpu_vendor"), QStringLiteral("NVIDIA")},
                              {QStringLiteral("animations"), true},
                              {QStringLiteral("floating_window"),
                               QJsonObject{{QStringLiteral("visible"), true},
                                           {QStringLiteral("form"), QStringLiteral("FULL")},
                                           {QStringLiteral("locked"), false}}}}));
    }

    // A Collector older than the desktop section refuses the whole request for that field. The
    // report is what the user came for, so it is asked for once more without the section. Any
    // other refusal - a token the Collector does not know included, which would be a contract
    // mismatch - is reported as it is, and a second refusal ends there.
    void anOlderCollectorStillWritesTheReportWithoutTheDesktopSection()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        DesktopSectionRefusingBackend backend;
        mr::ExportController controller;
        controller.setBackend(&backend);
        controller.setTargetOverride(directory.path());
        QSignalSpy toast(&controller, &mr::ExportController::toastRequested);
        controller.setDesktopStateProvider([] { return mr::ExportController::describeDesktop({}); });
        const auto saved = [&toast] {
            return toast.first().first().toString().contains(QString::fromUtf8("诊断报告已保存到"));
        };
        const auto exportOnce = [&] {
            backend.reports.clear();
            toast.clear();
            controller.exportDiagnosticsReport();
        };

        exportOnce();
        QCOMPARE(backend.reports.size(), 2);
        QVERIFY(backend.reports.at(0).contains(QStringLiteral("desktop")));
        QCOMPARE(backend.reports.at(1).value(QStringLiteral("target_path")),
                 backend.reports.at(0).value(QStringLiteral("target_path")));
        QVERIFY(!backend.reports.at(1).contains(QStringLiteral("desktop")));
        QTRY_COMPARE(toast.count(), 1); // The mock answers on the event loop.
        QVERIFY(saved());

        backend.reconnectBeforeRefusal = true;
        exportOnce();
        QCOMPARE(backend.reports.size(), 1); // A fallback must use the same connection.
        QCOMPARE(toast.count(), 1);
        QVERIFY(!saved());
        // cppcheck-suppress redundantAssignment ; the code under test reads it through the reference it holds
        backend.reconnectBeforeRefusal = false;

        backend.plainRefusal = QStringLiteral("ERR_EXPORT_FAILED"); // The retry is refused too.
        exportOnce();
        QCOMPARE(backend.reports.size(), 2);
        QCOMPARE(toast.count(), 1);
        QVERIFY(!saved());

        backend.plainRefusal.clear();
        backend.key = QStringLiteral("ipc.field.not_one_of"); // A current Collector, a token it does not know.
        backend.field = QStringLiteral("graphics_api");
        exportOnce();
        QCOMPARE(backend.reports.size(), 1);
        QCOMPARE(toast.count(), 1);
        QVERIFY(!saved());

        backend.code = QStringLiteral("ERR_EXPORT_FAILED");
        // cppcheck-suppress redundantAssignment ; the code under test reads it through the reference it holds
        backend.key = QStringLiteral("ipc.field.unknown");
        // cppcheck-suppress redundantAssignment ; the code under test reads it through the reference it holds
        backend.field = QStringLiteral("desktop");
        exportOnce();
        QCOMPARE(backend.reports.size(), 1); // Not the section's fault: no second try.
        QCOMPARE(toast.count(), 1);
        QVERIFY(!saved());
    }

    // The tokens contracts/ipc-v1.schema.json declares, and nothing else: an adapter the
    // contract does not name is OTHER, and no free text (an adapter name) ever travels.
    void theDesktopStateNamesRenderersAndAdapterMakersByToken()
    {
        mr::DesktopReportReading reading;
        const QList<std::pair<QSGRendererInterface::GraphicsApi, QString>> apis{
            {QSGRendererInterface::Direct3D11, QStringLiteral("DIRECT3D11")},
            {QSGRendererInterface::Direct3D12, QStringLiteral("DIRECT3D12")},
            {QSGRendererInterface::OpenGL, QStringLiteral("OPENGL")},
            {QSGRendererInterface::Vulkan, QStringLiteral("VULKAN")},
            {QSGRendererInterface::Software, QStringLiteral("SOFTWARE")},
            {QSGRendererInterface::Unknown, QStringLiteral("UNKNOWN")},
            {QSGRendererInterface::Metal, QStringLiteral("OTHER")},
            {QSGRendererInterface::Null, QStringLiteral("OTHER")},
        };
        for (const auto &[api, token] : apis) {
            reading.graphicsApi = api;
            QCOMPARE(mr::ExportController::describeDesktop(reading).value(QStringLiteral("graphics_api")).toString(),
                     token);
        }

        const QList<std::pair<quint64, QString>> vendors{
            {0x10DE, QStringLiteral("NVIDIA")}, {0x1002, QStringLiteral("AMD")},
            {0x8086, QStringLiteral("INTEL")},  {0x1414, QStringLiteral("MICROSOFT")},
            {0, QStringLiteral("UNKNOWN")},     {0x5143, QStringLiteral("OTHER")},
        };
        for (const auto &[vendor, token] : vendors) {
            reading.gpuVendorId = vendor;
            QCOMPARE(mr::ExportController::describeDesktop(reading).value(QStringLiteral("gpu_vendor")).toString(),
                     token);
        }

        reading.animations = false;
        reading.floatingWindowVisible = true;
        reading.floatingWindowMini = true;
        reading.floatingWindowLocked = true;
        const QJsonObject state = mr::ExportController::describeDesktop(reading);
        QCOMPARE(state.keys(), (QStringList{QStringLiteral("animations"), QStringLiteral("floating_window"),
                                            QStringLiteral("gpu_vendor"), QStringLiteral("graphics_api")}));
        QCOMPARE(state.value(QStringLiteral("animations")), QJsonValue(false));
        QCOMPARE(state.value(QStringLiteral("floating_window")).toObject(),
                 (QJsonObject{{QStringLiteral("visible"), true},
                              {QStringLiteral("form"), QStringLiteral("MINI")},
                              {QStringLiteral("locked"), true}}));
    }

    // Audit 2026-11-03 K1-8 / K1-9: 设置 · 数据 shows a backup in progress, and no invented
    // database path before the Collector has named its own.
    void dataTabShowsTheBackupInProgressAndOnlyTheRealDatabasePath()
    {
        QQuickStyle::setStyle(QStringLiteral("Basic")); // The application's own controls style.
        QVERIFY(mrtest::registerSourceQmlComponents());
        QQmlEngine engine;
        QQmlComponent appComponent(&engine);
        appComponent.setData(kDataTabApp, QUrl());
        std::unique_ptr<QObject> app(appComponent.create());
        QVERIFY2(app, qPrintable(appComponent.errorString()));
        QQmlComponent settingsComponent(&engine);
        settingsComponent.setData("import QtQuick\nQtObject { property bool autoBackup: false }", QUrl());
        std::unique_ptr<QObject> settings(settingsComponent.create());
        QVERIFY2(settings, qPrintable(settingsComponent.errorString()));
        mr::Formatters formatters;
        engine.rootContext()->setContextProperty(QStringLiteral("App"), app.get());
        engine.rootContext()->setContextProperty(QStringLiteral("Settings"), settings.get());
        engine.rootContext()->setContextProperty(QStringLiteral("Fmt"), &formatters);
        engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        // Theme is engine-owned; destroy it before its borrowed settings and app.
        const auto clearSingletons = qScopeGuard([&engine] { engine.clearSingletons(); });
        QQmlComponent component(&engine, QUrl::fromLocalFile(mrtest::qmlSourceRoot() + QStringLiteral("/pages/SettingsDataTab.qml")));
        QTRY_VERIFY_WITH_TIMEOUT(component.status() != QQmlComponent::Loading, 5000);
        std::unique_ptr<QObject> tab(component.create());
        QVERIFY2(tab, qPrintable(component.errorString()));
        auto *path = tab->findChild<QQuickItem *>(QStringLiteral("databasePathField"));
        auto *backup = tab->findChild<QQuickItem *>(QStringLiteral("backupNowButton"));
        QVERIFY(path && backup);

        QCOMPARE(path->property("text").toString(), mr::Formatters::dash());
        const QString database = QStringLiteral("D:/data/MentorRecorder-dev/mentor_recorder.db");
        app->setProperty("collectorStatus", QVariantMap{{QStringLiteral("database_path"), database}});
        QCOMPARE(path->property("text").toString(), database);

        QVERIFY(backup->isEnabled());
        QCOMPARE(backup->property("text").toString(), QString::fromUtf8("立即备份"));
        app->setProperty("backupRunning", true);
        QVERIFY(!backup->isEnabled());
        // No 「…」 on a button: the label stays and the ring turns.
        QCOMPARE(backup->property("text").toString(), QString::fromUtf8("立即备份"));
        QVERIFY(backup->property("busy").toBool());
        app->setProperty("backupRunning", false);
        QVERIFY(backup->isEnabled());

        auto *mode = tab->findChild<QQuickItem *>(QStringLiteral("historyRetentionMode"));
        auto *days = tab->findChild<QQuickItem *>(QStringLiteral("historyRetentionDays"));
        auto *save = tab->findChild<QQuickItem *>(QStringLiteral("saveHistoryRetention"));
        QVERIFY(mode && days && save);
        QVERIFY(mode->isEnabled() && days->isEnabled() && save->isEnabled());
        app->setProperty("backendConnected", false);
        QVERIFY(!mode->isEnabled() && !days->isEnabled() && !save->isEnabled());
        app->setProperty("historyRetentionLoaded", false);
        app->setProperty("backendConnected", true);
        QVERIFY(!mode->isEnabled() && !days->isEnabled() && !save->isEnabled());
        QVERIFY(days->property("text").toString().isEmpty());
        app->setProperty("historyRetentionDays", 7);
        app->setProperty("historyRetentionLoaded", true);
        QCOMPARE(days->property("text").toString(), QStringLiteral("7"));
        QVERIFY(mode->isEnabled() && days->isEnabled() && save->isEnabled());
    }

    // The sort the 「日期」 column shows reaches the export through the application
    // object: flipping the list to 最早在前 flips the next export's sort.
    void theApplicationSendsTheListsSortWithAnExport()
    {
        RecordingExportBackend backend;
        mr::AppController app(&backend, nullptr);
        QTemporaryDir dir;
        app.setExportTargetOverride(dir.path());
        app.exportCsv();
        QCOMPARE(backend.exports.value(QStringLiteral("ExportCsv")).value(QStringLiteral("filter")).toObject(),
                 QJsonObject({{QStringLiteral("date_field"), QStringLiteral("matched_at_utc")}}));
        QCOMPARE(backend.exports.value(QStringLiteral("ExportCsv")).value(QStringLiteral("sort")).toObject(),
                 QJsonObject({{QStringLiteral("field"), QStringLiteral("history_date")},
                              {QStringLiteral("direction"), QStringLiteral("desc")}}));
        app.runs()->sortBy(QStringLiteral("history_date"));
        QVERIFY(app.runs()->sortAscending());
        app.exportJson();
        QCOMPARE(backend.exports.value(QStringLiteral("ExportJson")).value(QStringLiteral("sort")).toObject(),
                 QJsonObject({{QStringLiteral("field"), QStringLiteral("history_date")},
                              {QStringLiteral("direction"), QStringLiteral("asc")}}));
    }
    // contracts/CHANGELOG.md 2026-11-03: an export carries the sort the history list is showing,
    // whether the whole filter or the checked rows are exported; until the list's sort is known
    // nothing is sent, and the Collector keeps newest entered first.
    void exportsCarryTheHistoryListsCurrentSort()
    {
        RecordingExportBackend backend;
        QTemporaryDir dir;
        mr::ExportController exporter;
        exporter.setBackend(&backend);
        exporter.setTargetOverride(dir.path());
        exporter.exportCsv();
        QVERIFY(!backend.exports.value(QStringLiteral("ExportCsv")).contains(QStringLiteral("sort")));
        exporter.setHistorySort(QStringLiteral("history_date"), true);
        exporter.exportCsv();
        const QJsonObject earliestFirst{{QStringLiteral("field"), QStringLiteral("history_date")},
                                        {QStringLiteral("direction"), QStringLiteral("asc")}};
        QCOMPARE(backend.exports.value(QStringLiteral("ExportCsv")).value(QStringLiteral("sort")).toObject(), earliestFirst);
        exporter.setCheckedRunIds({QStringLiteral("00000000-0000-4000-8000-000000000001")});
        exporter.exportJson();
        QCOMPARE(backend.exports.value(QStringLiteral("ExportJson")).value(QStringLiteral("sort")).toObject(), earliestFirst);
        exporter.setHistorySort(QStringLiteral("duty_name"), false);
        exporter.exportJson();
        QCOMPARE(backend.exports.value(QStringLiteral("ExportJson")).value(QStringLiteral("sort")).toObject(),
                 QJsonObject({{QStringLiteral("field"), QStringLiteral("duty_name")},
                              {QStringLiteral("direction"), QStringLiteral("desc")}}));
    }
    // The checked rows are exported by their ids alone, deleted ones included, whatever else
    // the history filter says; with nothing checked the export takes the filter again.
    void exactExportIdsIgnoreOtherFiltersAndIncludeExplicitlySelectedDeletedRows()
    {
        const QString firstId = QStringLiteral("00000000-0000-0000-0000-000000000001");
        const QString secondId = QStringLiteral("00000000-0000-0000-0000-000000000002");
        RecordingExportBackend backend;
        QTemporaryDir dir;
        mr::ExportController exporter;
        exporter.setBackend(&backend);
        exporter.setTargetOverride(dir.path());
        exporter.setHistoryFilter({{QStringLiteral("text"), QStringLiteral("原筛选")}});
        exporter.setCheckedRunIds({firstId, secondId});
        exporter.exportCsv();
        const auto filter = backend.exports.value(QStringLiteral("ExportCsv")).value(QStringLiteral("filter")).toObject();
        QCOMPARE(filter.value(QStringLiteral("run_id")).toArray(), QJsonArray({firstId, secondId}));
        QVERIFY(filter.value(QStringLiteral("include_deleted")).toBool());
        QVERIFY(!filter.contains(QStringLiteral("text")));
        exporter.setCheckedRunIds({});
        exporter.exportJson();
        QCOMPARE(backend.exports.value(QStringLiteral("ExportJson")).value(QStringLiteral("filter")).toObject().value(QStringLiteral("text")).toString(), QStringLiteral("原筛选"));
    }
    // RequestParsers.Sort and RunExporter.LoadPages (contracts/CHANGELOG.md 2026-11-03): an
    // export takes the RunSort QueryRuns takes, counts the rows QueryRuns lists, and refuses
    // the sorts QueryRuns refuses; an omitted sort is still accepted.
    void anExportTakesTheSortQueryRunsTakesAndRefusesWhatItRefuses()
    {
        mr::MockBackend backend;
        const QJsonObject earliestFirst{{QStringLiteral("field"), QStringLiteral("history_date")},
                                        {QStringLiteral("direction"), QStringLiteral("asc")}};
        const QString target = QStringLiteral("D:/exports/mentor.out");
        const Answer page = ask(backend, QStringLiteral("QueryRuns"),
                                {{QStringLiteral("filter"), QJsonObject()},
                                 {QStringLiteral("page"), 1}, {QStringLiteral("page_size"), 200},
                                 {QStringLiteral("sort"), earliestFirst}});
        QVERIFY(page.ok);
        const int total = page.payload.value(QStringLiteral("page_info")).toObject()
                              .value(QStringLiteral("total")).toInt();
        QVERIFY(total > 1);
        for (const QString &type : {QStringLiteral("ExportCsv"), QStringLiteral("ExportJson")}) {
            const Answer exported = ask(backend, type,
                                        {{QStringLiteral("target_path"), target},
                                         {QStringLiteral("filter"), QJsonObject()},
                                         {QStringLiteral("sort"), earliestFirst}});
            QVERIFY2(exported.ok, qPrintable(type + QLatin1String(": ") + exported.code));
            QCOMPARE(exported.payload.value(QStringLiteral("row_count")).toInt(), total);
        }
        const Answer omitted = ask(backend, QStringLiteral("ExportCsv"),
                                   {{QStringLiteral("target_path"), target},
                                    {QStringLiteral("filter"), QJsonObject()}});
        QVERIFY(omitted.ok);
        QCOMPARE(omitted.payload.value(QStringLiteral("row_count")).toInt(), total);
        for (const QJsonObject &bad : {
                 QJsonObject{{QStringLiteral("field"), QStringLiteral("history_date")},
                             {QStringLiteral("direction"), QStringLiteral("sideways")}},
                 QJsonObject{{QStringLiteral("field"), QStringLiteral("run_id")}},
                 QJsonObject{{QStringLiteral("field"), QStringLiteral("history_date")},
                             {QStringLiteral("page"), 1}}}) {
            const Answer refused = ask(backend, QStringLiteral("ExportJson"),
                                       {{QStringLiteral("target_path"), target},
                                        {QStringLiteral("filter"), QJsonObject()},
                                        {QStringLiteral("sort"), bad}});
            QCOMPARE(refused.code, QStringLiteral("ERR_BAD_REQUEST"));
            QVERIFY(!refused.payload.contains(QStringLiteral("row_count")));
            QCOMPARE(ask(backend, QStringLiteral("QueryRuns"),
                         {{QStringLiteral("filter"), QJsonObject()}, {QStringLiteral("sort"), bad}}).code,
                     QStringLiteral("ERR_BAD_REQUEST"));
        }
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ExportFailure)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR", "C:/Windows/Fonts");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    ExportFailureTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "ExportFailureTests.moc"
