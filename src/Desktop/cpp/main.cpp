// ---------------------------------------------------------------------------
// MentorRecorder.Desktop entry point.
//
// Besides starting the UI this binary supports a headless screenshot mode,
// used to review the layout without a human at the keyboard:
//
//   MentorRecorder.Desktop --screenshot out.png --page 1 --theme dark
//                          [--mock-npcap-missing] [--mock-live entered] [--mock-profiles]
//                          [--mock-pending-identity]
//                          [--mock-adapter-undetermined]
//                          [--mock-first-run] [--mock-open-detail]
//                          [--mock-open-edit] [--show-disclosure]
//                          [--mock-open-create] [--mock-wizard-step 1|2|3]
//                          [--mock-detail-tab refl] [--mock-open-reflection]
//                          [--mock-ui-style classic] [--settings-tab tts]
//                          [--ui-language en]
//                          [--mock-calibration done] [--mock-shared consent]
//                          [--mock-update-available] [--mock-update-download ready]
//                          [--mock-recording-state waiting-verified]
//                          [--mock-validation-state recording] [--mock-open-evidence steps|report|identity]
//                          [--mock-open-community local|public|offline|new|submit|review]
//                          [--export-target DIR] [--open-detail] [--open-edit]
//                          [--screenshot-size WxH] [--mock-speech azure]
//                          [--mock-open-speech-confirm] [--mock-speech-preview]
//
//   MentorRecorder.Desktop --speech-selftest file.wav   (hidden; exit 0 = played)
//   MentorRecorder.Desktop --screenshot out.png --motion-probe theme
//                          (hidden; writes out-t0.png ... out-t600.png with the
//                          animations on, see Motion.h)
//
// --show-disclosure, --export-target, --open-detail, --open-edit,
// --settings-tab and --screenshot-size work with either backend. --export-target
// replaces the interactive file chooser with a fixed directory, so an unattended
// run never blocks on a modal dialog. A screenshot run that logged a QML or
// JavaScript runtime warning still writes its frame and then exits 10. A mock run
// that asserts text with --verify-text while the 无法自动记录 notice it did not ask
// for (--mock-recording-state) covers the page writes its frame and exits 13.
//
// It never opens a listening socket and never performs a network request.
// ---------------------------------------------------------------------------

#include "AppController.h"
#include "BundledFonts.h"
#include "BuildFlavour.h"
#include "CollectorProcess.h"
#include <memory>
#include "AppSettings.h"
#include "DisplayTimeZone.h"
#include "LanguageManager.h"
#include "GameNames.h"
#include "ReleaseNotesController.h"
#include "EvidenceSubmissionController.h"
#include "ExportController.h"
#include "Formatters.h"
#include "IpcBackend.h"
#include "JobCatalog.h"
#include "MockBackend.h"
#include "Motion.h"
#include "NoteImageStore.h"
#include "ImportRecordsController.h"
#include "ReflectionLibraryController.h"
#include "ReflectionShareController.h"
#include "QmlWarningCounter.h"
#include "QmlRuntime.h"
#include "RoleCatalog.h"
#include "RunFormValidator.h"
#include "PipeName.h"
#include "ReplayGraphics.h"
#include "SingleInstanceGuard.h"
#include "SpeechPlayer.h"
#include "StatisticsOverlayController.h"
#include "TrayController.h"
#include "TtsService.h"
#include "workflows/DisplayTimeZoneSync.h"

#include <algorithm>
#include <atomic>
#include <bit>

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFont>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QStandardPaths>
#include <QStyleHints>
#include <QQuickWindow>
#include <QScreen>
#include <rhi/qrhi.h>
#include <QScopeGuard>
#include <QSystemTrayIcon>
#ifdef Q_OS_WIN
#include <dwmapi.h>
#include <windows.h>
#endif
#include <QTimer>

#include <cstdlib>
#include <cstdio>

namespace {

/// Set for a screenshot run only: every diagnostic is offered to it (review DT4-X5).
mr::QmlWarningCounter *g_qmlWarnings = nullptr;

/// Send Qt/QML diagnostics to stderr even for the Windows GUI subsystem.
/// This keeps headless screenshot and CI failures observable when stdout and
/// stderr are redirected by a build script.
void stderrMessageHandler(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    if (g_qmlWarnings)
        g_qmlWarnings->noteMessage(type, context, message);

    const char *const level = [type] {
        switch (type) {
        case QtDebugMsg: return "debug";
        case QtInfoMsg: return "info";
        case QtWarningMsg: return "warning";
        case QtCriticalMsg: return "critical";
        case QtFatalMsg: return "fatal";
        }
        return "info";
    }();

    const QByteArray encoded = message.toUtf8();
    std::fprintf(stderr, "[%s] %s\n", level, encoded.constData());
    std::fflush(stderr);
}

/// True when the valued option \a name appears in the raw argument vector, as
/// "--name value" or "--name=value" - both spellings the parser accepts
/// (AppSettings::hasRawOption, review I1-6).
bool hasRawArgument(int argc, char **argv, const char *name)
{
    QStringList arguments;
    arguments.reserve(argc);
    for (int i = 0; i < argc; ++i)
        arguments.append(QString::fromLocal8Bit(argv[i]));
    return mr::AppSettings::hasRawOption(arguments, QString::fromLatin1(name));
}

/// The interface could not be loaded, which for a player means a damaged or
/// incomplete installation. A GUI-subsystem process has no console for the
/// diagnostics, so without this the program would simply never appear - at a
/// login start included (review I1-7). Harness runs keep failing quietly.
void reportInterfaceFailure()
{
#ifdef Q_OS_WIN
    const QString title = QCoreApplication::translate("main", "FF14 导随记录器");
    const QString text = QCoreApplication::translate(
        "main", "界面文件缺失或已损坏，软件无法打开。请重新安装本软件后再试。");
    ::MessageBoxW(nullptr, reinterpret_cast<const wchar_t *>(text.utf16()),
                  reinterpret_cast<const wchar_t *>(title.utf16()),
                  MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
#endif
}

/// Application font stack.
///
/// Normal runs ask for the prototype's stack; Qt falls through the list until
/// a family exists on the machine. Bundled static Noto faces also cover sharing
/// and offscreen rendering; installed Windows faces remain optional fallbacks
/// and are never redistributed.
void installApplicationFont(bool screenshotMode)
{
    // On Windows the hinted static faces of Microsoft YaHei UI lead. Windows 11
    // installs Noto Sans SC as one variable font (NotoSansSC-VF.ttf), of which
    // Qt's Windows font database sees only the default instance: every bold is
    // then synthesised (strokes smear into each other) and the regular weight
    // renders thin and unhinted at the 12-13 px the UI uses, so the page reads
    // worse than the same text in YaHei. The prototype's own stack names YaHei
    // as its Windows fallback; elsewhere Noto Sans SC keeps the first place.
    const QStringList families0{
#ifdef Q_OS_WIN
        QStringLiteral("Microsoft YaHei UI"),
        QStringLiteral("Microsoft YaHei"),
        QStringLiteral("Noto Sans SC"),
#else
        QStringLiteral("Noto Sans SC"),
        QStringLiteral("Microsoft YaHei UI"),
        QStringLiteral("Microsoft YaHei"),
#endif
        QStringLiteral("Segoe UI"),
    };
    QStringList families = families0;

    // 中文分享图片也使用内置静态字重，不再依赖另一台电脑是否安装 Noto。
    mr::registerBundledFonts();

    // 内置字体异常时仍保留原有宋体回退，避免标题静默变成无衬线字体。
    QFont::insertSubstitutions(QStringLiteral("Noto Serif SC"),
                               {QStringLiteral("MR Reflection Serif"),
                                QStringLiteral("Noto Serif CJK SC"),
                                QStringLiteral("Songti SC"),
                                QStringLiteral("SimSun"),
                                QStringLiteral("NSimSun")});
    QFont::insertSubstitutions(QStringLiteral("MR Reflection Serif"),
                               {QStringLiteral("Noto Serif CJK SC"),
                                QStringLiteral("Songti SC"),
                                QStringLiteral("SimSun"),
                                QStringLiteral("NSimSun")});

#ifdef Q_OS_WIN
    if (screenshotMode) {
        bool loadedCjkFont = QFontDatabase::hasFamily(QStringLiteral("Noto Sans SC"));
        const QString windowsDir = qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows"));
        for (const char *file : {"Fonts/msyh.ttc", "Fonts/simhei.ttf"}) {
            const QString path = QDir(windowsDir).filePath(QString::fromLatin1(file));
            if (!QFileInfo::exists(path))
                continue;
            const int id = QFontDatabase::addApplicationFont(path);
            const QStringList registered = QFontDatabase::applicationFontFamilies(id);
            loadedCjkFont = loadedCjkFont || (id >= 0 && !registered.isEmpty());
            for (const QString &family : registered) {
                if (!families.contains(family))
                    families.append(family);
            }
        }
        if (!loadedCjkFont) {
            qCritical("Cannot load a CJK font for screenshot verification.");
            std::exit(6);
        }
        // Theme.monoFamily picks Consolas in the eorzea style; without it the
        // offscreen "monospace" fallback lands on Cinzel and paths render in
        // capitals. Optional: a machine without the file keeps the fallback.
        const QString monoFontPath = QDir(windowsDir).filePath(QStringLiteral("Fonts/consola.ttf"));
        if (QFileInfo::exists(monoFontPath))
            QFontDatabase::addApplicationFont(monoFontPath);
        // The 繁體中文 and 日本語 interfaces lead with their own UI faces
        // (LanguageManager::preferredFamiliesFor); offscreen sees only what is
        // registered here. Optional: without them those screenshots keep YaHei.
        for (const char *file : {"Fonts/msjh.ttc", "Fonts/YuGothM.ttc", "Fonts/meiryo.ttc"}) {
            const QString path = QDir(windowsDir).filePath(QString::fromLatin1(file));
            if (QFileInfo::exists(path))
                QFontDatabase::addApplicationFont(path);
        }
    }
#else
    Q_UNUSED(screenshotMode)
#endif

    // Put a family that really exists first: QML reads
    // `Qt.application.font.family` (a single name) for the classic style's
    // headings, and a name the font database cannot resolve would fall back to
    // a serif face instead of the body font.
    QStringList ordered;
    for (const QString &family : families) {
        if (QFontDatabase::hasFamily(family)) {
            ordered.append(family);
            break;
        }
    }
    for (const QString &family : families) {
        if (!ordered.contains(family))
            ordered.append(family);
    }

    QFont font;
    font.setFamilies(ordered);
    QApplication::setFont(font);
}

/// Probe whether Qt Graphs can actually be instantiated in this environment.
/// The dashboard falls back to a hand-drawn bar row when it cannot.
bool probeGraphs(QQmlEngine *engine)
{
    QQmlComponent component(engine);
    component.setData(QByteArrayLiteral(
                          "import QtQuick\nimport QtGraphs\nGraphsView { }\n"),
                      QUrl(QStringLiteral("qrc:/mr/graphs-probe.qml")));
    if (component.isError()) {
        qWarning("Qt Graphs unavailable, falling back to the plain bar chart: %s",
                 qPrintable(component.errorString()));
        return false;
    }
    return true;
}

/// Asks Windows to round the corners of a frameless window.
///
/// Windows 11 rounds the window itself, drop shadow and snap preview included; a rounded
/// Rectangle drawn inside a transparent surface would round the paint and nothing else.
/// Older Windows refuses the attribute and keeps square corners.
void roundWindowCorners(QQuickWindow *window)
{
#ifdef Q_OS_WIN
    if (!window)
        return;
    window->create();
    auto *const handle = std::bit_cast<HWND>(window->winId());
    if (!handle)
        return;
    // DWMWA_WINDOW_CORNER_PREFERENCE / DWMWCP_ROUND, by value so the build does not need a
    // Windows 11 SDK to compile.
    const DWORD preference = 2;
    DwmSetWindowAttribute(handle, 33, &preference, sizeof(preference));
#else
    Q_UNUSED(window);
#endif
}

/// The PCI vendor id of the adapter \a window renders on, kept current from the
/// render thread, which owns the QRhi: read when the scene graph comes up (again
/// after a device loss re-creates it) and cleared when it goes. 0 while there is
/// none, and always with the software renderer. QRhi is Qt's private RHI API, also used by
/// the startup adapter check before any Quick window exists.
std::shared_ptr<std::atomic<quint64>> trackGpuVendor(QQuickWindow *window)
{
    auto vendor = std::make_shared<std::atomic<quint64>>(0);
    const auto read = [window, vendor] {
        const QRhi *rhi = window->rhi();
        vendor->store(rhi ? rhi->driverInfo().vendorId : 0);
    };
    QObject::connect(window, &QQuickWindow::sceneGraphInitialized, window, read, Qt::DirectConnection);
    QObject::connect(window, &QQuickWindow::sceneGraphInvalidated, window,
                     [vendor] { vendor->store(0); }, Qt::DirectConnection);
    if (window->isSceneGraphInitialized()) // Not expected: it starts once the event loop runs.
        read();
    return vendor;
}

/// What 导出诊断报告 states about this Desktop (issue #69): how the main window
/// draws, whether animations run and whether the 统计浮窗 sits over the game.
/// Read when the report is exported; ExportController::describeDesktop turns it
/// into tokens.
mr::DesktopReportReading readDesktopReport(QQuickWindow *window, quint64 gpuVendorId,
                                           const mr::StatisticsOverlayController *overlay,
                                           bool reduceMotion)
{
    mr::DesktopReportReading reading;
    reading.animations = !reduceMotion;
    reading.gpuVendorId = gpuVendorId;
    // Valid on this thread at any time, before the scene graph is up included.
    if (window)
        reading.graphicsApi = window->rendererInterface()->graphicsApi();
    if (overlay) {
        reading.floatingWindowVisible = overlay->visible();
        reading.floatingWindowMini = overlay->form() == QLatin1String("mini");
        reading.floatingWindowLocked = overlay->locked();
    }
    return reading;
}

/// Keep the independent warning inside its screen's exact work area, including
/// taskbars on the top/left. Connections die with the QML-owned warning window.
void trackRecordingWarningWorkArea(QQuickWindow *mainWindow)
{
    auto *warning = mainWindow->findChild<QQuickWindow *>(QStringLiteral("recordingWarningWindow"));
    if (!warning)
        return;
    const auto update = [warning] {
        if (warning->screen())
            warning->setProperty("availableGeometry", warning->screen()->availableGeometry());
    };
    QObject::connect(warning, &QWindow::screenChanged, warning, update);
    const auto trackScreen = [warning, update](QScreen *screen) {
        QObject::connect(screen, &QScreen::availableGeometryChanged, warning, update);
    };
    const auto screens = QGuiApplication::screens();
    for (auto *screen : screens)
        trackScreen(screen);
    QObject::connect(qGuiApp, &QGuiApplication::screenAdded, warning, trackScreen);
    update();
}

bool sendKey(QQuickWindow *window, int key,
             Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QKeyEvent press(QEvent::KeyPress, key, modifiers);
    QKeyEvent release(QEvent::KeyRelease, key, modifiers);
    const bool accepted = QCoreApplication::sendEvent(window, &press);
    QCoreApplication::sendEvent(window, &release);
    QCoreApplication::processEvents();
    return accepted;
}

QQuickItem *findVisualItem(QQuickItem *root, const QString &objectName)
{
    if (!root)
        return nullptr;
    if (root->objectName() == objectName)
        return root;
    const auto children = root->childItems();
    for (QQuickItem *child : children) {
        if (QQuickItem *match = findVisualItem(child, objectName))
            return match;
    }
    return nullptr;
}

/// True when some *visible* item in the scene carries \a needle in its text.
/// The screenshot tests use it to assert what the page actually says, rather
/// than only that a frame could be grabbed at all: a fixture rendering "已保存"
/// on a FAILED session would otherwise pass.
bool sceneShowsText(QQuickItem *root, const QString &needle)
{
    if (!root)
        return false;
    if (root->isVisible()) {
        const QVariant text = root->property("text");
        if (text.isValid() && text.toString().contains(needle))
            return true;
    }
    return std::ranges::any_of(root->childItems(), [&needle](QQuickItem *child) {
        return sceneShowsText(child, needle);
    });
}

// Compiled-QML acceptance: exercises the real visibility handlers and button wiring.
// Notification delivery by Windows is deliberately outside this offscreen check.
bool verifyRecordingAlertFlow(QQuickWindow *window, mr::MockBackend *backend, mr::AppController *app)
{
    auto *alert = window->findChild<QObject *>(QStringLiteral("automaticRecordingAlert"));
    if (!alert) { qCritical("recording alert object missing"); return false; }
    const auto waitFor = [](const std::function<bool()> &condition) {
        QElapsedTimer timer; timer.start();
        while (!condition() && timer.elapsed() < 2500) {
            QEventLoop loop;
            QTimer::singleShot(20, &loop, &QEventLoop::quit);
            loop.exec();
        }
        return condition();
    };
    const auto isOpen = [alert] { return alert->property("visible").toBool(); };
    const auto observe = [&](const QString &fixture, const QString &state) {
        backend->setRecordingFixture(fixture);
        app->recording()->refresh();
        const bool settled = waitFor([&] {
            return app->recording()->state() == state
                && (state != QLatin1String("listening") || !app->recording()->warningActive());
        });
        if (!settled)
            qCritical("recording fixture %s: expected %s, got %s (warning active: %d)",
                      qPrintable(fixture), qPrintable(state), qPrintable(app->recording()->state()),
                      static_cast<int>(app->recording()->warningActive()));
        return settled;
    };
    if (!observe(QStringLiteral("waiting"), QStringLiteral("waiting")) || isOpen()) return false;
    window->hide();
    if (!observe(QStringLiteral("blocked"), QStringLiteral("blocked"))
        || window->isVisible() || isOpen() || !app->recording()->pendingAlert()) {
        qCritical("hidden blocker restored window or opened popup"); return false;
    }
    window->showNormal();
    // This probe models the player's explicit return to the main window.
    window->requestActivate();
    if (!waitFor(isOpen)) { qCritical("reopened window did not show deferred alert"); return false; }
    auto *ack = findVisualItem(window->contentItem(), QStringLiteral("automaticRecordingAcknowledge"));
    if (!ack) return false;
    ack->forceActiveFocus(Qt::TabFocusReason);
    sendKey(window, Qt::Key_Space);
    if (!waitFor([&] { return !isOpen() && !app->recording()->pendingAlert(); })) {
        qCritical("acknowledgement button did not close alert"); return false;
    }
    auto *banner = findVisualItem(window->contentItem(), QStringLiteral("automaticRecordingBanner"));
    if (!banner || !banner->isVisible()) { qCritical("acknowledgement removed persistent banner"); return false; }
    app->recording()->refresh();
    QEventLoop poll; QTimer::singleShot(250, &poll, &QEventLoop::quit); poll.exec();
    if (isOpen() || !app->recording()->blocked()) { qCritical("same fault repeated popup"); return false; }
    if (!observe(QStringLiteral("listening"), QStringLiteral("listening"))) return false;
    window->showMinimized();
    if (!observe(QStringLiteral("blocked"), QStringLiteral("blocked")) || isOpen()
        || window->visibility() != QWindow::Minimized) {
        qCritical("minimized blocker restored window or opened popup"); return false;
    }
    window->showNormal();
    window->requestActivate();
    if (!waitFor(isOpen)) return false;
    // Recovery while hidden must close even an existing modal and drop deferred state.
    window->hide();
    if (!observe(QStringLiteral("listening"), QStringLiteral("listening"))) return false;
    window->showNormal();
    window->requestActivate();
    if (!waitFor([&] { return !isOpen(); }) || app->recording()->pendingAlert()) return false;
    window->hide();
    if (!observe(QStringLiteral("blocked"), QStringLiteral("blocked")) || isOpen()) return false;
    if (!observe(QStringLiteral("listening"), QStringLiteral("listening"))) return false;
    window->showNormal();
    window->requestActivate();
    QCoreApplication::processEvents();
    if (isOpen() || app->recording()->pendingAlert()) { qCritical("recovered deferred fault showed stale popup"); return false; }
    for (int page = 0; page < 6; ++page) {
        app->navigate(page);
        QCoreApplication::processEvents();
        if (page == 5) {
            QEventLoop layout; QTimer::singleShot(80, &layout, &QEventLoop::quit); layout.exec();
            // 界面风格 lives in the 通用 tab's 外观 panel (docs/ui-design.md §4.5).
            auto *card = findVisualItem(window->contentItem(), QStringLiteral("appearanceSettingsCard"));
            auto *style = findVisualItem(window->contentItem(), QStringLiteral("uiStyleSettingControl"));
            if (!card || !style) { qCritical("settings appearance panel or style control missing"); return false; }
            const QPointF relative = style->mapToItem(card, QPointF(0, 0));
            if (relative.x() < 0 || relative.x() + style->width() > card->width() - 18) {
                qCritical("settings style control overflows its card: x=%g width=%g card=%g",
                          relative.x(), style->width(), card->width()); return false;
            }
        }
        for (const auto &forbidden : {QString::fromUtf8("开始捕获"), QString::fromUtf8("开始验证"),
                 QString::fromUtf8("停止捕获"), QString::fromUtf8("维护者工具"), QString::fromUtf8("对照核对")}) {
            if (sceneShowsText(window->contentItem(), forbidden)) {
                qCritical("normal page %d exposes maintenance text: %s", page, qPrintable(forbidden)); return false;
            }
        }
    }
    app->navigate(0);
    std::fputs("recording alert flow verified: hidden, minimized, deferred reopen, keyboard acknowledgement, persistent banner, no repeated popup, recovery, normal navigation controls\n", stdout);
    return true;
}

/// Exercise the actual Qt Quick focus chain and activation path used by the
/// validation marker controls. This runs only behind a mock screenshot flag.
bool verifyValidationMarkerKeyboard(QQuickWindow *window, const mr::MockBackend *backend)
{
    const QStringList codes{QStringLiteral("queued"), QStringLiteral("pop"),
                            QStringLiteral("entered"), QStringLiteral("victory"),
                            QStringLiteral("left")};
    QList<QQuickItem *> buttons;
    for (const QString &code : codes) {
        auto *button = findVisualItem(window->contentItem(),
                                      QStringLiteral("validationMarker_") + code);
        if (!button) {
            qCritical("cannot find marker focus item %s", qPrintable(code));
            return false;
        }
        buttons.append(button);
    }

    buttons.first()->forceActiveFocus(Qt::TabFocusReason);
    QCoreApplication::processEvents();
    if (window->activeFocusItem() != buttons.first()) {
        qCritical("queued marker did not accept keyboard focus");
        return false;
    }
    for (qsizetype index = 1; index < buttons.size(); ++index) {
        sendKey(window, Qt::Key_Tab);
        if (window->activeFocusItem() != buttons.at(index)) {
            qCritical("Tab focus mismatch: expected marker %s",
                      qPrintable(codes.at(index)));
            return false;
        }
    }

    sendKey(window, Qt::Key_Backtab, Qt::ShiftModifier);
    if (window->activeFocusItem() != buttons.at(3)) {
        qCritical("Shift+Tab focus mismatch: expected marker victory");
        return false;
    }
    sendKey(window, Qt::Key_Tab);
    if (window->activeFocusItem() != buttons.last()) {
        qCritical("Tab focus mismatch after Shift+Tab: expected marker left");
        return false;
    }

    sendKey(window, Qt::Key_Space);
    QCoreApplication::processEvents();
    if (!backend || backend->lastValidationMarker() != QLatin1String("left")) {
        qCritical("Space marker payload mismatch: expected left, got %s",
                  backend ? qPrintable(backend->lastValidationMarker()) : "<no mock>");
        return false;
    }
    if (window->activeFocusItem() != buttons.last()) {
        qCritical("Space activation moved focus away from marker left");
        return false;
    }
    if (!buttons.last()->property("keyboardFocusVisible").toBool()) {
        qCritical("focused marker left has no visible keyboard focus indicator");
        return false;
    }

    window->update();
    QCoreApplication::processEvents();
    std::fputs("verified validation marker keyboard focus: "
               "queued -> pop -> entered -> victory -> left; "
               "Shift+Tab -> victory; Tab/Space -> left\n",
               stdout);
    return true;
}

} // namespace

int main(int argc, char *argv[])
{
    const auto *const actionsTokenKey = mr::CollectorProcess::CommunityActionsTokenVariable;
    const QString communityActionsToken = qEnvironmentVariable(actionsTokenKey);
    // Keep the credential out of the environment inherited by browsers or other children.
    qunsetenv(actionsTokenKey);
    qInstallMessageHandler(stderrMessageHandler);

    // Online speech only plays WAV files, which the Windows Media Foundation
    // backend does without FFmpeg; the package ships that backend alone
    // (scripts/package.ps1). An explicit setting still wins.
    if (qEnvironmentVariableIsEmpty("QT_MEDIA_BACKEND"))
        qputenv("QT_MEDIA_BACKEND", "windows");

    const bool screenshotMode = hasRawArgument(argc, argv, "--screenshot");
    // A screenshot run whose page logged a QML/JS runtime warning fails, whoever runs
    // it (review OJ-7, DT4-X5). Declared before the application so it outlives
    // everything that can still log, and detached before it goes away.
    mr::QmlWarningCounter qmlWarnings;
    const auto detachQmlWarnings = qScopeGuard([] { g_qmlWarnings = nullptr; });
    if (screenshotMode)
        g_qmlWarnings = &qmlWarnings;
    if (hasRawArgument(argc, argv, "--motion-probe")) {
        // The probe steps the animation clock itself; the basic render loop is
        // the one that leaves the clock alone (the threaded loop installs its own).
        if (qEnvironmentVariableIsEmpty("QSG_RENDER_LOOP"))
            qputenv("QSG_RENDER_LOOP", "basic");
        // Offscreen windows default to the software renderer, which draws no
        // shader effects - the theme reveal's mask among them. The probe renders
        // through the GPU like an interactive window does.
        if (qEnvironmentVariableIsEmpty("QT_QUICK_BACKEND"))
            qputenv("QT_QUICK_BACKEND", "rhi");
    }

    // A screenshot run must not pop a window on the user's desktop.
    if (screenshotMode && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");

    // Screenshot fixtures must never read or write the interactive user's
    // desktop.ini; test mode resolves GenericConfigLocation below
    // AppData/Local/qttest.
    if (screenshotMode)
        QStandardPaths::setTestModeEnabled(true);

    // Custom styling only works on a style that does not impose its own look.
    qputenv("QT_QUICK_CONTROLS_STYLE", "Basic");

    // Persisted UI scale has to reach Qt before the application exists.
    const int scale = mr::readPersistedUiScale();
    if (scale != 100 && qEnvironmentVariableIsEmpty("QT_SCALE_FACTOR"))
        qputenv("QT_SCALE_FACTOR", QByteArray::number(scale / 100.0));

    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);

    // QApplication (not QGuiApplication) because the notification-area icon is
    // QSystemTrayIcon, which lives in Qt Widgets.
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("MentorRecorder.Desktop"));
    QApplication::setOrganizationName(QStringLiteral("MentorRecorder"));
    QApplication::setApplicationVersion(QStringLiteral(MR_APP_VERSION));
    QApplication::setQuitOnLastWindowClosed(false);
    QQuickStyle::setStyle(QStringLiteral("Basic"));

    installApplicationFont(screenshotMode);

    // Windows 11 installs Noto Sans SC as one variable font (NotoSansSC-VF.ttf).
    // Qt Quick's default distance-field glyph cache mixes that font's weight
    // instances once a window uses more than one: bold headings come out thin and
    // glyphs such as 录 / 虚 lose strokes. Native rendering draws each weight
    // correctly and stays crisp at the small CJK sizes the UI uses.
    QQuickWindow::setTextRenderType(QQuickWindow::NativeTextRendering);

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("FF14 mentor roulette recorder - desktop shell"));
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption backendOption(
        QStringLiteral("backend"),
        QStringLiteral("Backend to use: mock or ipc. Default: ipc for interactive runs, mock for --screenshot."),
        QStringLiteral("mock|ipc"));
    QCommandLineOption screenshotOption(
        QStringLiteral("screenshot"),
        QStringLiteral("Render one frame offscreen into <file> and exit."),
        QStringLiteral("file"));
    QCommandLineOption pageOption(
        QStringLiteral("page"), QStringLiteral("Page 1-8 to show (screenshot mode)."),
        QStringLiteral("n"), QStringLiteral("1"));
    QCommandLineOption themeOption(
        QStringLiteral("theme"), QStringLiteral("dark, light or system."),
        QStringLiteral("mode"), QStringLiteral("dark"));
    QCommandLineOption npcapOption(
        QStringLiteral("mock-npcap-missing"),
        QStringLiteral("Pretend the Npcap driver is not installed."));
    QCommandLineOption profilesOption(
        QStringLiteral("mock-profiles"),
        QStringLiteral("角色档案 fixture: CN holds two named characters with different progress "
                       "(the second one current) and a few runs assigned to no character."));
    QCommandLineOption pendingIdentityOption(
        QStringLiteral("mock-pending-identity"),
        QStringLiteral("自动识别角色 fixture: one CN character told apart in the game traffic and "
                       "bound to no profile, waiting for the player's answer, with two runs; it is the "
                       "character logged in, so answering for it switches to its profile."));
    QCommandLineOption adapterUndeterminedOption(
        QStringLiteral("mock-adapter-undetermined"),
        QStringLiteral("Pretend the Collector refused to start capture because no card visibly "
                       "carries the game: the capture page shows its sentence and the card picker."));
    QCommandLineOption candidatesOption(
        QStringLiteral("mock-candidates"),
        QStringLiteral("Use deterministic candidate review fixtures; research payload remains disabled."));
    QCommandLineOption calibrationOption(
        QStringLiteral("mock-calibration"),
        QStringLiteral("Synthetic 本机校准 state: observing, ready, blocked, done or idle "
                       "(idle = calibrated in an earlier run, local profile recording, no "
                       "calibration card). Player-facing; it never opens maintainer tools."),
        QStringLiteral("state"));
    QCommandLineOption sharedOption(
        QStringLiteral("mock-shared"),
        QStringLiteral("Synthetic 共享校准 state: fetching, verifying, consent, verified, "
                       "verified-auditing, verified-proven, imported-published, imported-unpublished, "
                       "rejected, unavailable, user-rejected, none-for-build or share. Arms a matching "
                       "--mock-calibration state when none is given; nothing is downloaded."),
        QStringLiteral("state"));
    QCommandLineOption updateOption(
        QStringLiteral("mock-update-available"),
        QStringLiteral("Pretend the Collector's update check found a newer release. "
                       "The version and the page it names are synthetic; nothing is fetched."));
    QCommandLineOption updateDownloadOption(
        QStringLiteral("mock-update-download"),
        QStringLiteral("Synthetic in-app update download: downloading, verifying, ready or "
                       "failed. Implies --mock-update-available. Nothing is fetched, and a "
                       "mock run never starts an installer."),
        QStringLiteral("state"));
    QCommandLineOption liveOption(
        QStringLiteral("mock-live"),
        QStringLiteral("Live run state: none, matched or entered."),
        QStringLiteral("state"), QStringLiteral("entered"));
    QCommandLineOption alertFlowOption(QStringLiteral("mock-recording-alert-flow"),
        QStringLiteral("Verify hidden/minimized/deferred recording alerts and normal controls in compiled QML."));
    QCommandLineOption recordingOption(QStringLiteral("mock-recording-state"),
        QStringLiteral("Synthetic automatic recording UI state: waiting, waiting-verified, "
                       "waiting-calibrating, checking, listening or blocked. The three waiting "
                       "states are the game closed: with no remembered install directory "
                       "(waiting), and with the installed version read off disk and a profile "
                       "for it that is usable (waiting-verified) or not yet (waiting-calibrating)."),
        QStringLiteral("state"));
    QCommandLineOption maintainerOption(QStringLiteral("maintainer-tools"),
        QStringLiteral("Enable manual capture, validation and candidate maintenance tools."));
    QCommandLineOption validationOption(
        QStringLiteral("mock-validation-state"),
        QStringLiteral("Validation screenshot state: waiting, recording, stopping, completed, "
                       "cancelling / cancelled (the wait is being / was given up) or failed."),
        QStringLiteral("state"));
    QCommandLineOption formalRunningOption(
        QStringLiteral("mock-formal-running"),
        QStringLiteral("Keep a formal capture RUNNING while validation evidence is historical."));
    QCommandLineOption openEvidenceOption(
        QStringLiteral("mock-open-evidence"),
        QStringLiteral("Open 新区服采证 under the capture page: steps (its current step), "
                       "report (the finished round's 回传说明) or identity (角色识别采证)."),
        QStringLiteral("view"), QString());
    QCommandLineOption openCommunityOption(
        QStringLiteral("mock-open-community"),
        QStringLiteral("Open 副本提醒与导随宏 from the dashboard: local, public (allowed and refreshed), "
                       "offline (the public tab before it is allowed), new (the editor), reminder (the reminder form "
                       "naming statuses, with its preview), submit or review."),
        QStringLiteral("view"), QString());
    QCommandLineOption validationKeyboardOption(
        QStringLiteral("mock-validation-keyboard"),
        QStringLiteral("Verify marker Tab/Shift+Tab/Space behavior before a mock screenshot."));
    QCommandLineOption firstRunOption(
        QStringLiteral("mock-first-run"),
        QStringLiteral("Show the first-run baseline dialog."));
    QCommandLineOption openDetailOption(
        QStringLiteral("mock-open-detail"),
        QStringLiteral("Open the history detail panel on the first row."));
    QCommandLineOption openEditOption(
        QStringLiteral("mock-open-edit"),
        QStringLiteral("Open the manual-correction dialog on the first row."));
    QCommandLineOption delayOption(
        QStringLiteral("screenshot-delay"),
        QStringLiteral("Milliseconds to settle before grabbing (screenshot mode)."),
        QStringLiteral("ms"), QStringLiteral("900"));
    QCommandLineOption openDetailOption2(
        QStringLiteral("open-detail"),
        QStringLiteral("Open the history detail panel on the first row. Works with either "
                       "backend; --mock-open-detail is the mock-only spelling."));
    QCommandLineOption openEditOption2(
        QStringLiteral("open-edit"),
        QStringLiteral("Open the manual-correction dialog on the first row. Works with "
                       "either backend."));
    QCommandLineOption detailTabOption(
        QStringLiteral("mock-detail-tab"),
        QStringLiteral("Detail panel tab to open on the first row: info, events, revs or refl. "
                       "Works with either backend."),
        QStringLiteral("tab"), QString());
    QCommandLineOption openReflectionOption(
        QStringLiteral("mock-open-reflection"),
        QStringLiteral("Open the reflection (导随笔记) dialog on the first history row."));
    QCommandLineOption uiStyleOption(
        QStringLiteral("mock-ui-style"),
        QStringLiteral("Pin the UI style for this run without touching desktop.ini: classic, "
                       "eorzea or harendotes. Works with either backend."),
        QStringLiteral("style"), QString());
    QCommandLineOption uiLanguageOption(
        QStringLiteral("ui-language"),
        QStringLiteral("Show the interface in this language for this run without touching "
                       "desktop.ini: zh-CN, zh-TW, en or ja. Works with either backend."),
        QStringLiteral("code"), QString());
    QCommandLineOption openShareOption(
        QStringLiteral("mock-open-share"),
        QStringLiteral("Open the reflection share-image preview on the first reflection."));
    QCommandLineOption openImportOption(
        QStringLiteral("mock-open-import"),
        QStringLiteral("Open the personal record import dialog."));
    QCommandLineOption settingsTabOption(
        QStringLiteral("settings-tab"),
        QStringLiteral("Settings page tab to open: general, tts, goal, data or about. "
                       "Works with either backend."),
        QStringLiteral("tab"), QString());
    QCommandLineOption sizeOption(
        QStringLiteral("screenshot-size"),
        QStringLiteral("Window size as WxH for the screenshot run. Default 1280x800."),
        QStringLiteral("WxH"), QStringLiteral("1280x800"));
    QCommandLineOption disclosureOption(
        QStringLiteral("show-disclosure"),
        QStringLiteral("Open the explanation window (what the software does and does not do) "
                       "at start-up, as 设置 · 关于 opens it. Works with either backend."));
    QCommandLineOption releaseNotesOption(
        QStringLiteral("show-release-notes"),
        QStringLiteral("Preview bundled release notes in an isolated mock or screenshot run."));
    QCommandLineOption verifyTextOption(
        QStringLiteral("verify-text"),
        QStringLiteral("Before grabbing, assert that some visible item shows <text>. "
                       "Repeatable. Exits 8 when one is missing."),
        QStringLiteral("text"));
    QCommandLineOption midstreamOption(
        QStringLiteral("mock-midstream"),
        QStringLiteral("Simulate a capture started after the client logged in: "
                       "midstream_suspected, zero decoded messages, rising decode errors."));
    QCommandLineOption speechOption(
        QStringLiteral("mock-speech"),
        QStringLiteral("Synthetic online speech state: azure, openai, unconfigured or fail. "
                       "Selects the matching online voice for this run only; nothing is sent."),
        QStringLiteral("state"));
    QCommandLineOption speechConfirmOption(
        QStringLiteral("mock-open-speech-confirm"),
        QStringLiteral("Open the settings page's online-speech confirmation for this run."));
    QCommandLineOption speechPreviewOption(
        QStringLiteral("mock-speech-preview"),
        QStringLiteral("Play the settings-page preview sentence shortly after start (online route when an online "
                       "voice is selected)."));
    QCommandLineOption speechSelfTestOption(
        QStringLiteral("speech-selftest"),
        QStringLiteral("Play <wav> through the online-speech player and exit (0 = played)."),
        QStringLiteral("wav"));
    speechSelfTestOption.setFlags(QCommandLineOption::HiddenFromHelp);
    QCommandLineOption motionProbeOption(
        QStringLiteral("motion-probe"),
        // The scenario list comes from the one the option is checked against, so the
        // help text cannot fall behind it.
        QStringLiteral("With --screenshot: keep the animations on, trigger <scenario> (%1) and write "
                       "frames at 0-600 ms beside the screenshot.")
            .arg(mr::motion::probeScenarios().join(QStringLiteral(", "))),
        QStringLiteral("scenario"));
    motionProbeOption.setFlags(QCommandLineOption::HiddenFromHelp);
    QCommandLineOption autostartOption(
        QStringLiteral("autostart"),
        QStringLiteral("Start in the system tray without opening the main window, and leave an "
                       "already running instance alone. Without a system tray the window opens "
                       "as usual. The Windows Run value that 开机启动 writes passes the same "
                       "request as the bare word \"autostart\", which older versions ignore."));
    QCommandLineOption exportTargetOption(
        QStringLiteral("export-target"),
        QStringLiteral("Write exports and diagnostics reports into <dir> instead of "
                       "opening a file chooser. For tests and unattended runs."),
        QStringLiteral("dir"));

    parser.addOption(backendOption);
    parser.addOption(screenshotOption);
    parser.addOption(pageOption);
    parser.addOption(themeOption);
    parser.addOption(npcapOption);
    parser.addOption(adapterUndeterminedOption);
    parser.addOption(candidatesOption);
    parser.addOption(profilesOption);
    parser.addOption(pendingIdentityOption);
    parser.addOption(calibrationOption);
    parser.addOption(sharedOption);
    parser.addOption(updateOption);
    parser.addOption(updateDownloadOption);
    parser.addOption(liveOption);
    parser.addOption(validationOption);
    parser.addOption(maintainerOption);
    parser.addOption(recordingOption);
    parser.addOption(alertFlowOption);
    parser.addOption(formalRunningOption);
    parser.addOption(validationKeyboardOption);
    parser.addOption(openEvidenceOption);
    parser.addOption(openCommunityOption);
    parser.addOption(firstRunOption);
    parser.addOption(openDetailOption);
    parser.addOption(openEditOption);
    parser.addOption(delayOption);
    parser.addOption(openDetailOption2);
    parser.addOption(openEditOption2);
    parser.addOption(detailTabOption);
    parser.addOption(openReflectionOption);
    parser.addOption(openShareOption);
    parser.addOption(openImportOption);
    parser.addOption(uiStyleOption);
    parser.addOption(uiLanguageOption);
    parser.addOption(settingsTabOption);
    parser.addOption(sizeOption);
    parser.addOption(disclosureOption);
    parser.addOption(releaseNotesOption);
    parser.addOption(verifyTextOption);
    parser.addOption(midstreamOption);
    parser.addOption(exportTargetOption);
    parser.addOption(autostartOption);
    parser.addOption(speechOption);
    parser.addOption(speechConfirmOption);
    parser.addOption(speechPreviewOption);
    parser.addOption(speechSelfTestOption);
    parser.addOption(motionProbeOption);
    // -- record wizard screenshots --
    QCommandLineOption openCreateOption(
        QStringLiteral("mock-open-create"),
        QStringLiteral("Open the 新增遗漏记录 wizard. Works with either backend."));
    QCommandLineOption wizardStepOption(
        QStringLiteral("mock-wizard-step"),
        QStringLiteral("Record wizard step (1, 2 or 3) to show with --mock-open-create or "
                       "--mock-open-edit."),
        QStringLiteral("step"), QStringLiteral("1"));
    parser.addOption(openCreateOption);
    parser.addOption(wizardStepOption);
    parser.process(app);
    const int wizardStep = parser.value(wizardStepOption).toInt();
    if (wizardStep < 1 || wizardStep > 3) {
        std::fputs("invalid --mock-wizard-step value (expected 1, 2 or 3)\n", stderr);
        return 2;
    }

    const bool motionProbe = parser.isSet(motionProbeOption);
    if (motionProbe && (!screenshotMode
                        || !mr::motion::isProbeScenario(parser.value(motionProbeOption)))) {
        std::fprintf(stderr, "--motion-probe needs --screenshot and one of: %s\n",
                     qPrintable(mr::motion::probeScenarios().join(QStringLiteral(", "))));
        return 2;
    }
    if (motionProbe)
        mr::motion::installProbeClock();

    // The same player an online sentence goes through, without a window, a
    // backend or a settings file: proves the deployed multimedia plugin works.
    if (parser.isSet(speechSelfTestOption))
        return mr::runSpeechSelfTest(parser.value(speechSelfTestOption));

    const QString selectedBackend = [&] {
        if (parser.isSet(backendOption))
            return parser.value(backendOption);
        return screenshotMode ? QStringLiteral("mock") : QStringLiteral("ipc");
    }();

    if (selectedBackend != QLatin1String("ipc")
        && selectedBackend != QLatin1String("mock")) {
        std::fprintf(stderr,
                     "invalid --backend value: %s (expected mock or ipc)\n",
                     qPrintable(selectedBackend));
        return 2;
    }

    // A run on the mock backend keeps away from the player's desktop.ini and
    // backup date as a screenshot does, window or not: its fake backup would
    // stamp today's date and skip the real one, and --mock-speech would rewrite
    // the chosen voice (review OH-7).
    if (mr::AppSettings::isHarnessRun(screenshotMode, selectedBackend))
        QStandardPaths::setTestModeEnabled(true);

    // Snapshot before any controller can create desktop.ini: an older settings file
    // without ui/language already means Simplified Chinese and must survive upgrades.
    // Setup writes only the machine-local default; each user persists their own choice.
    const QString installerDefaultsPath = !mr::build::isDevelopmentBuild()
            && !mr::AppSettings::isHarnessRun(screenshotMode, selectedBackend)
            && !QFileInfo::exists(mr::AppSettings::filePath())
        ? QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("installer-language.ini"))
        : QString();

    // 设置先于控制器和 QML 引擎创建，确保它们销毁时设置对象仍然存活。
    mr::AppSettings settings;
    mr::ReleaseNotesController releaseNotes(&settings);
    // 显示时区 before any controller formats a time.
    mr::DisplayTimeZone::set(settings.displayTimeZone());

    // 界面语言先于控制器生效：它们在构造时就会拼出界面文字。
    const QString uiLanguage = parser.value(uiLanguageOption);
    if (!uiLanguage.isEmpty() && !mr::LanguageManager::isSupported(uiLanguage)) {
        std::fprintf(stderr, "invalid --ui-language value: %s (expected %s)\n",
                     qPrintable(uiLanguage),
                     qPrintable(mr::LanguageManager::supportedCodes().join(QStringLiteral(", "))));
        return 2;
    }
    mr::LanguageManager language(&settings);
    language.initialize(uiLanguage, installerDefaultsPath);

    const QString mockLiveMode = parser.value(liveOption);
    if (selectedBackend == QLatin1String("mock")
        && mockLiveMode != QLatin1String("none")
        && mockLiveMode != QLatin1String("matched")
        && mockLiveMode != QLatin1String("entered")) {
        std::fprintf(stderr,
                     "invalid --mock-live value: %s (expected none, matched or entered)\n",
                     qPrintable(mockLiveMode));
        return 2;
    }
    const QString mockValidationState = parser.value(validationOption).toUpper();
    if (selectedBackend == QLatin1String("mock") && parser.isSet(validationOption)
        && !QStringList{QStringLiteral("WAITING"), QStringLiteral("RECORDING"),
                        QStringLiteral("STOPPING"), QStringLiteral("COMPLETED"),
                        QStringLiteral("CANCELLING"), QStringLiteral("CANCELLED"),
                        QStringLiteral("FAILED")}.contains(mockValidationState)) {
        std::fprintf(stderr,
                     "invalid --mock-validation-state value: %s (expected waiting, recording, stopping, completed, cancelling, cancelled or failed)\n",
                     qPrintable(parser.value(validationOption)));
        return 2;
    }
    if (selectedBackend != QLatin1String("mock")
        && (parser.isSet(npcapOption)
            || parser.isSet(adapterUndeterminedOption)
            || parser.isSet(candidatesOption)
            || parser.isSet(profilesOption)
            || parser.isSet(pendingIdentityOption)
            || parser.isSet(calibrationOption)
            || parser.isSet(sharedOption)
            || parser.isSet(updateOption)
            || parser.isSet(updateDownloadOption)
            || parser.isSet(recordingOption)
            || parser.isSet(alertFlowOption)
            || parser.isSet(liveOption)
            || parser.isSet(validationOption)
            || parser.isSet(formalRunningOption)
            || parser.isSet(validationKeyboardOption)
            || parser.isSet(openEvidenceOption)
            || parser.isSet(openCommunityOption)
            || parser.isSet(firstRunOption)
            || parser.isSet(openDetailOption)
            || parser.isSet(openEditOption)
            || parser.isSet(midstreamOption)
            || parser.isSet(openReflectionOption)
            || parser.isSet(openShareOption)
            || parser.isSet(openImportOption)
            || parser.isSet(speechOption)
            || parser.isSet(speechConfirmOption)
            || parser.isSet(speechPreviewOption))) {
        std::fputs("--mock-* options require --backend mock or implicit mock via --screenshot\n",
                   stderr);
        return 2;
    }
    if (parser.isSet(validationKeyboardOption)
        && (!screenshotMode || mockValidationState != QLatin1String("RECORDING"))) {
        std::fputs("--mock-validation-keyboard requires a screenshot with "
                   "--mock-validation-state recording\n",
                   stderr);
        return 2;
    }

    if (parser.isSet(recordingOption) && !QStringList{QStringLiteral("waiting"),
            QStringLiteral("waiting-verified"), QStringLiteral("waiting-calibrating"),
            QStringLiteral("checking"), QStringLiteral("multiple"), QStringLiteral("multiple-exited"),
            QStringLiteral("listening"), QStringLiteral("blocked")}.contains(parser.value(recordingOption))) {
        std::fputs("invalid --mock-recording-state value\n", stderr);
        return 2;
    }
    if (parser.isSet(calibrationOption) && !QStringList{QStringLiteral("observing"),
            QStringLiteral("ready"), QStringLiteral("blocked"), QStringLiteral("done"),
            QStringLiteral("idle")}.contains(parser.value(calibrationOption))) {
        std::fputs("invalid --mock-calibration value\n", stderr);
        return 2;
    }
    if (parser.isSet(sharedOption) && !QStringList{QStringLiteral("fetching"),
            QStringLiteral("verifying"), QStringLiteral("consent"), QStringLiteral("verified"),
            QStringLiteral("verified-auditing"), QStringLiteral("verified-proven"),
            QStringLiteral("imported-published"),
            QStringLiteral("imported-unpublished"),
            QStringLiteral("rejected"), QStringLiteral("unavailable"), QStringLiteral("user-rejected"),
            QStringLiteral("none-for-build"), QStringLiteral("share")}.contains(parser.value(sharedOption))) {
        std::fputs("invalid --mock-shared value\n", stderr);
        return 2;
    }
    if (parser.isSet(updateDownloadOption)
        && !mr::MockBackend::isUpdateDownloadFixture(parser.value(updateDownloadOption))) {
        std::fputs("invalid --mock-update-download value (expected downloading, verifying, "
                   "ready or failed)\n",
                   stderr);
        return 2;
    }
    const QString mockSpeech = parser.value(speechOption);
    if (parser.isSet(speechOption) && !mr::MockBackend::isSpeechFixture(mockSpeech)) {
        std::fprintf(stderr,
                     "invalid --mock-speech value: %s (expected azure, openai, unconfigured or fail)\n",
                     qPrintable(mockSpeech));
        return 2;
    }
    if (parser.isSet(alertFlowOption) && (!screenshotMode || parser.isSet(maintainerOption)
            || parser.isSet(validationOption) || parser.isSet(candidatesOption))) {
        std::fputs("--mock-recording-alert-flow requires a normal mock screenshot\n", stderr);
        return 2;
    }
    // Only drives navigation, so either backend accepts it; checked before a
    // backend or a Collector exists.
    const QString settingsTab = parser.value(settingsTabOption);
    if (!settingsTab.isEmpty()
        && !QStringList{QStringLiteral("general"), QStringLiteral("tts"), QStringLiteral("goal"),
                        QStringLiteral("data"), QStringLiteral("about")}.contains(settingsTab)) {
        std::fprintf(stderr, "invalid --settings-tab value: %s (expected general, tts, goal, data or about)\n",
                     qPrintable(settingsTab));
        return 2;
    }
    // One Desktop per user (review OH-1). Checked before a backend, a Collector
    // supervisor, a speech engine or a tray icon exists, so a second launch -
    // the shortcut double-clicked while the first window sits in the tray -
    // brings that window forward and leaves. Screenshot and mock runs are not
    // the player's program and may run beside it.
    // The Run value passes the positional marker; the option form is still read.
    const bool autostartLaunch = mr::AppSettings::isAutostartLaunch(
        parser.positionalArguments(), parser.isSet(autostartOption));
    std::unique_ptr<mr::SingleInstanceGuard> instanceGuard;
    if (!screenshotMode && selectedBackend == QLatin1String("ipc")) {
        instanceGuard =
            std::make_unique<mr::SingleInstanceGuard>(mr::SingleInstanceGuard::defaultKey());
        if (!instanceGuard->isPrimary()) {
            // A login start finding the player's own instance must not pull
            // that window to the front; the shortcut still does.
            if (!autostartLaunch)
                instanceGuard->signalPrimary();
            return 0;
        }
    }

    // Set Qt's adapter preference before constructing any Quick windows.
    if (!mr::AppSettings::isHarnessRun(screenshotMode, selectedBackend)
        && settings.preferIntegratedGraphics())
        mr::preferIntegratedGraphicsForReplay();

    mr::IBackend *backend = nullptr;
    mr::MockBackend *mockBackend = nullptr;
    if (selectedBackend == QLatin1String("ipc")) {
        backend = new mr::IpcBackend(&app);
    } else {
        auto *mock = new mr::MockBackend(&app);
        mockBackend = mock;
        mock->setNpcapMissing(parser.isSet(npcapOption));
        mock->setAdapterUndetermined(parser.isSet(adapterUndeterminedOption));
        if (mockLiveMode == QLatin1String("none")) {
            mock->setLiveMode(mr::MockBackend::LiveMode::None);
        } else if (mockLiveMode == QLatin1String("matched")) {
            mock->setLiveMode(mr::MockBackend::LiveMode::Matched);
        } else {
            mock->setLiveMode(mr::MockBackend::LiveMode::Entered);
        }
        if (parser.isSet(validationOption))
            mock->setValidationFixture(mockValidationState);
        if (parser.value(openCommunityOption) == QLatin1String("public")
            || parser.value(openCommunityOption) == QLatin1String("review"))
            mock->setCommunityLibraryFetched(true);
        // A guided identity round: finished ones show their verdict.
        if (parser.value(openEvidenceOption) == QLatin1String("identity"))
            mock->setValidationIdentityFixture(
                mockValidationState.compare(QLatin1String("completed"), Qt::CaseInsensitive) == 0);
        if (parser.isSet(formalRunningOption))
            mock->setFormalCaptureRunning(true);
        if (parser.isSet(midstreamOption))
            mock->setMidstreamSuspected(true);
        if (parser.isSet(candidatesOption))
            mock->setCandidateFixture();
        if (parser.isSet(profilesOption))
            mock->setCharacterProfilesFixture();
        // After the profiles fixture, so it claims the runs that fixture left to nobody first.
        // It is the character logged in, so answering for it switches to its profile.
        if (parser.isSet(pendingIdentityOption))
            mock->setLoggedInCharacterIdentity(
                mock->addCharacterIdentity(QStringLiteral("CN"), QStringLiteral("PENDING"), 2));
        if (parser.isSet(calibrationOption))
            mock->setCalibrationFixture(parser.value(calibrationOption));
        if (parser.isSet(sharedOption))
            mock->setSharedCalibrationFixture(parser.value(sharedOption));
        if (parser.isSet(updateOption))
            mock->setUpdateAvailable(true);
        if (parser.isSet(updateDownloadOption))
            mock->setUpdateDownloadFixture(parser.value(updateDownloadOption));
        if (parser.isSet(speechOption))
            mock->setSpeechFixture(mockSpeech);
        if (parser.isSet(recordingOption)) mock->setRecordingFixture(parser.value(recordingOption));
        if (parser.isSet(alertFlowOption)) mock->setRecordingFixture(QStringLiteral("waiting"));
        backend = mock;
    }

    // A speech fixture selects its online voice for this run only: the choice
    // and the confirmation are put back however the process ends normally.
    const bool pinSpeech = mockBackend
                           && (parser.isSet(speechOption) || parser.isSet(speechConfirmOption));
    const QString savedVoice = settings.ttsVoice();
    const bool savedOnlineConfirmed = settings.ttsOnlineConfirmed();
    const auto restoreSpeech = qScopeGuard([&settings, pinSpeech, savedVoice, savedOnlineConfirmed] {
        if (!pinSpeech)
            return;
        settings.setTtsVoice(savedVoice);
        settings.setTtsOnlineConfirmed(savedOnlineConfirmed);
    });
    QString forceSpeechConfirm;
    if (pinSpeech && parser.isSet(speechConfirmOption)) {
        // The question is asked while a local voice is in use.
        settings.setTtsVoice(QString());
        settings.setTtsOnlineConfirmed(false);
        forceSpeechConfirm = mr::MockBackend::speechFixtureVoiceId(
            parser.isSet(speechOption) ? mockSpeech : QStringLiteral("azure"));
    } else if (pinSpeech) {
        settings.setTtsVoice(mr::MockBackend::speechFixtureVoiceId(mockSpeech));
        settings.setTtsOnlineConfirmed(true);
    }

    // Only the production IPC composition has authority over a local process.
    // Declaration order destroys the controller before its borrowed supervisor.
    std::unique_ptr<mr::CollectorProcess> collector;
    if (selectedBackend == QLatin1String("ipc")) {
        collector = std::make_unique<mr::CollectorProcess>();
        if (parser.isSet(maintainerOption) && !screenshotMode)
            collector->setCommunityActionsToken(communityActionsToken);
        // Which flavour this is and where its Collector keeps its files, for a
        // developer reading the log (BuildFlavour.h). The stamp is also what
        // scripts/package.ps1 looks for in the binary.
        qInfo().noquote() << QStringLiteral("%1; collector data root %2; pipe %3")
                                 .arg(QString::fromLatin1(mr::build::flavourStamp()),
                                      QDir::toNativeSeparators(
                                          mr::CollectorProcess::collectorDataDirectory()),
                                      mr::ipc::currentUserPipeName());
    }
    // A screenshot run against the real backend only reads the Collector the
    // player's own Desktop uses. The 显示时区 is Collector process state, and the
    // run's test-mode settings must not replace the player's choice there (audit
    // 2026-12-02, I1-2); nor may its recording poll stop a 新区服采证 or validation
    // round running there or switch follow-the-game back on (audit 2026-12-06,
    // I1-2). Before the controller: the pipe may already be connected when it is
    // built, and the recording poll starts at once.
    const bool readOnlyCollector = screenshotMode && !mockBackend;
    if (readOnlyCollector) {
        mr::DisplayTimeZoneSync::disableSendingInThisProcess();
        mr::AutomaticRecordingController::observeOnlyInThisProcess();
    }
    mr::AppController controller(backend, &settings, nullptr, collector.get());
    mr::EvidenceSubmissionController evidence(backend);
    QObject::connect(&controller, &mr::AppController::statusChanged, &evidence,
                     [&controller, &evidence] { evidence.refreshFromCaptureStatus(controller.captureStatus()); });
    QObject::connect(&controller, &mr::AppController::validationChanged, &evidence,
                     [&controller, &evidence] { evidence.refreshFromValidationStatus(controller.validationStatus()); });
    QObject::connect(&evidence, &mr::EvidenceSubmissionController::notice,
                     &controller, &mr::AppController::showToast);
    mr::ReflectionLibraryController reflections(backend);
    mr::ReflectionShareController reflectionShare;
    auto *importRecords = new mr::ImportRecordsController(&app);
    importRecords->setBackend(backend);
    QObject::connect(importRecords, &mr::ImportRecordsController::imported, &controller,
                     [&controller] { controller.refreshAll(); });
    // The import dialog asks whether a batch is already inside the baseline; it needs the stored
    // one, and until it has been read on this connection a contributing batch waits (audit L2-9).
    importRecords->setAchievements(controller.achievements());
    importRecords->setBaselineCount(controller.baselineCount());
    importRecords->setBaselineLoaded(controller.achievementSettingsLoaded());
    QObject::connect(&controller, &mr::AppController::dashboardChanged, importRecords,
                     [&controller, importRecords] { importRecords->setAchievements(controller.achievements()); importRecords->setBaselineCount(controller.baselineCount()); });
    QObject::connect(&controller, &mr::AppController::achievementSettingsLoadedChanged, importRecords,
                     [&controller, importRecords] { importRecords->setBaselineLoaded(controller.achievementSettingsLoaded()); });
    QObject::connect(&controller, &mr::AppController::currentPageChanged,
                     &reflections, [&controller, &reflections] {
        reflections.setActive(controller.currentPage() == 7);
    });
    QObject::connect(&controller, &mr::AppController::reflectionsChanged,
                     &reflections, &mr::ReflectionLibraryController::reload);
    // The Collector now cuts the reflections' calendar days in the 显示时区 too.
    QObject::connect(&controller, &mr::AppController::displayTimeZoneApplied,
                     &reflections, &mr::ReflectionLibraryController::reload);
    // AppController chooses 立即安装's launcher: the shell for the IPC backend,
    // one that starts nothing for the mock (pinned by UpdateInstallTests).
    // The validation and candidate scenarios exercise maintainer tools that a
    // player never sees by default, so those screenshots start with them open.
    if (parser.isSet(maintainerOption) || parser.isSet(validationOption) || parser.isSet(validationKeyboardOption)
        || parser.isSet(candidatesOption))
        controller.setMaintainerToolsVisible(true);
    if (parser.isSet(exportTargetOption)) {
        controller.setExportTargetOverride(parser.value(exportTargetOption));
    } else if (screenshotMode) {
        // A screenshot run must never block on a modal file chooser.
        controller.setExportTargetOverride(
            QDir::temp().absoluteFilePath(QStringLiteral("MentorRecorder-screenshot-exports")));
    }
    auto *formatters = new mr::Formatters(&app);
    auto *jobs = new mr::JobCatalog(&app);
    auto *roles = new mr::RoleCatalog(&app);
    auto *validator = new mr::RunFormValidator(&app);
    // 备注图片 live under the install directory (NoteImageStore.h). The mock
    // backend's runs are fixtures, not the player's: images attached to them go
    // to a scratch folder instead (review OH-7).
    auto *noteImages = mockBackend
        ? new mr::NoteImageStore(
              QDir::temp().absoluteFilePath(QStringLiteral("MentorRecorder-mock-note-images")), &app)
        : new mr::NoteImageStore(&app);
    // The image cleanup of purged runs is not a read-only screenshot run's to do:
    // its image root is that of the exe it runs from, which need not be the
    // player's installed copy, and a missing root reads as nothing left to delete,
    // so the Collector would forget the player's pending cleanup (audit 2026-12-06,
    // I1-2). The pages still show images through the store.
    if (!readOnlyCollector)
        controller.setNoteImageStore(noteImages);
    if (parser.isSet(themeOption))
        controller.setThemeMode(parser.value(themeOption));

    // 播报跟随界面语言: the voice and the templates the settings page shows are
    // the new language's. Connected after the controllers, so TtsService has
    // already reordered its voices for that language when this arrives.
    QObject::connect(&language, &mr::LanguageManager::languageChanged,
                     &settings, &mr::AppSettings::ttsChanged);

    QQmlApplicationEngine engine;
    auto *runtime = mr::QmlRuntime::forEngine(&engine);
    if (screenshotMode)
        qmlWarnings.watch(&engine);
    language.attachEngine(&engine);
    runtime->setValue(mr::QmlRuntime::Field::Lang, &language);
    runtime->setValue(mr::QmlRuntime::Field::Names, mr::GameNames::shared());
    runtime->setValue(mr::QmlRuntime::Field::App, &controller);
    runtime->setValue(mr::QmlRuntime::Field::Fmt, formatters);
    runtime->setValue(mr::QmlRuntime::Field::Jobs, jobs);
    runtime->setValue(mr::QmlRuntime::Field::Roles, roles);
    runtime->setValue(mr::QmlRuntime::Field::RunForm, validator);
    runtime->setValue(mr::QmlRuntime::Field::NoteImages, noteImages);
    runtime->setValue(mr::QmlRuntime::Field::Reflections, &reflections);
    runtime->setValue(mr::QmlRuntime::Field::ReflectionShare, &reflectionShare);
    runtime->setValue(mr::QmlRuntime::Field::ImportRecords, importRecords);
    runtime->setValue(mr::QmlRuntime::Field::Settings, &settings);
    runtime->setValue(mr::QmlRuntime::Field::ReleaseNotes, &releaseNotes);
    runtime->setValue(mr::QmlRuntime::Field::CalibrationEvidence, &evidence);
    runtime->setValue(mr::QmlRuntime::Field::SuppressReleaseNotes,
        mr::AppSettings::isHarnessRun(screenshotMode, selectedBackend));
    runtime->setValue(mr::QmlRuntime::Field::ForceReleaseNotes,
        parser.isSet(releaseNotesOption)
            && mr::AppSettings::isHarnessRun(screenshotMode, selectedBackend));
    runtime->setValue(mr::QmlRuntime::Field::Tts, controller.tts());
    runtime->setValue(mr::QmlRuntime::Field::GraphsAvailable,
                                             probeGraphs(&engine));
    runtime->setValue(mr::QmlRuntime::Field::SuppressOnboarding,
        screenshotMode && !parser.isSet(firstRunOption));
    runtime->setValue(mr::QmlRuntime::Field::ForceBaselineDialog,
                                             parser.isSet(firstRunOption));
    runtime->setValue(mr::QmlRuntime::Field::ForceDisclosure,
                                             parser.isSet(disclosureOption));
    // A launch from the Run value: with a tray to wait in, Main.qml starts with
    // the window closed; without one there is nowhere to hide, so it opens.
    const bool startInTray = autostartLaunch && !screenshotMode
        && QSystemTrayIcon::isSystemTrayAvailable();
    runtime->setValue(mr::QmlRuntime::Field::StartInTray, startInTray);
    const QString uiStyle = parser.value(uiStyleOption);
    if (!uiStyle.isEmpty() && uiStyle != QLatin1String("eorzea")
        && uiStyle != QLatin1String("classic") && uiStyle != QLatin1String("harendotes")) {
        std::fprintf(stderr, "invalid --mock-ui-style value: %s (expected classic, eorzea or harendotes)\n",
                     qPrintable(uiStyle));
        return 2;
    }
    const QString openEvidence = parser.value(openEvidenceOption);
    if (!openEvidence.isEmpty() && openEvidence != QLatin1String("steps")
        && openEvidence != QLatin1String("report") && openEvidence != QLatin1String("identity")) {
        std::fprintf(stderr, "invalid --mock-open-evidence value: %s (expected steps, report or identity)\n",
                     qPrintable(openEvidence));
        return 2;
    }
    runtime->setValue(mr::QmlRuntime::Field::ForceOpenEvidence, openEvidence);
    const QString openCommunity = parser.value(openCommunityOption);
    if (!openCommunity.isEmpty()
        && !QStringList{QStringLiteral("local"), QStringLiteral("public"), QStringLiteral("offline"), QStringLiteral("review"),
                        QStringLiteral("new"), QStringLiteral("reminder"), QStringLiteral("submit")}.contains(openCommunity)) {
        std::fprintf(stderr, "invalid --mock-open-community value: %s (expected local, public, offline, new, reminder, submit or review)\n",
                     qPrintable(openCommunity));
        return 2;
    }
    runtime->setValue(mr::QmlRuntime::Field::ForceOpenCommunity, openCommunity);
    const QString detailTab = parser.value(detailTabOption);
    if (!detailTab.isEmpty()
        && !QStringList{QStringLiteral("info"), QStringLiteral("events"),
                        QStringLiteral("revs"), QStringLiteral("refl")}.contains(detailTab)) {
        std::fprintf(stderr, "invalid --mock-detail-tab value: %s (expected info, events, revs or refl)\n",
                     qPrintable(detailTab));
        return 2;
    }
    // 开机启动 registered before the marker existed, in the option form, or by a
    // copy since moved, is brought up to date - only here, once the whole command
    // line was accepted and this is the account's one instance (the guard above),
    // so a refused option or a second copy that only wakes the first never
    // repoints the login start (review I5-3, J-1). A development build and a
    // harness run never touch the Run key (AppSettings::autostartWritable).
    settings.refreshAutostartRegistrationAtStartUp(instanceGuard && instanceGuard->isPrimary());
    runtime->setValue(mr::QmlRuntime::Field::ForceUiStyle, uiStyle);
    runtime->setValue(mr::QmlRuntime::Field::ForceSettingsTab, settingsTab);
    runtime->setValue(mr::QmlRuntime::Field::ForceSpeechConfirm, forceSpeechConfirm);
    // Screenshot runs must be deterministic frames: no fades, no sweeps. The
    // same holds while Windows' 显示动画 is off, which Qt 6.12 reports as the
    // motion preference and announces again when it is switched, so the
    // animations follow it without a restart. A motion probe is the exception:
    // its whole point is the motion.
    auto motionSource = mr::QmlRuntime::MotionSource::System;
    if (motionProbe)
        motionSource = mr::QmlRuntime::MotionSource::AlwaysAnimated;
    else if (screenshotMode)
        motionSource = mr::QmlRuntime::MotionSource::AlwaysReduced;
    runtime->followMotionPreference(QGuiApplication::styleHints()->accessibility(), motionSource);
    runtime->setValue(mr::QmlRuntime::Field::ForceDetailTab, detailTab);
    runtime->setValue(mr::QmlRuntime::Field::ForceOpenReflection,
                                             parser.isSet(openReflectionOption));
    runtime->setValue(mr::QmlRuntime::Field::ForceOpenShare,
                                             parser.isSet(openShareOption));
    runtime->setValue(mr::QmlRuntime::Field::ForceOpenImport,
                                             parser.isSet(openImportOption));
    const bool openDetail = parser.isSet(openDetailOption)
                            || parser.isSet(openEditOption)
                            || parser.isSet(openReflectionOption)
                            || !detailTab.isEmpty()
                            || parser.isSet(openDetailOption2)
                            || parser.isSet(openEditOption2);
    const bool openEdit = parser.isSet(openEditOption) || parser.isSet(openEditOption2);
    runtime->setValue(mr::QmlRuntime::Field::ForceOpenDetail, openDetail);
    runtime->setValue(mr::QmlRuntime::Field::ForceOpenEdit, openEdit);
    runtime->setValue(mr::QmlRuntime::Field::ForceOpenCreate,
                                             parser.isSet(openCreateOption));
    runtime->setValue(mr::QmlRuntime::Field::ForceWizardStep, wizardStep);

    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     [] { QCoreApplication::exit(2); }, Qt::QueuedConnection);
    engine.loadFromModule("MentorRecorder", "Main");

    const bool harnessRun = mr::AppSettings::isHarnessRun(screenshotMode, selectedBackend);
    if (engine.rootObjects().isEmpty()) {
        if (!harnessRun)
            reportInterfaceFailure();
        return 2;
    }

    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    if (!window) {
        std::fputs("root object is not a window\n", stderr);
        if (!harnessRun)
            reportInterfaceFailure();
        return 3;
    }

    roundWindowCorners(window);
    trackRecordingWarningWorkArea(window);
    controller.setDiagnosticsDesktopState(
        [mainWindow = QPointer<QQuickWindow>(window), gpuVendor = trackGpuVendor(window), &controller,
         qmlRuntime = QPointer<mr::QmlRuntime>(runtime)] {
            return mr::ExportController::describeDesktop(
                readDesktopReport(mainWindow, gpuVendor->load(), controller.statisticsOverlay(),
                                  qmlRuntime && qmlRuntime->reduceMotion()));
        });

    if (parser.isSet(speechPreviewOption)) {
        // After the mock's speech settings and status have arrived.
        QTimer::singleShot(400, controller.tts(), [&controller] {
            controller.tts()->preview(QStringLiteral("completed"));
        });
    }

    if (!parser.isSet(screenshotOption)) {
        // 事件循环结束后先移除托盘及窗口过滤器，再销毁 QML 窗口。
        mr::TrayController tray(&controller, &settings, window);
        // A second launch asks this one to come forward.
        if (instanceGuard) {
            QObject::connect(instanceGuard.get(), &mr::SingleInstanceGuard::activationRequested,
                             &tray, &mr::TrayController::showWindow);
        }
        // Without a tray there is nowhere to minimise to, so closing the last
        // window must still end the process.
        QApplication::setQuitOnLastWindowClosed(!tray.isActive());
        // The tray was available a moment ago but did not come up: a closed
        // window with no icon would be a program the player cannot reach.
        if (startInTray && !tray.isActive())
            tray.showWindow();
        controller.runDailyBackupIfDue();
        const int exitCode = QApplication::exec();
        // The window is gone; stopping the Collector can take seconds. A launch
        // in that time starts normally instead of signalling a closing program.
        instanceGuard.reset();
        return exitCode;
    }

    // ---------------------------------------------------------------- shot --
    controller.navigate(parser.value(pageOption).toInt() - 1);
    {
        const QStringList size = parser.value(sizeOption).split(QLatin1Char('x'));
        const int width = size.size() == 2 ? qBound(640, size.at(0).toInt(), 4096) : 1280;
        const int height = size.size() == 2 ? qBound(480, size.at(1).toInt(), 4096) : 800;
        window->resize(width, height);
    }
    window->show();

    const QString target = parser.value(screenshotOption);
    const int delay = qMax(50, parser.value(delayOption).toInt());
    int exitCode = 0;

    QTimer::singleShot(delay, &app, [&] {
        if (motionProbe) {
            exitCode = mr::motion::runProbe(window, &controller,
                                            parser.value(motionProbeOption), target);
            QCoreApplication::quit();
            return;
        }
        if (parser.isSet(alertFlowOption) && !verifyRecordingAlertFlow(window, mockBackend, &controller)) {
            exitCode = 9;
            QCoreApplication::quit();
            return;
        }
        if (parser.isSet(validationKeyboardOption)
            && !verifyValidationMarkerKeyboard(window, mockBackend)) {
            exitCode = 7;
            QCoreApplication::quit();
            return;
        }
        // 生成分享图片 is a window of its own: while it is open it is the frame under
        // test, and its title is part of what it shows.
        const auto subject = [window]() -> QQuickWindow * {
            auto *share = window->findChild<QQuickWindow *>(QStringLiteral("reflectionShareWindow"));
            return share && share->isVisible() ? share : window;
        };
        const auto shows = [&subject](const QString &needle) {
            QQuickWindow *shown = subject();
            return shown->title().contains(needle) || sceneShowsText(shown->contentItem(), needle);
        };
        const QStringList needles = parser.values(verifyTextOption);
        for (const QString &needle : needles) {
            if (needle.isEmpty())
                continue;
            // Rendering a heavy theme can postpone the mock backend's queued replies
            // beyond the screenshot delay. Wait for the asserted state, not a fixed
            // scheduling gap; genuinely missing text still fails within a bounded time.
            QElapsedTimer textDeadline;
            textDeadline.start();
            while (!shows(needle) && textDeadline.elapsed() < 5000) {
                QEventLoop pending;
                QTimer::singleShot(20, &pending, &QEventLoop::quit);
                pending.exec();
            }
            if (!shows(needle)) {
                std::fprintf(stderr, "expected on-screen text not found: %s\n",
                             qPrintable(needle));
                exitCode = 8;
                QCoreApplication::quit();
                return;
            }
            std::fprintf(stdout, "verified on-screen text: %s\n", qPrintable(needle));
        }
        const QImage frame = subject()->grabWindow();
        if (frame.isNull()) {
            std::fputs("grabWindow returned a null image\n", stderr);
            exitCode = 4;
        } else {
            QDir().mkpath(QFileInfo(target).absolutePath());
            if (!frame.save(target)) {
                std::fprintf(stderr, "cannot write %s\n", qPrintable(target));
                exitCode = 5;
            } else {
                std::fprintf(stdout, "wrote %s (%dx%d)\n", qPrintable(target),
                             frame.width(), frame.height());
            }
        }
        // --verify-text also finds text under the 无法自动记录 notice, which the mock
        // raises whenever no --mock-recording-state says recording works: such a frame
        // shows the notice, not the page it asserts (review S33-2). A test whose subject
        // is that notice asks for its state. The frame is still written to be looked at.
        const auto *alert = window->findChild<QObject *>(QStringLiteral("automaticRecordingAlert"));
        if (exitCode == 0 && mockBackend && !parser.values(verifyTextOption).isEmpty()
            && !parser.isSet(recordingOption) && !parser.isSet(alertFlowOption) && alert
            && alert->property("visible").toBool()) {
            std::fputs("the automatic-recording notice covers the page under test; "
                       "pass --mock-recording-state\n", stderr);
            exitCode = 13;
        }
        QCoreApplication::quit();
    });

    const int loopResult = QApplication::exec();
    // The frame is still written, so the page the warning came from can be looked at.
    const int qmlWarningCount = qmlWarnings.count();
    if (exitCode == 0 && loopResult == 0 && qmlWarningCount > 0) {
        std::fprintf(stderr, "%d QML/JavaScript runtime warning(s) during the screenshot run, listed above\n",
                     qmlWarningCount);
        return 10;
    }
    return exitCode != 0 ? exitCode : loopResult;
}
