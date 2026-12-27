#include "TrayController.h"

#include "AppController.h"
#include "AppSettings.h"
#include "LiveText.h"

#include <QAction>
#include <QCloseEvent>
#include <QApplication>
#include <QIcon>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QQuickWindow>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QWindow>

namespace {

bool g_quitRequested = false;

/// A tiny generated glyph, so the tray needs no embedded FINAL FANTASY XIV
/// asset.
QIcon fallbackIcon()
{
    QPixmap pixmap(32, 32);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(QStringLiteral("#0a84ff")));
    painter.drawRoundedRect(QRectF(1, 1, 30, 30), 8, 8);
    painter.setPen(QPen(QColor(QStringLiteral("#ffffff")), 3));
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(QRectF(8, 8, 16, 16));
    painter.end();
    return {pixmap};
}

} // namespace

namespace mr {

bool TrayController::quitRequested()
{
    return g_quitRequested;
}

void TrayController::requestQuit()
{
    g_quitRequested = true;
}

void TrayController::quitApplication()
{
    requestQuit();
    QCoreApplication::quit();
}

TrayController::TrayController(AppController *controller, AppSettings *settings,
                               QWindow *window, QObject *parent)
    : QObject(parent)
    , m_controller(controller)
    , m_settings(settings)
    , m_window(window)
{
    if (m_controller) {
        connect(m_controller->recording(), &AutomaticRecordingController::warningRaised,
                this, &TrayController::notifyRecordingWarning);
        // Startup status can arrive before this tray exists. Inspect the active
        // serial next turn, after tray setup; UI acknowledgement is independent.
        QTimer::singleShot(0, this, &TrayController::notifyRecordingWarning);
        connect(m_controller->recording(), &AutomaticRecordingController::recoveryRaised,
                this, &TrayController::notifyRecordingRecovery);
        // A Collector found missing while AppController was built is reported
        // before this tray exists, so the same replay looks for it.
        connect(m_controller, &AppController::serviceUnavailable,
                this, &TrayController::notifyServiceUnavailable);
        QTimer::singleShot(0, this, &TrayController::notifyServiceUnavailable);

        m_privacyDeadline.setSingleShot(true);
        connect(&m_privacyDeadline, &QTimer::timeout, this, &TrayController::finishPrivacyWait);
        connect(m_controller, &AppController::captureSettingsChanged, this, [this] {
            if (!m_controller)
                return;
            // A previously reported timeout never authorizes discarding a
            // newer choice, even if the first request is still outstanding.
            if (m_privacyWaitGeneration != m_controller->privacyWriteGeneration()) {
                m_privacyWaitGeneration = m_controller->privacyWriteGeneration();
                m_privacyTimeoutReported = false;
                if (m_privacyDeadline.isActive())
                    m_privacyDeadline.start();
            }
            if (!m_controller->pendingPrivacySettings().isEmpty())
                return;
            m_privacyTimeoutReported = false;
            if (m_privacyDeadline.isActive())
                finishPrivacyWait();
        });
    }
    // Only the main window can spend hours hidden in the tray. Let Qt rebuild
    // its render resources on show, keeping the QML objects and other windows alive.
    if (auto *quickWindow = qobject_cast<QQuickWindow *>(window)) {
        quickWindow->setPersistentSceneGraph(false);
        quickWindow->setPersistentGraphics(false);
    }
    // Without a tray, closing the last window would otherwise exit immediately.
    if (m_window)
        m_window->installEventFilter(this);
    if (!QSystemTrayIcon::isSystemTrayAvailable())
        return;

    m_menu = std::make_unique<QMenu>();
    m_showAction = m_menu->addAction(QString());
    connect(m_showAction, &QAction::triggered, this, &TrayController::showWindow);
    m_pendingWorkAction = m_menu->addAction(QString());
    m_pendingWorkAction->setObjectName(QStringLiteral("pendingWorkAction"));
    m_pendingWorkAction->setEnabled(m_controller != nullptr);
    connect(m_pendingWorkAction, &QAction::triggered, this, [this] {
        showWindow();
        // The main window is shown before its overlay is requested. Leave
        // one event-loop turn for its visibility bindings to catch up.
        QTimer::singleShot(0, this, [this] {
            if (m_controller)
                m_controller->recovery()->requestInbox();
        });
    });
    if (m_controller) {
        connect(m_controller->recovery(), &RecoveryController::changed,
                this, &TrayController::retranslate);
    }
    m_statisticsAction = m_menu->addAction(QString());
    m_statisticsAction->setObjectName(QStringLiteral("statisticsFloatingWindowAction"));
    m_unlockStatisticsAction = m_menu->addAction(QString());
    m_unlockStatisticsAction->setObjectName(QStringLiteral("unlockStatisticsFloatingWindowAction"));
    if (m_controller) {
        auto *overlay = m_controller->statisticsOverlay();
        connect(m_statisticsAction, &QAction::triggered, overlay, &StatisticsOverlayController::toggle);
        connect(m_unlockStatisticsAction, &QAction::triggered, overlay, &StatisticsOverlayController::unlock);
        connect(overlay, &StatisticsOverlayController::visibleChanged, this, &TrayController::retranslate);
        connect(overlay, &StatisticsOverlayController::lockedChanged, this, &TrayController::retranslate);
    } else {
        m_statisticsAction->setEnabled(false);
    }

    // With a controller its text is the capture action's label (refreshCaptureAction).
    m_captureAction = m_menu->addAction(tr("开始捕获"));
    connect(m_captureAction, &QAction::triggered, this, [this] {
        if (m_controller)
            m_controller->toggleCapture();
    });

    m_menu->addSeparator();
    m_quitAction = m_menu->addAction(QString());
    connect(m_quitAction, &QAction::triggered, this, [this] {
        if (!deferUserQuit())
            quitApplication();
    });

    m_tray = new QSystemTrayIcon(this);
    m_tray->setIcon(fallbackIcon());
    m_tray->setContextMenu(m_menu.get());
    retranslate();
    onLanguageChanged(this, &TrayController::retranslate);
    connect(m_tray, &QSystemTrayIcon::activated, this,
            [this](QSystemTrayIcon::ActivationReason reason) {
                if (reason == QSystemTrayIcon::Trigger
                    || reason == QSystemTrayIcon::DoubleClick) {
                    showWindow();
                }
            });
    connect(m_tray, &QSystemTrayIcon::messageClicked, this, &TrayController::showWindow);
    m_tray->show();

    if (m_controller) {
        connect(m_controller, &AppController::maintainerToolsChanged, this, &TrayController::refreshCaptureAction);
        connect(m_controller, &AppController::validationChanged, this,
                &TrayController::refreshCaptureAction);
    }
    refreshCaptureAction();
}

bool TrayController::deferUserQuit()
{
    if (!m_controller || m_controller->pendingPrivacySettings().isEmpty()
        || (m_privacyTimeoutReported && m_privacyWaitGeneration == m_controller->privacyWriteGeneration()))
        return false;
    m_privacyWaitGeneration = m_controller->privacyWriteGeneration();
    if (!m_privacyDeadline.isActive())
        m_privacyDeadline.start(2000);
    return true;
}

void TrayController::finishPrivacyWait()
{
    m_privacyDeadline.stop();
    if (!m_controller || quitRequested())
        return;
    m_privacyTimeoutReported = !m_controller->pendingPrivacySettings().isEmpty();
    if (m_privacyTimeoutReported || m_controller->privacySaveFailed()) {
        const QPointer<AppController> controller(m_controller);
        if (m_window && (!m_window->isVisible() || m_window->windowState() == Qt::WindowMinimized))
            showWindow();
        if (!controller.isNull())
            controller->showToast(tr("未能确认联网设置已保存，请检查设置。再次退出将直接关闭软件。"));
        return;
    }
    quitApplication();
}

bool TrayController::eventFilter(QObject *watched, QEvent *event)
{
    if (!m_window || watched != m_window.data() || event->type() != QEvent::Close || quitRequested())
        return QObject::eventFilter(watched, event);

    if (m_tray && m_settings && m_settings->minimizeToTray()) {
        event->ignore();
        m_window->hide();
        return true;
    }

    if (deferUserQuit()) {
        event->ignore();
        return true;
    }
    if (!m_tray)
        return QObject::eventFilter(watched, event);

    // 关闭时最小化到托盘 is off: closing the window ends the process. Quitting
    // explicitly is what runs the destructors that stop the Collector child,
    // so a closed window never leaves an orphaned server behind.
    quitApplication();
    return QObject::eventFilter(watched, event);
}

// Out of line: std::unique_ptr<QMenu> needs the complete type to destroy it,
// and the header only forward-declares QMenu.
TrayController::~TrayController() = default;

void TrayController::notifyRecordingWarning()
{
    if (!m_controller)
        return;
    const QPointer<AutomaticRecordingController> recording(m_controller->recording());
    if (recording.isNull())
        return;
    const auto serial = recording->warningSerial();
    if (!recording->warningActive() || serial == 0 || serial <= m_lastWarningSerial)
        return;
    m_lastWarningSerial = serial;
    const QString message = recording->warningMessage();
    const QPointer<TrayController> guard(this);
    Q_EMIT recordingWarningRequested(serial, m_tray != nullptr);
    // Direct observers may withdraw this warning or destroy either owner.
    // This guard precedes the native boundary even on offscreen test platforms.
    if (guard.isNull())
        return;
    const auto *currentRecording = recording.data();
    if (!currentRecording || !currentRecording->warningActive() || currentRecording->warningSerial() != serial)
        return;
    deliverRecordingWarning(message);
}

void TrayController::notifyRecordingRecovery()
{
    if (!m_controller)
        return;
    const QPointer<AutomaticRecordingController> recording(m_controller->recording());
    if (recording.isNull())
        return;
    const auto serial = recording->warningSerial();
    if (!recording->recoveryPending() || serial == 0 || serial <= m_lastRecoverySerial)
        return;
    m_lastRecoverySerial = serial;
    const QPointer<TrayController> guard(this);
    Q_EMIT recordingRecoveryRequested(m_tray != nullptr);
    // A direct observer may withdraw this recovery, publish another episode,
    // or destroy either owner before the native boundary.
    if (guard.isNull())
        return;
    const auto *currentRecording = recording.data();
    if (!currentRecording || !currentRecording->recoveryPending() || currentRecording->warningSerial() != serial)
        return;
    deliverRecordingRecovery();
}

void TrayController::notifyServiceUnavailable()
{
    if (!m_controller)
        return;
    const auto serial = m_controller->serviceNoticeSerial();
    const QString message = m_controller->serviceUnavailableMessage();
    if (message.isEmpty() || serial == m_lastServiceNoticeSerial)
        return;
    // A window on screen says it itself, in its toast and title bar. Started in
    // the tray at login it is hidden, and nothing else would say that nothing
    // is being recorded.
    if (m_window && m_window->isVisible() && m_window->visibility() != QWindow::Minimized)
        return;
    m_lastServiceNoticeSerial = serial;
    deliverRecordingWarning(message);
}

void TrayController::deliverRecordingWarning(const QString &message)
{
    // Logical request tests must not make noise or notify the user's desktop.
    // Real Windows delivery is still subject to audio and notification policies.
    const QString platform = QGuiApplication::platformName();
    if (platform == QLatin1String("offscreen") || platform == QLatin1String("minimal"))
        return;
    QApplication::beep();
    if (m_tray)
        m_tray->showMessage(tr("无法自动记录"), message, QSystemTrayIcon::Warning);
}

void TrayController::deliverRecordingRecovery()
{
    // The same boundary and the same channel as the warning this answers.
    const QString platform = QGuiApplication::platformName();
    if (platform == QLatin1String("offscreen") || platform == QLatin1String("minimal"))
        return;
    QApplication::beep();
    if (m_tray)
        m_tray->showMessage(tr("自动记录已恢复"), tr("已重新读取到游戏数据，可以继续自动记录。"),
                            QSystemTrayIcon::Information);
}

void TrayController::refreshCaptureAction()
{
    if (!m_captureAction || !m_controller)
        return;
    m_captureAction->setText(m_controller->captureActionLabel());
    m_captureAction->setVisible(m_controller->maintainerToolsVisible());
    m_captureAction->setEnabled(m_controller->captureActionEnabled());
}

void TrayController::retranslate()
{
    if (!m_tray)
        return;
    m_showAction->setText(tr("显示主窗口"));
    if (m_pendingWorkAction)
        m_pendingWorkAction->setText(tr("待处理（%1）")
                                       .arg(m_controller ? m_controller->recovery()->count() : 0));
    if (m_statisticsAction) {
        m_statisticsAction->setText(m_controller && m_controller->statisticsOverlay()->visible()
                                   ? tr("隐藏统计浮窗") : tr("显示统计浮窗"));
        m_unlockStatisticsAction->setText(tr("解锁统计浮窗"));
        m_unlockStatisticsAction->setVisible(m_controller && m_controller->statisticsOverlay()->locked());
    }
    m_quitAction->setText(tr("退出"));
    m_tray->setToolTip(tr("FF14 导随记录器"));
    refreshCaptureAction();
}

void TrayController::showWindow()
{
    if (!m_window)
        return;
    if (m_window->windowState() == Qt::WindowMinimized)
        m_window->showNormal();
    else
        m_window->setVisible(true);
    m_window->raise();
    m_window->requestActivate();
}

} // namespace mr
