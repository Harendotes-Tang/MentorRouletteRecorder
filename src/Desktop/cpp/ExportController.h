#pragma once

// ---------------------------------------------------------------------------
// CSV / JSON export, database backup and the sanitized diagnostics report.
//
// The Collector does every write; this object only picks the target path and
// reports what came back - including when nothing came back at all, which is
// what a synchronous pipe failure looks like.
// ---------------------------------------------------------------------------

#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QObject>
#include <QSGRendererInterface>
#include <QString>
#include <QVariantMap>
#include <QStringList>

#include <functional>

namespace mr {

class IBackend;

/// What the diagnostics report says about this Desktop (issue #69,
/// docs/capture-diagnostics.md §9): how the main window draws and whether the
/// 统计浮窗 sits over the game, read when the report is asked for.
struct DesktopReportReading
{
    QSGRendererInterface::GraphicsApi graphicsApi = QSGRendererInterface::Unknown;
    /// PCI vendor id of the adapter the main window renders on; 0 when the
    /// graphics API reports none (OpenGL, the software renderer).
    quint64 gpuVendorId = 0;
    /// Interface animations run: Windows 显示动画 as it is when the report is asked for
    /// (Runtime.reduceMotion follows the setting while the Desktop runs).
    bool animations = true;
    bool floatingWindowVisible = false;
    bool floatingWindowMini = false;
    bool floatingWindowLocked = false;
};

class ExportController : public QObject
{
    Q_OBJECT

public:
    explicit ExportController(QObject *parent = nullptr);

    void setBackend(IBackend *backend);

    /// Where the next export goes when the interactive file chooser is
    /// suppressed (--export-target), so a test or screenshot run never blocks
    /// on a modal dialog.
    void setTargetOverride(const QString &directory);
    QString targetOverride() const { return m_targetOverride; }
    /// Test seam: choose a path (empty cancels), then separately confirm replacement if it exists.
    void setSaveDialogForTesting(std::function<QString(const QString &suggestedPath, const QString &filter)> dialog,
                                 std::function<bool(const QString &path)> confirmReplace = {})
    {
        m_saveDialog = std::move(dialog);
        m_confirmReplace = std::move(confirmReplace);
    }

    /// The filter QueryRuns is currently showing, so an export covers exactly
    /// the rows the user is looking at.
    void setHistoryFilter(const QJsonObject &filter) { m_historyFilter = filter; }
    void setCheckedRunIds(const QStringList &ids) { m_checkedRunIds = ids; }
    /// 勾选时只按精确 ID 导出，包括明确选中的回收站记录。
    QJsonObject effectiveHistoryFilter() const;
    /// The sort the history list is showing (RunListModel::sortField / sortAscending), so a
    /// file reads top to bottom the way the list does: 最早在前 on screen is earliest first in
    /// the file. Until it is set, no sort is sent and the Collector writes newest entered first.
    void setHistorySort(const QString &field, bool ascending);
    /// The $defs/RunSort an export sends; empty until setHistorySort().
    QJsonObject historySort() const;

    void exportCsv(const QJsonArray &largeTargets = {});
    void exportJson(const QJsonArray &largeTargets = {});
    /// 立即备份 and the daily backup. Ignored while one runs: each would write another copy
    /// and push the oldest kept one out of the managed folder (audit 2026-11-03 K1-8).
    void backupDatabase();
    bool backupRunning() const { return m_backupRunning; }
    void exportDiagnosticsReport();
    /// Asked each time a diagnostics report is exported, for the request's
    /// `desktop` object (describeDesktop()). Without one the request has none
    /// and the report leaves the section out.
    void setDesktopStateProvider(std::function<QJsonObject()> provider)
    {
        m_desktopState = std::move(provider);
    }
    /// The $defs/DiagnosticsDesktopState for \a reading: declared tokens and
    /// flags only, never an adapter name. Pure, so the tokens are pinned
    /// without a window.
    static QJsonObject describeDesktop(const DesktopReportReading &reading);
    /// Open the folder holding the database in the system file manager.
    /// \a databasePath is GetStatus.database_path; empty falls back to the
    /// per-user data directory.
    void openDatabaseFolder(const QString &databasePath);
    /// Open the Collector's `logs` folder (collector-*.log) under the data
    /// directory; the 新区服采证 file list points a player there.
    void openLogsFolder();

    /// 完整性校验: CheckDatabaseIntegrity. Ignored while one is running.
    void checkDatabaseIntegrity();
    bool integrityCheckRunning() const { return m_integrityRunning; }
    /// The last outcome, empty before the first check:
    ///   state          "passed" | "failed" | "unsupported" | "error"
    ///   passed, detail, checked_at_utc   (from the reply, when there was one)
    ///   text           the line the settings page shows
    ///   error          true when that line is a problem (red / orange)
    QVariantMap integrityCheckResult() const { return m_integrityResult; }

    /// The settings-page sentence for one CheckDatabaseIntegrity outcome.
    /// Pure, so the wording is pinned without a backend. \a unknownMessage: the
    /// failure refused the message type itself (BackendReply::isUnknownMessage).
    static QVariantMap describeIntegrityResult(bool ok, const QVariantMap &payload,
                                               const QString &errorCode,
                                               const QString &errorMessage, bool unknownMessage);

Q_SIGNALS:
    void toastRequested(const QString &message);
    /// A BackupDatabase request completed and the Collector confirmed the copy.
    /// The daily auto-backup stamps its date from this, never from the attempt.
    void backupSucceeded();
    void backupRunningChanged();
    void integrityCheckChanged();

private:
    enum class ExportFormat : quint8 { Csv, Json };
    void exportRuns(ExportFormat format, const QJsonArray &largeTargets);

    /// Returns the path or an empty string on cancellation. \a confirmedReplace requires explicit
    /// approval for an existing file. The --export-target folder always uses atomic creation.
    QString chooseExportPath(const QString &suggestedName, const QString &filter, bool *confirmedReplace);
    /// Sends ExportDiagnosticsReport and toasts the outcome; a request carrying \a desktop that a
    /// Collector older than the section refuses is sent once more without it.
    void requestDiagnosticsReport(IBackend *backend, const QString &target, bool replace,
                                  const QJsonObject &desktop);
    /// Hands the existing local \a folder to the shell and toasts whether it was opened.
    void openFolder(const QString &folder);

    std::function<QString(const QString &, const QString &)> m_saveDialog;
    std::function<bool(const QString &)> m_confirmReplace;
    std::function<QJsonObject()> m_desktopState;
    bool m_backupRunning = false;

    QPointer<IBackend> m_backend;
    // A pipe reconnect can select another database without replacing IBackend.
    quint64 m_connectionGeneration = 0;
    QJsonObject m_historyFilter;
    QStringList m_checkedRunIds;
    QString m_sortField;
    bool m_sortAscending = false;
    QString m_targetOverride;
    bool m_integrityRunning = false;
    QVariantMap m_integrityResult;
    /// The answer m_integrityResult was described from, so a language switch can
    /// describe it again; empty until a check has answered.
    std::function<QVariantMap()> m_describeIntegrity;
};

} // namespace mr
