#include "ExportController.h"
#include <QJsonArray>

#include "CollectorProcess.h"
#include "CollectorText.h"
#include "Formatters.h"
#include "IBackend.h"
#include "LiveText.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>
#include <QStandardPaths>
#include <QUrl>

namespace {

/// A human size for a backup or an export.
QString byteSize(double bytes)
{
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(static_cast<qint64>(bytes));
    if (bytes < 1024.0 * 1024.0)
        return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 2);
}

QString stamp(const QString &format)
{
    return QDateTime::currentDateTime().toString(format);
}

} // namespace

namespace mr {

ExportController::ExportController(QObject *parent) : QObject(parent)
{
    // The integrity result's sentence is the only text kept here.
    onLanguageChanged(this, [this] {
        if (!m_describeIntegrity)
            return;
        m_integrityResult = m_describeIntegrity();
        Q_EMIT integrityCheckChanged();
    });
}

void ExportController::setBackend(IBackend *backend)
{
    if (m_backend == backend)
        return;
    if (m_backend)
        disconnect(m_backend, &IBackend::connectionChanged, this, nullptr);
    ++m_connectionGeneration;
    m_backend = backend;
    if (backend)
        connect(backend, &IBackend::connectionChanged, this, [this] { ++m_connectionGeneration; });
}

void ExportController::setTargetOverride(const QString &directory)
{
    m_targetOverride = directory;
}

QString ExportController::chooseExportPath(const QString &suggestedName,
                                           const QString &filter, bool *confirmedReplace)
{
    // The Collector refuses any target outside the user's own profile
    // (ERR_EXPORT_FAILED), so the dialog starts in 文档 and the non-interactive
    // fallback stays there too.
    const QString documents =
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);

    *confirmedReplace = false;
    if (!m_targetOverride.isEmpty()) {
        QDir().mkpath(m_targetOverride);
        return QDir(m_targetOverride).absoluteFilePath(suggestedName);
    }

    // A save dialog only returns the path, even if its native overwrite prompt was never shown.
    QFileDialog::Options options = QFileDialog::DontConfirmOverwrite;
#ifdef Q_OS_MACOS
    // The native macOS chooser ignores DontConfirmOverwrite.
    options |= QFileDialog::DontUseNativeDialog;
#endif
    const QString suggested = QDir(documents).absoluteFilePath(suggestedName);
    const QPointer<ExportController> guard(this);
    const auto saveDialog = m_saveDialog;
    QString path = saveDialog ? saveDialog(suggested, filter)
        : QFileDialog::getSaveFileName(nullptr, tr("选择保存位置"), suggested, filter, nullptr, options);
    if (guard.isNull() || path.isEmpty())
        return {};

    QFileInfo existing(path);
    existing.stat();
    if (!existing.isFile())
        return path;

    bool accepted = false;
    if (const auto confirm = m_confirmReplace) {
        accepted = confirm(path);
    } else {
        QMessageBox prompt(QMessageBox::Question, tr("替换现有文件"),
                           tr("文件「%1」已存在。是否替换？").arg(QDir::toNativeSeparators(path)));
        prompt.setTextFormat(Qt::PlainText);
        auto *replace = prompt.addButton(tr("替换"), QMessageBox::AcceptRole);
        auto *cancel = prompt.addButton(tr("取消"), QMessageBox::RejectRole);
        prompt.setDefaultButton(cancel);
        prompt.setEscapeButton(cancel);
        prompt.exec();
        accepted = prompt.clickedButton() == replace;
    }
    if (guard.isNull() || !accepted)
        return {};

    // If the target changed while the question was open, fall back to an atomic create.
    // The Collector will refuse it if there is still a file at this path.
    const QFileInfo current(path);
    *confirmedReplace = current.isFile()
        && current.size() == existing.size()
        && current.birthTime() == existing.birthTime()
        && current.lastModified() == existing.lastModified();
    return path;
}

QJsonObject ExportController::effectiveHistoryFilter() const
{
    if (m_checkedRunIds.isEmpty())
        return m_historyFilter;
    QJsonArray ids;
    for (const QString &id : m_checkedRunIds)
        ids.append(id);
    return {{QStringLiteral("run_id"), ids}, {QStringLiteral("include_deleted"), true}};
}

void ExportController::setHistorySort(const QString &field, bool ascending)
{
    m_sortField = field;
    m_sortAscending = ascending;
}

QJsonObject ExportController::historySort() const
{
    if (m_sortField.isEmpty())
        return {};
    return {{QStringLiteral("field"), m_sortField},
            {QStringLiteral("direction"),
             m_sortAscending ? QStringLiteral("asc") : QStringLiteral("desc")}};
}

void ExportController::exportCsv(const QJsonArray &largeTargets)
{
    exportRuns(ExportFormat::Csv, largeTargets);
}

void ExportController::exportJson(const QJsonArray &largeTargets)
{
    exportRuns(ExportFormat::Json, largeTargets);
}

void ExportController::exportRuns(ExportFormat format, const QJsonArray &largeTargets)
{
    if (!m_backend)
        return;
    const bool csv = format == ExportFormat::Csv;
    // The save dialog runs its own event loop. Preserve the checked set and
    // sort the player requested even if another refresh arrives there.
    const QJsonObject filter = largeTargets.isEmpty() ? effectiveHistoryFilter() : QJsonObject{};
    const QJsonObject sort = historySort();
    const QPointer<ExportController> guard(this);
    const auto backend = m_backend;
    const quint64 generation = m_connectionGeneration;
    bool replace = false;
    const QString path = chooseExportPath(
        QStringLiteral("mentor_runs_") + stamp(QStringLiteral("yyyy-MM-dd"))
            + (csv ? QStringLiteral(".csv") : QStringLiteral(".json")),
        csv ? QStringLiteral("CSV (*.csv)") : QStringLiteral("JSON (*.json)"), &replace);
    if (guard.isNull() || !backend || path.isEmpty())
        return;
    if (generation != m_connectionGeneration || !backend->isConnected()) {
        Q_EMIT toastRequested(tr("导出失败：后台服务已切换。"));
        return;
    }

    BackendReply *reply = csv
        ? backend->exportCsv(path, filter, replace, sort, largeTargets)
        : backend->exportJson(path, filter, replace, sort, largeTargets);
    reply->whenDone(this, [this, csv](bool ok, const QVariantMap &payload, const QString &code,
                                    const QString &message) {
        if (!ok) {
            Q_EMIT toastRequested(tr("导出失败：%1").arg(message.isEmpty() ? code : message));
            return;
        }
        // One arg() call for all three: a chained call would also replace a "%2" the chosen
        // path itself holds.
        Q_EMIT toastRequested(
            (csv ? tr("已导出 %1 · %2 行 · %3") : tr("已导出 %1 · %2 条 · %3"))
                .arg(QDir::toNativeSeparators(payload.value(QStringLiteral("target_path")).toString()),
                     QString::number(payload.value(QStringLiteral("row_count")).toInt()),
                     byteSize(payload.value(QStringLiteral("byte_count")).toDouble())));
    });
}

void ExportController::backupDatabase()
{
    if (!m_backend || m_backupRunning)
        return;
    m_backupRunning = true;
    Q_EMIT backupRunningChanged();
    // No target_path: that selects the Collector's managed backups folder next
    // to the database, which is also the folder it prunes to 14 copies. A path
    // of our own would defeat both.
    // whenDone() also covers a request that failed before it was sent, so the
    // flag always comes down.
    m_backend->backupDatabase()->whenDone(
        this, [this](bool ok, const QVariantMap &payload, const QString &code,
                     const QString &message) {
            m_backupRunning = false;
            Q_EMIT backupRunningChanged();
            if (!ok) {
                Q_EMIT toastRequested(tr("备份失败：%1").arg(message.isEmpty() ? code : message));
                return;
            }
            if (!payload.value(QStringLiteral("integrity_check_passed")).toBool()) {
                Q_EMIT toastRequested(tr("备份的数据检查未通过，不能确认这份备份可用。请重试。"));
                return;
            }
            Q_EMIT backupSucceeded();
            Q_EMIT toastRequested(
                tr("备份已保存到 %1 · %2 · 数据检查通过 · 已清理 %3 份旧备份")
                    .arg(QDir::toNativeSeparators(
                             payload.value(QStringLiteral("target_path")).toString()),
                         byteSize(payload.value(QStringLiteral("byte_count")).toDouble()),
                         QString::number(payload.value(QStringLiteral("pruned_count")).toInt())));
        });
}

void ExportController::exportDiagnosticsReport()
{
    // The Collector writes the report itself, through the ExportDiagnosticsReport
    // message, so the counters and the parser errors are those of the process
    // that has been capturing.
    if (!m_backend) {
        Q_EMIT toastRequested(tr("后台服务尚未连接，暂时无法导出诊断报告。请稍后重试。"));
        return;
    }

    // The save dialog runs its own event loop, as in exportRuns: this object or
    // its backend may be gone or replaced when it returns.
    const QPointer<ExportController> guard(this);
    const auto backend = m_backend;
    const quint64 generation = m_connectionGeneration;
    bool replace = false;
    const QString target = chooseExportPath(
        QStringLiteral("mentor_diagnostics_")
            + stamp(QStringLiteral("yyyy-MM-dd_HHmmss")) + QStringLiteral(".json"),
        tr("诊断报告 (*.json)"), &replace);

    // Empty means the user closed the dialog. The contract would read an
    // omitted target_path as "the managed folder", which is not what somebody
    // who just pressed 取消 asked for.
    if (guard.isNull() || !backend || target.isEmpty())
        return;
    if (generation != m_connectionGeneration || !backend->isConnected()) {
        Q_EMIT toastRequested(tr("诊断报告导出失败：后台服务已切换。"));
        return;
    }

    // Read after the dialog: the state the report describes is the one at the
    // moment it is written, not when the button was pressed.
    requestDiagnosticsReport(backend, target, replace,
                             m_desktopState ? m_desktopState() : QJsonObject());
}

void ExportController::requestDiagnosticsReport(IBackend *backend, const QString &target,
                                                bool replace, const QJsonObject &desktop)
{
    const quint64 generation = m_connectionGeneration;
    BackendReply *reply = backend->exportDiagnosticsReport(target, replace, desktop);
    reply->whenDone(this, [this, guard = QPointer<BackendReply>(reply), sent = QPointer<IBackend>(backend),
                           generation, target, replace, withDesktop = !desktop.isEmpty()](
                              bool ok, const QVariantMap &payload, const QString &code,
                              const QString &message) {
            // A Collector older than the desktop section (contracts/CHANGELOG.md,
            // 2026-12-06) refuses the whole request for that field alone. The report
            // is what the user asked for, so it is asked for once more without the
            // section. A refusal of anything else - a token this Collector does not
            // know included - is shown as it is, so a contract mismatch is not hidden.
            if (!ok && withDesktop && sent && generation == m_connectionGeneration && sent->isConnected()
                && collector_text::refusesUnknownField(guard, code, message, QStringLiteral("desktop"))) {
                requestDiagnosticsReport(sent, target, replace, {});
                return;
            }
            if (!ok) {
                Q_EMIT toastRequested(message.isEmpty() ? tr("诊断报告导出失败：%1").arg(code)
                                                        : message);
                return;
            }
            Q_EMIT toastRequested(
                tr("诊断报告已保存到 %1（%2，不含游戏内容、网络地址和个人路径）")
                    .arg(QDir::toNativeSeparators(
                             payload.value(QStringLiteral("target_path")).toString()),
                         byteSize(static_cast<double>(
                             payload.value(QStringLiteral("byte_count")).toLongLong()))));
        });
}

namespace {

QString graphicsApiToken(QSGRendererInterface::GraphicsApi api)
{
    switch (api) {
    case QSGRendererInterface::Unknown:
        return QStringLiteral("UNKNOWN");
    case QSGRendererInterface::Direct3D11:
        return QStringLiteral("DIRECT3D11");
    case QSGRendererInterface::Direct3D12:
        return QStringLiteral("DIRECT3D12");
    case QSGRendererInterface::OpenGL:
        return QStringLiteral("OPENGL");
    case QSGRendererInterface::Vulkan:
        return QStringLiteral("VULKAN");
    case QSGRendererInterface::Software:
        return QStringLiteral("SOFTWARE");
    default:
        return QStringLiteral("OTHER");
    }
}

QString gpuVendorToken(quint64 vendorId)
{
    switch (vendorId) {
    case 0:
        return QStringLiteral("UNKNOWN");
    case 0x10DE:
        return QStringLiteral("NVIDIA");
    case 0x1002:
        return QStringLiteral("AMD");
    case 0x8086:
        return QStringLiteral("INTEL");
    case 0x1414: // WARP, the Microsoft Basic Render Driver.
        return QStringLiteral("MICROSOFT");
    default:
        return QStringLiteral("OTHER");
    }
}

} // namespace

QJsonObject ExportController::describeDesktop(const DesktopReportReading &reading)
{
    return {
        {QStringLiteral("graphics_api"), graphicsApiToken(reading.graphicsApi)},
        {QStringLiteral("gpu_vendor"), gpuVendorToken(reading.gpuVendorId)},
        {QStringLiteral("animations"), reading.animations},
        {QStringLiteral("floating_window"),
         QJsonObject{{QStringLiteral("visible"), reading.floatingWindowVisible},
                     {QStringLiteral("form"), reading.floatingWindowMini ? QStringLiteral("MINI")
                                                                         : QStringLiteral("FULL")},
                     {QStringLiteral("locked"), reading.floatingWindowLocked}}},
    };
}

QVariantMap ExportController::describeIntegrityResult(bool ok, const QVariantMap &payload,
                                                      const QString &errorCode,
                                                      const QString &errorMessage, bool unknownMessage)
{
    QVariantMap result;
    if (!ok) {
        // A Collector older than the message refuses its type: a missing
        // feature, not a damaged database.
        result.insert(QStringLiteral("state"),
                      unknownMessage ? QStringLiteral("unsupported") : QStringLiteral("error"));
        result.insert(QStringLiteral("error"), true);
        result.insert(QStringLiteral("text"),
                      unknownMessage
                          ? tr("当前后台服务不支持数据完整性检查，请更新软件后重试。")
                          : tr("数据完整性检查未完成：%1")
                                .arg(errorMessage.isEmpty() ? errorCode : errorMessage));
        return result;
    }

    const bool passed = payload.value(QStringLiteral("passed")).toBool();
    const QString detail = payload.value(QStringLiteral("detail")).toString();
    const QString checkedAt = payload.value(QStringLiteral("checked_at_utc")).toString();
    result.insert(QStringLiteral("state"),
                  passed ? QStringLiteral("passed") : QStringLiteral("failed"));
    result.insert(QStringLiteral("passed"), passed);
    result.insert(QStringLiteral("detail"), detail);
    result.insert(QStringLiteral("checked_at_utc"), checkedAt);
    result.insert(QStringLiteral("error"), !passed);
    result.insert(QStringLiteral("text"),
                  passed ? tr("数据完整性检查通过 · %1")
                               .arg(Formatters::localTime(checkedAt))
                         : tr("数据完整性检查未通过：%1")
                               .arg(detail.isEmpty() ? tr("未说明原因")
                                                     : detail));
    return result;
}

void ExportController::checkDatabaseIntegrity()
{
    if (!m_backend || m_integrityRunning)
        return;
    m_integrityRunning = true;
    Q_EMIT integrityCheckChanged();

    // whenDone() also covers a request that failed before it was sent (pipe
    // down): the button must come back either way.
    BackendReply *reply = m_backend->checkDatabaseIntegrity();
    const QPointer<BackendReply> guard(reply);
    reply->whenDone(
        this, [this, guard](bool ok, const QVariantMap &payload, const QString &code,
                            const QString &message) {
            m_integrityRunning = false;
            const bool unknownMessage = BackendReply::isUnknownMessage(guard);
            m_describeIntegrity = [ok, payload, code, message, unknownMessage] {
                return describeIntegrityResult(ok, payload, code, message, unknownMessage);
            };
            m_integrityResult = m_describeIntegrity();
            Q_EMIT integrityCheckChanged();
        });
}

void ExportController::openDatabaseFolder(const QString &databasePath)
{
    QString folder = databasePath.isEmpty() ? QString() : QFileInfo(databasePath).absolutePath();
    if (folder.isEmpty() || !QDir(folder).exists()) {
        // No database named yet: the folder the Collector uses (MR_DATA_DIR, else
        // %LOCALAPPDATA%\MentorRecorder). Opening it never creates it (audit I3-7).
        folder = CollectorProcess::collectorDataDirectory();
        if (folder.isEmpty() || !QDir(folder).exists()) {
            Q_EMIT toastRequested(folder.isEmpty()
                ? tr("找不到数据文件夹。")
                : tr("数据文件夹还不存在：%1。后台服务启动后会创建它。").arg(QDir::toNativeSeparators(folder)));
            return;
        }
    }
    // A shell hand-off to a local folder, never to a URL derived from backend
    // data. AppController::openCaptureValidationFolder() is the other one.
    openFolder(folder);
}

void ExportController::openFolder(const QString &folder)
{
    // The shell can refuse (no file manager registered, a policy): then the folder is
    // named to be opened by hand rather than reported opened (review 2026-12-16, 4.2).
    const QString shown = QDir::toNativeSeparators(folder);
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(folder))) {
        Q_EMIT toastRequested(tr("没能打开 %1，请在文件资源管理器中自行打开。").arg(shown));
        return;
    }
    Q_EMIT toastRequested(tr("已打开 %1").arg(shown));
}

void ExportController::openLogsFolder()
{
    const QString dataDir = CollectorProcess::collectorDataDirectory();
    const QString folder = dataDir.isEmpty() ? QString() : QDir(dataDir).filePath(QStringLiteral("logs"));
    if (folder.isEmpty() || !QDir(folder).exists()) {
        Q_EMIT toastRequested(folder.isEmpty()
            ? tr("找不到日志文件夹。")
            : tr("日志文件夹还不存在：%1。后台服务写入日志后会创建它。").arg(QDir::toNativeSeparators(folder)));
        return;
    }
    // A local folder only, as openDatabaseFolder() above.
    openFolder(folder);
}

} // namespace mr
