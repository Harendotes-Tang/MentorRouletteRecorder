// ---------------------------------------------------------------------------
// MentorRecorder.Desktop --screenshot, once the window exists (ScreenshotRun.h).
// Besides the frame itself, the two acceptance drivers behind mock flags live
// here: the automatic-recording alert flow and the validation markers' keyboard
// path. Both drive the compiled QML as a player would.
// ---------------------------------------------------------------------------

#include "ScreenshotRun.h"

#include "AppController.h"
#include "AutomaticRecordingController.h"
#include "MockBackend.h"
#include "Motion.h"
#include "QmlWarningCounter.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QImage>
#include <QKeyEvent>
#include <QQmlEngine>
#include <QQmlIncubationController>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <functional>

namespace mr::screenshot {
namespace {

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
    // The popup is visible during its enter transition, before Qt finishes
    // assigning focus. Send the single Space only to the fully opened dialog.
    if (!waitFor([&] { return window->isActive() && alert->property("opened").toBool(); })) {
        qCritical("deferred alert did not finish opening in the active window"); return false;
    }
    auto *ack = findVisualItem(window->contentItem(), QStringLiteral("automaticRecordingAcknowledge"));
    if (!ack || !ack->isVisible() || !ack->isEnabled()) {
        qCritical("acknowledgement button is unavailable"); return false;
    }
    ack->forceActiveFocus(Qt::TabFocusReason);
    if (window->activeFocusItem() != ack) {
        qCritical("acknowledgement button did not receive keyboard focus"); return false;
    }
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
        for (const auto &forbidden : {QStringLiteral("开始捕获"), QStringLiteral("开始验证"),
                 QStringLiteral("停止捕获"), QStringLiteral("维护者工具"), QStringLiteral("对照核对")}) {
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

int run(QQuickWindow *window, AppController *app, MockBackend *mock, const QmlWarningCounter &warnings,
        const Request &request)
{
    app->navigate(request.page - 1);
    {
        const QStringList size = request.size.split(QLatin1Char('x'));
        const int width = size.size() == 2 ? qBound(640, size.at(0).toInt(), 4096) : 1280;
        const int height = size.size() == 2 ? qBound(480, size.at(1).toInt(), 4096) : 800;
        window->resize(width, height);
    }
    window->show();

    const QString &target = request.target;
    const int delay = qMax(50, request.delayMs);
    int exitCode = 0;

    QTimer::singleShot(delay, QCoreApplication::instance(), [&] {
        if (request.motionProbe) {
            exitCode = motion::runProbe(window, app, request.motionScenario, target);
            QCoreApplication::quit();
            return;
        }
        if (request.alertFlow && !verifyRecordingAlertFlow(window, mock, app)) {
            exitCode = 9;
            QCoreApplication::quit();
            return;
        }
        if (request.validationKeyboard && !verifyValidationMarkerKeyboard(window, mock)) {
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
        for (const QString &needle : request.verifyTexts) {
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
        if (exitCode == 0 && mock && !request.verifyTexts.isEmpty()
            && !request.recordingStateGiven && !request.alertFlow && alert
            && alert->property("visible").toBool()) {
            std::fputs("the automatic-recording notice covers the page under test; "
                       "pass --mock-recording-state\n", stderr);
            exitCode = 13;
        }
        // grabWindow can start more delegates in the last layout pass. Finish their
        // construction after capturing the frame, before destroying its QML engine.
        // No nested event loop: this must not run queued input or change the screenshot.
        if (auto *engine = qmlEngine(window)) {
            if (auto *incubator = engine->incubationController();
                incubator && incubator->incubatingObjectCount() > 0) {
                incubator->incubateFor(1000);
                if (auto *pending = engine->incubationController();
                    pending && pending->incubatingObjectCount() > 0 && exitCode == 0) {
                    std::fputs("QML component creation did not finish after the screenshot\n", stderr);
                    exitCode = 10;
                }
            }
        }
        QCoreApplication::quit();
    });

    const int loopResult = QApplication::exec();
    // The frame is still written, so the page the warning came from can be looked at.
    const int qmlWarningCount = warnings.count();
    if (exitCode == 0 && loopResult == 0 && qmlWarningCount > 0) {
        std::fprintf(stderr, "%d QML/JavaScript runtime warning(s) during the screenshot run, listed above\n",
                     qmlWarningCount);
        return 10;
    }
    return exitCode != 0 ? exitCode : loopResult;
}

} // namespace mr::screenshot
