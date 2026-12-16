#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "BundledFonts.h"
#include "AppSettings.h"
#include "Formatters.h"
#include "JobCatalog.h"
#include "MockBackend.h"
#include "RoleCatalog.h"
#include "RunFormValidator.h"

#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScreen>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <memory>
#include <bit>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace {

class WarningBackend final : public mr::MockBackend
{
public:
    QJsonObject capture{{"ffxiv_running", true}, {"ffxiv_process_id", 123},
                        {"profile_status", "VERIFIED"}, {"state", "RUNNING"},
                        {"silent_reason", "NONE"}, {"last_error_code", "NONE"}, {"messages_decoded", 1},
                        {"ipc_decoded", 1}, {"npcap_installed", true}};

    WarningBackend() { setRecordingFixture(QStringLiteral("listening")); }

    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        auto *original = mr::MockBackend::request(type, payload);
        if (type != QLatin1String("GetStatus") && type != QLatin1String("GetCaptureStatus"))
            return original;
        auto *reply = new mr::BackendReply(QStringLiteral("warning-status"), type, this);
        original->whenDone(reply, [this, reply, type](bool ok, const QVariantMap &body,
                                                     const QString &code, const QString &message) {
            if (!ok) { reply->fail(code, message); return; }
            auto result = QJsonObject::fromVariantMap(body);
            if (type == QLatin1String("GetStatus")) result.insert(QStringLiteral("capture"), capture);
            else result = capture;
            reply->succeed(result);
        });
        return reply;
    }
};

struct Scene
{
    QTemporaryDir scratch;
    mr::AppSettings settings{scratch.filePath(QStringLiteral("desktop.ini")), nullptr};
    WarningBackend backend;
    mr::AppController app{&backend, &settings};
    mr::Formatters formatters;
    mr::JobCatalog jobs;
    mr::RoleCatalog roles;
    mr::RunFormValidator validator;
    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QString errors;

    bool create()
    {
        auto *context = engine.rootContext();
        context->setContextProperty(QStringLiteral("App"), &app);
        context->setContextProperty(QStringLiteral("Fmt"), &formatters);
        context->setContextProperty(QStringLiteral("Jobs"), &jobs);
        context->setContextProperty(QStringLiteral("Roles"), &roles);
        context->setContextProperty(QStringLiteral("RunForm"), &validator);
        context->setContextProperty(QStringLiteral("Settings"), &settings);
        context->setContextProperty(QStringLiteral("SuppressReleaseNotes"), true);
        context->setContextProperty(QStringLiteral("SuppressOnboarding"), true);
        context->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine,
                         [this](const QList<QQmlError> &warnings) {
            for (const auto &warning : warnings) errors += warning.toString() + QLatin1Char('\n');
        });
        QQmlComponent component(&engine, QUrl::fromLocalFile(
            QString::fromUtf8(MR_DESKTOP_QML_DIR) + QStringLiteral("/Main.qml")));
        root.reset(component.create());
        errors += component.errorString();
        return root != nullptr;
    }
    QQuickWindow *window() const { return qobject_cast<QQuickWindow *>(root.get()); }
    QQuickWindow *warning() const
    {
        return root->findChild<QQuickWindow *>(QStringLiteral("recordingWarningWindow"));
    }
    // The capture state the Collector reports while it recovers its path; before create()
    // it is what the window starts with.
    void markRecovering()
    {
        backend.capture.insert(QStringLiteral("messages_decoded"), 0);
        backend.capture.insert(QStringLiteral("ipc_decoded"), 0);
        backend.capture.insert(QStringLiteral("silent_reason"), QStringLiteral("MIDSTREAM"));
        backend.capture.insert(QStringLiteral("path_recovery"), QJsonObject{{"state", "RECOVERING"}});
    }
    void recovering()
    {
        markRecovering();
        app.recording()->observeCapture(backend.capture.toVariantMap());
    }
    void failed()
    {
        backend.capture.insert(QStringLiteral("path_recovery"), QJsonObject{{"state", "FAILED"}});
        app.recording()->observeCapture(backend.capture.toVariantMap());
    }
    void healthy()
    {
        backend.capture.insert(QStringLiteral("messages_decoded"), 1);
        backend.capture.insert(QStringLiteral("ipc_decoded"), 1);
        backend.capture.insert(QStringLiteral("silent_reason"), QStringLiteral("NONE"));
        backend.capture.insert(QStringLiteral("path_recovery"), QJsonObject{{"state", "NONE"}});
        app.recording()->observeCapture(backend.capture.toVariantMap());
    }
    bool invokeButton(const QString &name) const
    {
        auto *button = warning()->findChild<QQuickItem *>(name);
        return button && QMetaObject::invokeMethod(button, "clicked");
    }
};

class RecordingWarningWindowTests final : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QVERIFY(mrtest::registerShippingQml());
    }

    void hiddenMainReceivesEarlyWarning()
    {
        Scene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QTRY_COMPARE(scene.app.recording()->state(), QStringLiteral("listening"));
        QVERIFY(scene.warning());
        QVERIFY(!scene.app.recording()->recoveryPending());
        QVERIFY(!scene.warning()->isVisible());
        scene.window()->hide();
        scene.recovering();
        QTRY_VERIFY(scene.warning()->isVisible());
        QVERIFY(!scene.window()->isVisible());
        QVERIFY(scene.app.recording()->recovering());
        QVERIFY(!scene.app.recording()->blocked());
        QVERIFY(scene.warning()->flags().testFlag(Qt::WindowStaysOnTopHint));
        QVERIFY(scene.warning()->flags().testFlag(Qt::WindowDoesNotAcceptFocus));
        QCOMPARE(scene.warning()->modality(), Qt::NonModal);
        QCOMPARE(scene.warning()->transientParent(), nullptr);
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    void minimizedMainStaysMinimized()
    {
        Scene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QTRY_COMPARE(scene.app.recording()->state(), QStringLiteral("listening"));
        scene.window()->showMinimized();
        scene.recovering();
        QTRY_VERIFY(scene.warning()->isVisible());
        QCOMPARE(scene.window()->visibility(), QWindow::Minimized);
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    // Owner decision 2026-11-19 (audit K1-3): the recovery notice goes by itself, and with the
    // main window in front it is said there instead of in a window over it.
    void recoveryNoticeLeavesByItselfAndYieldsToTheMainWindow()
    {
        Scene scene;
        scene.markRecovering();
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        scene.window()->hide();
        QTRY_VERIFY(scene.warning()->isVisible());
        QVERIFY(scene.warning()->setProperty("recoveryDismissMs", 60));
        scene.healthy();
        QTRY_COMPARE(scene.warning()->title(), QStringLiteral("导随记录器 · 自动记录已恢复"));
        QVERIFY(scene.warning()->isVisible());
        QTRY_VERIFY(!scene.warning()->isVisible());
        QVERIFY(!scene.app.recording()->recoveryPending());

        // A second episode whose warning is still on screen when the main window comes to
        // the front: the recovery is said in the same window, not in a toast (2026-11-20).
        QSignalSpy saidInMainWindow(scene.warning(), SIGNAL(recoveryShownInMainWindow()));
        scene.recovering();
        QTRY_VERIFY(scene.warning()->isVisible());
        QVERIFY(scene.warning()->setProperty("mainWindowForeground", true));
        scene.healthy();
        QTRY_COMPARE(scene.warning()->title(), QStringLiteral("导随记录器 · 自动记录已恢复"));
        QVERIFY(scene.warning()->isVisible());
        QTRY_VERIFY(!scene.warning()->isVisible());
        QVERIFY(!scene.app.recording()->recoveryPending());
        QCOMPARE(saidInMainWindow.count(), 0);

        // A third, acknowledged before it recovers, with the main window in front: nothing
        // is on screen here, so it is said there and this window stays away.
        scene.recovering();
        QTRY_VERIFY(scene.warning()->isVisible());
        QVERIFY(scene.invokeButton(QStringLiteral("recordingWarningAcknowledge")));
        QTRY_VERIFY(!scene.warning()->isVisible());
        scene.healthy();
        QTRY_COMPARE(saidInMainWindow.count(), 1);
        QVERIFY(!scene.warning()->isVisible());
        QVERIFY(!scene.app.recording()->recoveryPending());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    void recoveryShowsAfterAnAcknowledgedFirstFailure()
    {
        Scene scene;
        scene.markRecovering();
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        scene.window()->hide();
        QTRY_VERIFY(scene.warning()->isVisible());
        const auto serial = scene.app.recording()->warningSerial();
        QVERIFY(scene.invokeButton(QStringLiteral("recordingWarningAcknowledge")));
        QTRY_VERIFY(!scene.warning()->isVisible());
        QVERIFY(!scene.app.recording()->warningPending());
        scene.failed();
        QTest::qWait(30);
        QVERIFY(!scene.warning()->isVisible());
        QCOMPARE(scene.app.recording()->warningSerial(), serial);
        scene.healthy();
        QTRY_VERIFY(scene.warning()->isVisible());
        QCOMPARE(scene.warning()->title(), QStringLiteral("导随记录器 · 自动记录已恢复"));
        QVERIFY(!scene.app.recording()->warningActive());
        const auto *diagnose = scene.warning()->findChild<QQuickItem *>(QStringLiteral("recordingWarningDiagnose"));
        QVERIFY(diagnose && !diagnose->isVisible());
        const auto *message = scene.warning()->findChild<QQuickItem *>(QStringLiteral("recordingWarningMessage"));
        QVERIFY(message);
        QCOMPARE(message->property("text").toString(), QStringLiteral("已重新读取到游戏数据，可以继续自动记录。"));
        QTRY_VERIFY(message->property("paintedWidth").toReal() <= message->width() + 1);
        QTRY_VERIFY(scene.warning()->screen()->availableGeometry().contains(scene.warning()->geometry()));
        QVERIFY(scene.invokeButton(QStringLiteral("recordingWarningAcknowledge")));
        QTRY_VERIFY(!scene.warning()->isVisible());
        scene.healthy();
        QTest::qWait(30);
        QVERIFY(!scene.warning()->isVisible());

        scene.recovering();
        QTRY_VERIFY(scene.warning()->isVisible());
        QVERIFY(scene.app.recording()->warningSerial() > serial);
        scene.healthy();
        QTRY_COMPARE(scene.warning()->title(), QStringLiteral("导随记录器 · 自动记录已恢复"));
        QVERIFY(scene.warning()->isVisible());
        scene.recovering();
        QTRY_COMPARE(scene.warning()->title(), QStringLiteral("导随记录器 · 自动记录暂不可用"));
        QVERIFY(scene.warning()->isVisible());
        QVERIFY(diagnose->isVisible());
        QVERIFY(!scene.window()->isVisible());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    // Review 2026-12-16: the main window's notice put away with 收起 stayed away whenever the
    // same sentence came back, until the software restarted, while a language switch brought it
    // back. 收起 puts away what is said now; trouble that comes back after the software had
    // something else to say is said again.
    void aNoticePutAwayComesBackWithTheTrouble()
    {
        Scene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QTRY_COMPARE(scene.app.recording()->state(), QStringLiteral("listening"));
        auto *notice = scene.root->findChild<QQuickItem *>(QStringLiteral("automaticRecordingBanner"));
        auto *dismiss = scene.root->findChild<QQuickItem *>(QStringLiteral("automaticRecordingNoticeDismiss"));
        QVERIFY(notice && dismiss);
        QVERIFY(!notice->isVisible());
        scene.recovering();
        scene.failed();
        QTRY_VERIFY(notice->isVisible());
        const QString message = scene.app.recording()->message();
        QVERIFY(QMetaObject::invokeMethod(dismiss, "clicked"));
        QVERIFY(!notice->isVisible());
        // Polled again, nothing new: it stays away.
        scene.failed();
        QTest::qWait(30);
        QVERIFY(!notice->isVisible());

        scene.healthy();
        QTRY_VERIFY(!scene.app.recording()->attention());
        scene.recovering();
        scene.failed();
        QTRY_COMPARE(scene.app.recording()->message(), message);
        QTRY_VERIFY(notice->isVisible());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    void explicitDiagnosisShowsTheMainWindow()
    {
        Scene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QTRY_COMPARE(scene.app.recording()->state(), QStringLiteral("listening"));
        scene.window()->hide();
        scene.recovering();
        QTRY_VERIFY(scene.warning()->isVisible());
        QVERIFY(scene.invokeButton(QStringLiteral("recordingWarningDiagnose")));
        QTRY_VERIFY(scene.window()->isVisible());
        QTRY_COMPARE(scene.app.currentPage(), 4);
        QTRY_VERIFY(!scene.warning()->isVisible());
        QVERIFY(!scene.app.recording()->warningPending());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    void nativeWarningKeepsTheOtherWindowForeground_data()
    {
        QTest::addColumn<int>("mainVisibility");
        QTest::newRow("visible-behind-game") << static_cast<int>(QWindow::Windowed);
        QTest::newRow("hidden") << static_cast<int>(QWindow::Hidden);
        QTest::newRow("minimized") << static_cast<int>(QWindow::Minimized);
    }

    void nativeWarningKeepsTheOtherWindowForeground()
    {
#ifdef Q_OS_WIN
        QFETCH(int, mainVisibility);
        if (QGuiApplication::platformName() == QLatin1String("offscreen"))
            QSKIP("Requires the Windows platform; functional coverage runs offscreen.");
        Scene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QTRY_COMPARE(scene.app.recording()->state(), QStringLiteral("listening"));
        QQuickWindow other;
        other.resize(320, 200);
        other.show();
        other.requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(&other));
        QTRY_COMPARE(::GetForegroundWindow(), std::bit_cast<HWND>(other.winId()));
        auto *const foreground = ::GetForegroundWindow();
        // Establish the game-like foreground before hiding/minimizing the
        // background main window; otherwise Windows may revoke this test
        // process's permission to establish a new foreground sentinel.
        if (mainVisibility == static_cast<int>(QWindow::Hidden)) {
            scene.window()->hide();
        } else if (mainVisibility == static_cast<int>(QWindow::Minimized)) {
            scene.window()->showMinimized();
            QTRY_VERIFY(::IsIconic(std::bit_cast<HWND>(scene.window()->winId())));
        }
        QTRY_COMPARE(::GetForegroundWindow(), foreground);
        scene.recovering();
        QTRY_VERIFY(scene.warning()->isVisible());
        const auto recoveringSerial = scene.app.recording()->warningSerial();
        auto *const handle = std::bit_cast<HWND>(scene.warning()->winId());
        const auto style = static_cast<ULONG_PTR>(::GetWindowLongPtrW(handle, GWL_EXSTYLE));
        QVERIFY(style & ULONG_PTR{WS_EX_NOACTIVATE});
        QVERIFY(style & ULONG_PTR{WS_EX_TOPMOST});
        QVERIFY(style & ULONG_PTR{WS_EX_TOOLWINDOW});
        QCOMPARE(::GetWindow(handle, GW_OWNER), HWND(nullptr));
        QCOMPARE(::GetForegroundWindow(), foreground);
        scene.failed();
        QTRY_VERIFY(scene.app.recording()->blocked());
        QCOMPARE(scene.app.recording()->warningSerial(), recoveringSerial);
        QTest::qWait(160);
        QCOMPARE(::GetForegroundWindow(), foreground);
        QVERIFY(scene.warning()->isVisible());
        scene.healthy();
        QTRY_COMPARE(scene.warning()->title(), QStringLiteral("导随记录器 · 自动记录已恢复"));
        QVERIFY(scene.warning()->isVisible());
        QCOMPARE(::GetForegroundWindow(), foreground);
        // A direct blocker uses the legacy Dialog path as well; it must stay
        // deferred while this separate native window has the foreground.
        scene.failed();
        QTRY_VERIFY(scene.app.recording()->blocked());
        QTRY_VERIFY(scene.warning()->isVisible());
        QTest::qWait(160);
        QCOMPARE(::GetForegroundWindow(), foreground);
        QCOMPARE(int(scene.window()->visibility()), mainVisibility);
        QVERIFY(!scene.window()->isActive());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
#else
        QSKIP("Windows-only native focus and style assertions.");
#endif
    }

    void renderedLongMessage_data()
    {
        QTest::addColumn<QString>("style");
        QTest::addColumn<bool>("dark");
        for (const auto *style : {"classic", "eorzea", "harendotes"}) {
            for (bool dark : {false, true}) {
                const auto name = QByteArray(style) + (dark ? "-dark" : "-light");
                QTest::newRow(name.constData()) << QString::fromLatin1(style) << dark;
            }
        }
    }

    void renderedLongMessage()
    {
        QFETCH(QString, style);
        QFETCH(bool, dark);
        Scene scene;
        scene.settings.setUiStyle(style);
        scene.app.setThemeMode(dark ? QStringLiteral("dark") : QStringLiteral("light"));
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QTRY_COMPARE(scene.app.recording()->state(), QStringLiteral("listening"));
        scene.window()->hide();
        scene.recovering();
        QTRY_VERIFY(scene.warning()->isVisible());
        const auto shortHeight = scene.warning()->height();
        const auto sentence = dark
            ? QString::fromUtf8("ゲームの通信接続が途中で変わりました（例: 高速化ツールやプロキシをオンにした）。アプリはまだ新しいゲームデータを読み取れていません。")
            : QString::fromUtf8("游戏的网络连接中途有过变化（例如开启了加速器或代理），软件还没读到新的游戏数据。请回到标题画面重新登录一次（不用关闭游戏）；重新登录几次仍读不到时，再导出诊断报告。");
        scene.backend.capture.insert(QStringLiteral("hint"), sentence.repeated(7));
        scene.failed();
        QTRY_VERIFY(scene.warning()->isVisible());
        auto *message = scene.warning()->findChild<QQuickItem *>(QStringLiteral("recordingWarningMessage"));
        auto *confirm = scene.warning()->findChild<QQuickItem *>(QStringLiteral("recordingWarningAcknowledge"));
        QVERIFY(message && confirm);
        QTRY_VERIFY(message->property("text").toString().contains(sentence));
        QTRY_VERIFY(scene.warning()->height() > shortHeight);
        QCOMPARE(message->property("textFormat").toInt(), int(Qt::PlainText));
        QTRY_VERIFY(message->property("paintedWidth").toReal() <= message->width() + 1);
        const auto buttonBounds = confirm->mapRectToScene(confirm->boundingRect());
        QVERIFY(buttonBounds.top() >= 0);
        QVERIFY(buttonBounds.bottom() <= scene.warning()->height());
        QTRY_VERIFY(scene.warning()->screen()->availableGeometry().contains(scene.warning()->geometry()));
        scene.warning()->requestUpdate();
        QTest::qWait(100);
        const auto image = scene.warning()->grabWindow();
        QVERIFY(!image.isNull());
        const auto directory = QString::fromUtf8(MR_SOURCE_DIR)
            + QStringLiteral("/artifacts/recording-warning-ui-20261025");
        QVERIFY(QDir().mkpath(directory));
        QVERIFY(image.save(directory + QLatin1Char('/') + style
                           + (dark ? QStringLiteral("-dark.png") : QStringLiteral("-light.png"))));
        QVERIFY(scene.invokeButton(QStringLiteral("recordingWarningAcknowledge")));
        QTRY_VERIFY(!scene.warning()->isVisible());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }
};

} // namespace

MR_DESKTOP_TEST_SUITE(RecordingWarningWindow)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QGuiApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    RecordingWarningWindowTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "RecordingWarningWindowTests.moc"
