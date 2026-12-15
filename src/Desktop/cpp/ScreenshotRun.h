#pragma once

// The --screenshot run of MentorRecorder.Desktop once its window exists: the page
// it opens on, the motion probe, the alert-flow and keyboard checks behind their
// mock flags, the text it asserts and the frame it writes (main.cpp's comment lists
// the options).

#include <QString>
#include <QStringList>

class QQuickWindow;

namespace mr {

class AppController;
class MockBackend;
class QmlWarningCounter;

namespace screenshot {

/// What the command line asked of one screenshot run.
struct Request
{
    /// --page, as given: 1 is the first page.
    int page = 0;
    /// --screenshot-size, "WxH"; anything else is 1280x800.
    QString size;
    /// --screenshot-delay before anything is checked or grabbed.
    int delayMs = 0;
    /// --screenshot: where the frame goes, or the probe's frames start.
    QString target;
    /// --motion-probe and its scenario.
    bool motionProbe = false;
    QString motionScenario;
    /// --verify-text, in order.
    QStringList verifyTexts;
    /// --mock-recording-alert-flow / --mock-validation-keyboard.
    bool alertFlow = false;
    bool validationKeyboard = false;
    /// --mock-recording-state was given.
    bool recordingStateGiven = false;
};

/// Opens \a request's page in \a window, runs the event loop until the frame is
/// written or a check failed, and returns the process exit code: 0 written, 4 no
/// image, 5 not written, 7 keyboard check, 8 text missing, 9 alert flow, 10 a
/// QML/JavaScript warning or unfinished component, 13 the automatic-recording notice covers the
/// page, or the motion probe's own code. \a mock is null for the IPC backend.
int run(QQuickWindow *window, AppController *app, MockBackend *mock, const QmlWarningCounter &warnings,
        const Request &request);

} // namespace screenshot
} // namespace mr
