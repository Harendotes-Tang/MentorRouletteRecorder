// What the player reads about what is recorded by itself: 软件说明 (DisclosureDialog) on a clear and
// on who sees a calibration fetch, and no QML text still saying that a clear cannot be seen. Split
// from HistoryPageTests.cpp.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "TestFonts.h"
#include "WorkflowSceneFixture.h"
#include "AppController.h"
#include "Formatters.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTest>

#include <memory>

namespace {

/// 软件说明 (DisclosureDialog) opened on its own window.
struct DisclosureScene {
    WorkflowBackend backend;
    mr::AppController controller{&backend, nullptr};
    mr::Formatters formatters;
    QQmlEngine engine;
    std::unique_ptr<QObject> window;
    QString errors;

    /// The dialog's content once it is on screen; null when it never is.
    QQuickItem *open()
    {
        engine.rootContext()->setContextProperty(QStringLiteral("App"), &controller);
        engine.rootContext()->setContextProperty(QStringLiteral("Fmt"), &formatters);
        engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 900; height: 900; visible: true
    DisclosureDialog { id: notice; objectName: "disclosure"; anchors.centerIn: parent }
    Component.onCompleted: notice.openDialog()
})", QUrl());
        window.reset(component.create());
        if (!window) {
            errors = component.errorString();
            return nullptr;
        }
        auto *dialog = window->findChild<QObject *>(QStringLiteral("disclosure"));
        if (!dialog || !QTest::qWaitFor([dialog] { return dialog->property("visible").toBool(); }, 5000)) {
            errors = QStringLiteral("The disclosure dialog did not open.");
            return nullptr;
        }
        return dialog->property("contentItem").value<QQuickItem *>();
    }
};

} // namespace

namespace {
class DisclosureTextTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void theExplanationSaysAClearIsRecordedByItself();
    void theCalibrationFetchNamesEveryOperatorThatSeesTheAddress();
    void noPlayerTextSaysTheClearCannotBeSeen();
};
} // namespace

void DisclosureTextTests::initTestCase()
{
    QVERIFY(mrtest::registerShippingQml());
}

// 软件说明 · 运行顺序, step 3: only a result that was not recorded by itself is
// filled in under 待复核.
void DisclosureTextTests::theExplanationSaysAClearIsRecordedByItself()
{
    DisclosureScene scene;
    QQuickItem *content = scene.open();
    QVERIFY2(content, qPrintable(scene.errors));

    QCOMPARE(textStartingWith(content, QString::fromUtf8("· 3. ")),
             QString::fromUtf8("· 3. 正常排指导者任务，未能自动判定的结果到“待处理”里填写"));
    QCOMPARE(textStartingWith(content, QString::fromUtf8("匹配、进入副本和离开副本会自动记录")),
             QString::fromUtf8("匹配、进入副本和离开副本会自动记录。收到通关结算时自动记为通关；未收到结算就离开副本时，记录标为「待复核」。打开记录，点「手动修正」填写通关或离开。"));
}

// Review L1-6: a shared-calibration fetch falls back to the GitCode mirror
// (docs/privacy-boundary.md §8.2), another operator that sees the player's IP
// address; 联网一 names it next to GitHub and the CDN.
void DisclosureTextTests::theCalibrationFetchNamesEveryOperatorThatSeesTheAddress()
{
    DisclosureScene scene;
    QQuickItem *content = scene.open();
    QVERIFY2(content, qPrintable(scene.errors));

    const QString fetch = textStartingWith(content, QString::fromUtf8("游戏更新后，如果还不能自动记录"));
    QVERIFY(!fetch.isEmpty());
    QVERIFY2(fetch.contains(QString::fromUtf8("GitCode 上的同名镜像")), qUtf8Printable(fetch));
    QVERIFY2(fetch.contains(QString::fromUtf8("GitHub、GitCode 与 CDN 能看到请求来自哪个 IP 地址")),
             qUtf8Printable(fetch));
}

// The CN clear is recognised (docs/protocol-profile-format.md §12), so no text a
// player reads may still say that the program cannot see whether a duty was
// cleared. String literals joined with + are read as one, so a phrase that was
// split over two lines is found as well.
void DisclosureTextTests::noPlayerTextSaysTheClearCannotBeSeen()
{
    const QStringList claims{QString::fromUtf8("看不到通关判定"), QString::fromUtf8("不能自动判定"),
                             QString::fromUtf8("尚不能判定是否通关"), QString::fromUtf8("还不能判定是否通关"),
                             QString::fromUtf8("只看到离开副本"), QString::fromUtf8("程序不会替你判定")};
    static const QRegularExpression joint(QStringLiteral("\"\\s*\\+\\s*\""));
    const QDir qmlRoot(QString::fromUtf8(MR_DESKTOP_QML_DIR));
    QDirIterator files(qmlRoot.path(), {QStringLiteral("*.qml")}, QDir::Files,
                       QDirIterator::Subdirectories);
    int read = 0;
    QStringList found;
    while (files.hasNext()) {
        QFile file(files.next());
        QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(file.fileName()));
        const QString source = QString::fromUtf8(file.readAll()).remove(joint);
        ++read;
        for (const QString &claim : claims) {
            if (source.contains(claim))
                found.append(qmlRoot.relativeFilePath(file.fileName()) + QStringLiteral(": ") + claim);
        }
    }
    // Every page, dialog and component, not an empty or wrong directory.
    QVERIFY2(read >= 80, qPrintable(QString::number(read)));
    QVERIFY2(found.isEmpty(), qUtf8Printable(found.join(QLatin1Char('\n'))));
}

MR_DESKTOP_TEST_SUITE(DisclosureText)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR", "C:/Windows/Fonts");
    QGuiApplication app(argc, argv);
    mrtest::useScreenshotFontStack();
    DisclosureTextTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DisclosureTextTests.moc"
