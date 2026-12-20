// 设置 (SettingsPage.qml) with its real tabs on source QML: the style switch, each tab's own controls,
// 记录区服, the integrity check and the recycle-bin card, the goal formula beside the overview ring,
// and what the record switches say. Split from HistoryPageTests.cpp; the 语音 tab is
// SettingsSpeechTabTests.cpp and 设置 › 成就's own edits are AchievementSettingsTests.cpp.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "SettingsPageFixture.h"
#include "TestCollectorGuard.h"
#include "TestFonts.h"
#include "TtsStub.h"
#include "WorkflowSceneFixture.h"
#include "AppController.h"
#include "AppSettings.h"
#include "Formatters.h"

#include <QColor>
#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTest>

#include <memory>

namespace {
using mrtest::TtsStub;

class SettingsPageTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void recycleBinFooterHasSpacing_data();
    void recycleBinFooterHasSpacing();
    void achievementProgressIsTheCollectorsFigure();
    void styleSwitchShowsTheStyleOnScreen_data();
    void styleSwitchShowsTheStyleOnScreen();
    void settingsTabsShowTheirOwnControls_data();
    void settingsTabsShowTheirOwnControls();
    void regionSettingIsReachableWithKeyboard_data();
    void regionSettingIsReachableWithKeyboard();
    void regionSettingWritesExistingOverride_data();
    void regionSettingWritesExistingOverride();
    void regionSettingFailureRestoresConfirmedValue();
    void regionSettingStaysDisabledDuringCaptureActivity_data();
    void regionSettingStaysDisabledDuringCaptureActivity();
    void integrityButtonShowsTheCollectorsAnswer_data();
    void integrityButtonShowsTheCollectorsAnswer();
    void theRecordSwitchesSayWhenTheyAct();
};
} // namespace

void SettingsPageTests::initTestCase()
{
    // charts/ is registered too: DashboardPage draws its trend with TrendChart, which lives
    // there. TrendChart only instantiates the QtGraphs variant when the GraphsAvailable
    // context property says so, and no scene here sets it, so the hand-drawn fallback is what
    // these tests render.
    QVERIFY(mrtest::registerShippingQml());
}

void SettingsPageTests::recycleBinFooterHasSpacing_data()
{
    QTest::addColumn<int>("width");
    QTest::addColumn<QString>("style");
    QTest::newRow("normal-classic") << 1280 << QStringLiteral("classic");
    QTest::newRow("compact-classic") << 720 << QStringLiteral("classic");
    QTest::newRow("normal-harendotes") << 1280 << QStringLiteral("harendotes");
    QTest::newRow("compact-harendotes") << 720 << QStringLiteral("harendotes");
}

void SettingsPageTests::recycleBinFooterHasSpacing()
{
    QFETCH(int, width);
    QFETCH(QString, style);
    SettingsFixture fixture;
    QStringList warnings;
    connect(&fixture.engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
        for (const auto &error : errors) warnings.append(error.toString());
    });
    fixture.backend.answers.insert(QStringLiteral("GetHistoryRetentionSettings"), QJsonObject{{QStringLiteral("retention_days"), 30}});
    fixture.controller.refreshHistoryRetentionSettings();
    QVERIFY2(fixture.create(style), qPrintable(fixture.errors));
    QTRY_COMPARE(fixture.controller.historyRetentionDays(), 30);
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    QVERIFY(window);
    window->setWidth(width);
    if ((style == QLatin1String("harendotes")) != fixture.controller.isDark())
        fixture.controller.toggleTheme();
    QVERIFY(fixture.selectTab(QStringLiteral("data")));
    auto *text = fixture.item(QStringLiteral("historyRetentionExplanation"));
    auto *button = fixture.item(QStringLiteral("historyImageCleanupRetry"));
    auto *card = fixture.item(QStringLiteral("historyRetentionCard"));
    auto *daysRow = fixture.item(QStringLiteral("historyRetentionDaysRow"));
    QVERIFY(text && button && card && daysRow);
    QVERIFY(text->isVisible() && button->isVisible());
    QTest::qWait(100);
    const qreal dividerGap = text->mapToScene(QPointF()).y() - daysRow->mapToScene(QPointF(0, daysRow->height())).y();
    QVERIFY2(dividerGap >= 12, qPrintable(QString::number(dividerGap)));
    const qreal gap = button->mapToScene(QPointF()).y() - text->mapToScene(QPointF(0, text->height())).y();
    QVERIFY2(gap >= 12, qPrintable(QString::number(gap)));
    for (auto *parent = card->parentItem(); parent; parent = parent->parentItem()) {
        if (parent->metaObject()->indexOfProperty("contentY") >= 0) {
            parent->setProperty("contentY", qMax(0.0, parent->property("contentHeight").toDouble() - parent->height()));
            break;
        }
    }
    QTest::qWait(100);
    const QPointF position = card->mapToScene(QPointF());
    const QRect bounds(qRound(position.x()), qRound(position.y()), qRound(card->width()), qRound(card->height()));
    QVERIFY(bounds.contains(button->mapToScene(QPointF(button->width()/2, button->height()/2)).toPoint()));
    const QString evidence = qEnvironmentVariable("MR_HISTORY_REVIEW_EVIDENCE_DIR");
    if (!evidence.isEmpty()) {
        QVERIFY(QDir().mkpath(evidence));
        const QImage frame = window->grabWindow();
        QVERIFY(!frame.isNull());
        const qreal ratio = frame.devicePixelRatio();
        const QRect pixels(qRound(bounds.x()*ratio), qRound(bounds.y()*ratio), qRound(bounds.width()*ratio), qRound(bounds.height()*ratio));
        QVERIFY(frame.copy(pixels.intersected(frame.rect())).save(QDir(evidence).filePath(QStringLiteral("recycle-footer-%1-%2.png").arg(width).arg(style))));
    }
    QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
}

// 审查 OK-1：成就进度是采集服务的 achievement_progress，「还差」是它的 remaining。
// 一次不计入目标的通关在 completed_count 里却不在进度里，「基数 + completed_count」
// 会多算；设置页的「进度 = 基数 + 软件记录」同理。
void SettingsPageTests::achievementProgressIsTheCollectorsFigure()
{
    const QJsonObject dashboard{{QStringLiteral("attempt_count"), 6},
                                {QStringLiteral("completed_count"), 5},
                                {QStringLiteral("baseline_completed_count"), 100},
                                {QStringLiteral("achievement_progress"), 104},
                                {QStringLiteral("goal_count"), 2000},
                                {QStringLiteral("remaining"), 1896}};
    ShellScene scene;
    scene.backend.answers.insert(QStringLiteral("GetDashboardStats"), dashboard);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.controller.refreshDashboard();
    QTRY_COMPARE(scene.controller.dashboard().value(QStringLiteral("achievement_progress")).toInt(), 104);
    auto *ring = scene.item(QStringLiteral("achievementRing"));
    auto *remaining = scene.item(QStringLiteral("achievementRemaining"));
    QVERIFY(ring);
    QVERIFY(remaining);
    QCOMPARE(ring->property("label").toString(), QStringLiteral("104"));
    QCOMPARE(ring->property("value").toInt(), 104);
    QCOMPARE(remaining->property("text").toString(),
             QCoreApplication::translate("RegionalAchievementCard", "还差 %1 次").arg(1896));

    SettingsFixture settings;
    settings.backend.answers.insert(QStringLiteral("GetDashboardStats"), dashboard);
    QVERIFY2(settings.create(), qPrintable(settings.errors));
    QVERIFY(settings.selectTab(QStringLiteral("goal")));
    settings.controller.refreshDashboard();
    QTRY_COMPARE(settings.controller.dashboard().value(QStringLiteral("achievement_progress")).toInt(), 104);
    QTRY_VERIFY(settings.item(QStringLiteral("progressFormulaFigures")));
    QCOMPARE(settings.item(QStringLiteral("progressFormulaFigures"))->property("text").toString(),
             QStringLiteral("100 + 4 = 104"));
}

// The prototype drives both the skin and the 界面风格 segment from one value (curStyle()).
// --mock-ui-style pins the skin without touching desktop.ini, so the segment has to follow
// that override rather than the persisted setting.
void SettingsPageTests::styleSwitchShowsTheStyleOnScreen_data()
{
    QTest::addColumn<QString>("forced");
    QTest::addColumn<QString>("persisted");
    QTest::addColumn<QString>("expected");
    QTest::newRow("forced-classic") << QStringLiteral("classic") << QStringLiteral("eorzea") << QStringLiteral("classic");
    QTest::newRow("forced-eorzea") << QStringLiteral("eorzea") << QStringLiteral("classic") << QStringLiteral("eorzea");
    QTest::newRow("persisted-classic") << QString() << QStringLiteral("classic") << QStringLiteral("classic");
    QTest::newRow("persisted-eorzea") << QString() << QStringLiteral("eorzea") << QStringLiteral("eorzea");
    QTest::newRow("forced-harendotes") << QStringLiteral("harendotes") << QStringLiteral("classic") << QStringLiteral("harendotes");
    QTest::newRow("persisted-harendotes") << QString() << QStringLiteral("harendotes") << QStringLiteral("harendotes");
}

void SettingsPageTests::styleSwitchShowsTheStyleOnScreen()
{
    QFETCH(QString, forced);
    QFETCH(QString, persisted);
    QFETCH(QString, expected);
    // Declared before the fixture so its engine goes first.
    mr::AppSettings settings;
    settings.setUiStyle(persisted);
    TtsStub tts;
    UiFixture fixture;
    auto *const context = fixture.engine.rootContext();
    context->setContextProperty(QStringLiteral("App"), &fixture.controller);
    context->setContextProperty(QStringLiteral("Fmt"), &fixture.formatters);
    context->setContextProperty(QStringLiteral("Settings"), &settings);
    context->setContextProperty(QStringLiteral("Tts"), &tts);
    context->setContextProperty(QStringLiteral("ForceUiStyle"), forced);
    context->setContextProperty(QStringLiteral("ReduceMotion"), true);
    QQmlComponent component(&fixture.engine);
    component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 1100; height: 720; visible: true
    readonly property bool eorzea: Theme.eorzea
    readonly property string uiStyle: Theme.uiStyle
    SettingsPage { anchors.fill: parent }
})", QUrl());
    const std::unique_ptr<QObject> root(component.create());
    QString errors;
    const auto componentErrors = component.errors();
    for (const auto &error : componentErrors)
        errors += error.toString() + QLatin1Char('\n');
    QVERIFY2(root, qPrintable(errors));

    // Both gilded styles share eorzea's layout; uiStyle names the palette.
    QCOMPARE(root->property("eorzea").toBool(), expected != QLatin1String("classic"));
    QCOMPARE(root->property("uiStyle").toString(), expected);
    const QObject *control = root->findChild<QObject *>(QStringLiteral("uiStyleSettingControl"));
    QVERIFY(control);
    QCOMPARE(control->property("currentValue").toString(), expected);
}

// 设置 is a sub-navigation over five tabs (docs/ui-design.md §4.5). Every tab must be
// reachable from its nav entry, show its own controls and hide the others'; the
// objectNames here are the ones main.cpp's self-check and the docs rely on.
void SettingsPageTests::settingsTabsShowTheirOwnControls_data()
{
    QTest::addColumn<QString>("tab");
    QTest::addColumn<QStringList>("controls");
    QTest::newRow("general") << QStringLiteral("general")
        << QStringList{QStringLiteral("generalSettingsCard"), QStringLiteral("appearanceSettingsCard"),
                       QStringLiteral("uiStyleSettingControl"), QStringLiteral("autoCalibrationToggle"),
                       QStringLiteral("sharedCalibrationToggle"), QStringLiteral("captureRegionSettingControl")};
    QTest::newRow("tts") << QStringLiteral("tts")
        << QStringList{QStringLiteral("ttsVoiceCombo"), QStringLiteral("ttsPreviewButton"),
                       QStringLiteral("speechTemplatesCard")};
    QTest::newRow("goal") << QStringLiteral("goal")
        << QStringList{QStringLiteral("baselineReasonField"), QStringLiteral("progressFormula"),
                       QStringLiteral("saveAchievementButton")};
    QTest::newRow("data") << QStringLiteral("data")
        << QStringList{QStringLiteral("logRetentionField"), QStringLiteral("integrityCheckButton"),
                       QStringLiteral("databasePathField")};
    QTest::newRow("about") << QStringLiteral("about")
        << QStringList{QStringLiteral("copyrightCard"), QStringLiteral("readsGameExecutableTile"),
                       QStringLiteral("aboutExplanationButton")};
}

void SettingsPageTests::settingsTabsShowTheirOwnControls()
{
    QFETCH(QString, tab);
    QFETCH(QStringList, controls);
    SettingsFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QCOMPARE(fixture.page()->property("currentTab").toString(), QStringLiteral("general"));

    const QStringList tabs{QStringLiteral("general"), QStringLiteral("tts"), QStringLiteral("goal"),
                           QStringLiteral("data"), QStringLiteral("about")};
    // Start from another tab so the click is a real change.
    const QString other = tab == tabs.first() ? tabs.last() : tabs.first();
    QVERIFY(fixture.selectTab(other));
    QVERIFY(fixture.selectTab(tab));
    QCOMPARE(fixture.page()->property("currentTab").toString(), tab);
    QVERIFY(fixture.item(QStringLiteral("settingsTab_") + tab)->property("current").toBool());
    QVERIFY(!fixture.item(QStringLiteral("settingsTab_") + other)->property("current").toBool());

    for (const QString &name : controls) {
        QQuickItem *control = fixture.item(name);
        QVERIFY2(control, qPrintable(name));
        QVERIFY2(control->isVisible(), qPrintable(name + QStringLiteral(" hidden on ") + tab));
    }
    // The setting's label is drawn outside SliderRow. The focused slider must still
    // announce that exact label without taking room for a second visible copy.
    const auto verifySlider = [&fixture](const QString &name, const QString &label) {
        auto *slider = fixture.item(name);
        QVERIFY2(slider && slider->isVisible(), qPrintable(name));
        QQmlExpression spoken(qmlContext(slider), slider, QStringLiteral("Accessible.name"));
        QCOMPARE(spoken.evaluate().toString(), label);
    };
    if (tab == QLatin1String("general")) {
        verifySlider(QStringLiteral("uiScaleSlider"), QStringLiteral("UI 缩放"));
    } else if (tab == QLatin1String("tts")) {
        verifySlider(QStringLiteral("ttsRateSlider"), QStringLiteral("语速"));
        verifySlider(QStringLiteral("ttsVolumeSlider"), QStringLiteral("音量"));
    }

    // Another tab's key control exists but is not on screen.
    const QString foreign = tab == QLatin1String("data") ? QStringLiteral("copyrightCard")
                                                         : QStringLiteral("logRetentionField");
    QVERIFY(fixture.item(foreign));
    QVERIFY2(!fixture.item(foreign)->isVisible(), qPrintable(foreign));

    // Maintainer-only and not-yet-implemented items keep their place, hidden.
    QVERIFY(fixture.item(QStringLiteral("followGameToggle")));
    QVERIFY(!fixture.item(QStringLiteral("followGameToggle"))->isVisible());
    QQuickItem *slot = fixture.item(QStringLiteral("onlineSpeechSlot"));
    QVERIFY(slot);
    QVERIFY(!slot->isVisible());
}

void SettingsPageTests::regionSettingIsReachableWithKeyboard_data()
{
    QTest::addColumn<bool>("dark");
    QTest::addColumn<int>("width");
    QTest::addColumn<int>("height");
    QTest::newRow("dark minimum page") << true << 760 << 660;
    QTest::newRow("light minimum page") << false << 760 << 660;
    QTest::newRow("dark normal page") << true << 1280 << 800;
    QTest::newRow("light normal page") << false << 1280 << 800;
}

void SettingsPageTests::regionSettingIsReachableWithKeyboard()
{
    QFETCH(bool, dark);
    QFETCH(int, width);
    QFETCH(int, height);
    SettingsFixture fixture;
    fixture.backend.answers.insert(QStringLiteral("GetCaptureSettings"),
        QJsonObject{{QStringLiteral("follow_game"), true},
                    {QStringLiteral("region_override"), QJsonValue::Null}});
    fixture.controller.refreshCaptureSettings();
    QVERIFY2(fixture.create(QStringLiteral("classic")), qPrintable(fixture.errors));
    QTRY_VERIFY(fixture.controller.captureSettingsLoaded());
    if (fixture.controller.isDark() != dark)
        fixture.controller.toggleTheme();
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    QVERIFY(window);
    window->resize(width, height);
    QVERIFY(fixture.selectTab(QStringLiteral("about")));
    QVERIFY(QMetaObject::invokeMethod(fixture.page(), "openRegionSettings"));
    QCOMPARE(fixture.page()->property("currentTab").toString(), QStringLiteral("general"));
    auto *control = fixture.item(QStringLiteral("captureRegionSettingControl"));
    auto *card = fixture.item(QStringLiteral("captureRegionSettingsCard"));
    QVERIFY(control && card);
    QTRY_VERIFY(control->hasActiveFocus());
    QVERIFY(control->isEnabled());
    QTRY_VERIFY(control->width() > 0 && control->height() > 0);
    const auto withinWindow = [window](QQuickItem *item) {
        const QRectF bounds(item->mapToScene(QPointF()), QSizeF(item->width(), item->height()));
        return QRectF(0, 0, window->width(), window->height()).contains(bounds);
    };
    QTRY_VERIFY(withinWindow(control));
    QVERIFY(withinWindow(card));
    // Tab enters the next real setting; Shift+Tab returns to the region field.
    // Its inherited ComboBox popup also retains native Space / Escape behavior.
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY(!control->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Backtab);
    QTRY_VERIFY(control->hasActiveFocus());
    auto *popup = control->property("popup").value<QObject *>();
    QVERIFY(popup);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(popup->property("visible").toBool());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!popup->property("visible").toBool());
    QTRY_VERIFY(control->hasActiveFocus());
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("UpdateCaptureSettings")), 0);
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("StartCaptureValidation")), 0);
    const QString evidence = qEnvironmentVariable("MR_CAPTURE_RECOVERY_EVIDENCE_DIR");
    if (!evidence.isEmpty()) {
        QVERIFY(QDir().mkpath(evidence));
        QTest::qWait(100);
        QVERIFY(window->grabWindow().save(QDir(evidence).filePath(
            QStringLiteral("region-settings-%1-%2x%3.png")
                .arg(dark ? QStringLiteral("dark") : QStringLiteral("light")).arg(width).arg(height))));
    }
}

void SettingsPageTests::regionSettingWritesExistingOverride_data()
{
    QTest::addColumn<QJsonValue>("value");
    QTest::newRow("automatic") << QJsonValue(QJsonValue::Null);
    QTest::newRow("CN") << QJsonValue(QStringLiteral("CN"));
    QTest::newRow("TC") << QJsonValue(QStringLiteral("TC"));
    QTest::newRow("GLOBAL") << QJsonValue(QStringLiteral("GLOBAL"));
}

void SettingsPageTests::regionSettingWritesExistingOverride()
{
    QFETCH(QJsonValue, value);
    SettingsFixture fixture;
    fixture.backend.answers.insert(QStringLiteral("GetCaptureSettings"),
        QJsonObject{{QStringLiteral("follow_game"), true},
                    {QStringLiteral("region_override"), QStringLiteral("GLOBAL")}});
    fixture.backend.holdTypes.append(QStringLiteral("UpdateCaptureSettings"));
    fixture.controller.refreshCaptureSettings();
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    auto *control = fixture.item(QStringLiteral("captureRegionSettingControl"));
    QVERIFY(control);
    const auto indexFor = [control](const QVariant &token) {
        QVariant index;
        if (!QMetaObject::invokeMethod(control, "regionIndex", Q_RETURN_ARG(QVariant, index), Q_ARG(QVariant, token)))
            return -1;
        return index.toInt();
    };
    const int globalIndex = indexFor(QStringLiteral("GLOBAL"));
    const int index = indexFor(value.toVariant());
    QVERIFY(globalIndex >= 0 && index >= 0);
    QTRY_COMPARE(control->property("currentIndex").toInt(), globalIndex);
    QCOMPARE(control->property("count").toInt(), 4);
    QVERIFY(QMetaObject::invokeMethod(control, "activated", Q_ARG(int, index)));
    QTRY_COMPARE(fixture.backend.counts.value(QStringLiteral("UpdateCaptureSettings")), 1);
    QCOMPARE(fixture.backend.lastPayloads.value(QStringLiteral("UpdateCaptureSettings")),
             QJsonObject({{QStringLiteral("region_override"), value}}));
    QVERIFY(fixture.backend.release(QStringLiteral("UpdateCaptureSettings"),
        QJsonObject{{QStringLiteral("follow_game"), true}, {QStringLiteral("region_override"), value}}));
    QTRY_COMPARE(control->property("currentIndex").toInt(), index);
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("StartCaptureValidation")), 0);
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("StartCapture")), 0);
}

void SettingsPageTests::regionSettingFailureRestoresConfirmedValue()
{
    SettingsFixture fixture;
    fixture.backend.answers.insert(QStringLiteral("GetCaptureSettings"),
        QJsonObject{{QStringLiteral("follow_game"), true},
                    {QStringLiteral("region_override"), QJsonValue::Null}});
    fixture.backend.holdTypes.append(QStringLiteral("UpdateCaptureSettings"));
    fixture.controller.refreshCaptureSettings();
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    auto *control = fixture.item(QStringLiteral("captureRegionSettingControl"));
    auto *error = fixture.item(QStringLiteral("captureSettingsErrorText"));
    QVERIFY(control && error);
    QTRY_VERIFY(fixture.controller.captureSettingsLoaded());
    QVERIFY(QMetaObject::invokeMethod(control, "activated", Q_ARG(int, 1)));
    QTRY_COMPARE(fixture.backend.counts.value(QStringLiteral("UpdateCaptureSettings")), 1);
    QVERIFY(fixture.backend.finish(QStringLiteral("UpdateCaptureSettings"), false));
    QTRY_COMPARE(control->property("currentIndex").toInt(), 0);
    QTRY_VERIFY(error->isVisible());
    QVERIFY(!error->property("text").toString().isEmpty());
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("StartCaptureValidation")), 0);
}

void SettingsPageTests::regionSettingStaysDisabledDuringCaptureActivity_data()
{
    QTest::addColumn<QString>("activity");
    QTest::newRow("metadata evidence active") << QStringLiteral("validation");
    QTest::newRow("formal capture active") << QStringLiteral("capture");
    QTest::newRow("capture command pending") << QStringLiteral("command");
}

void SettingsPageTests::regionSettingStaysDisabledDuringCaptureActivity()
{
    QFETCH(QString, activity);
    SettingsFixture fixture;
    fixture.backend.answers.insert(QStringLiteral("GetCaptureSettings"),
        QJsonObject{{QStringLiteral("follow_game"), true},
                    {QStringLiteral("region_override"), QJsonValue::Null}});
    const QJsonObject capture{{QStringLiteral("state"), activity == QLatin1String("capture")
                                  ? QStringLiteral("RUNNING") : QStringLiteral("STOPPED")},
                             {QStringLiteral("ffxiv_running"), true},
                             {QStringLiteral("npcap_installed"), true},
                             {QStringLiteral("region"), QStringLiteral("CN")},
                             {QStringLiteral("profile_status"), QStringLiteral("VERIFIED")}};
    fixture.backend.answers.insert(QStringLiteral("GetStatus"),
                                    QJsonObject{{QStringLiteral("capture"), capture}});
    fixture.backend.answers.insert(QStringLiteral("GetCaptureValidationStatus"),
        QJsonObject{{QStringLiteral("available"), true},
                    {QStringLiteral("active"), activity == QLatin1String("validation")},
                    {QStringLiteral("state"), activity == QLatin1String("validation")
                         ? QStringLiteral("RECORDING") : QStringLiteral("IDLE")}});
    fixture.backend.answers.insert(QStringLiteral("GetProtocolProfileStatus"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("VERIFIED")}});
    fixture.backend.holdTypes.append(QStringLiteral("StartCapture"));
    fixture.controller.setMaintainerToolsVisible(true);
    fixture.controller.refreshCaptureSettings();
    fixture.controller.refreshStatus();
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QTRY_VERIFY(fixture.controller.captureSettingsLoaded());
    QTRY_COMPARE(fixture.controller.validationState(), activity == QLatin1String("validation")
                       ? QStringLiteral("RECORDING") : QStringLiteral("IDLE"));
    QTRY_COMPARE(fixture.controller.capturing(), activity == QLatin1String("capture"));
    if (activity == QLatin1String("command")) {
        QTRY_VERIFY(fixture.controller.captureActionEnabled());
        fixture.controller.toggleCapture();
        QTRY_VERIFY(fixture.controller.captureCommandBusy());
    }
    auto *control = fixture.item(QStringLiteral("captureRegionSettingControl"));
    QVERIFY(control);
    QTRY_VERIFY(!control->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(fixture.page(), "openRegionSettings"));
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    QVERIFY(window);
    QTest::qWait(50);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
        control->mapToScene(QPointF(control->width() / 2, control->height() / 2)).toPoint());
    auto *popup = control->property("popup").value<QObject *>();
    QVERIFY(popup);
    QVERIFY(!popup->property("visible").toBool());
    QCOMPARE(control->property("currentIndex").toInt(), 0);
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("UpdateCaptureSettings")), 0);
}

void SettingsPageTests::integrityButtonShowsTheCollectorsAnswer_data()
{
    const QString stamp = QStringLiteral("2026-09-16T12:34:56.000Z");
    QTest::addColumn<QJsonObject>("answer");
    QTest::addColumn<QString>("failure");
    QTest::addColumn<QString>("expected");
    QTest::addColumn<QString>("state");
    QTest::newRow("passed")
        << QJsonObject{{QStringLiteral("passed"), true}, {QStringLiteral("detail"), QStringLiteral("ok")},
                       {QStringLiteral("checked_at_utc"), stamp}}
        << QString()
        << QString::fromUtf8("数据完整性检查通过 · ") + mr::Formatters::localTime(stamp)
        << QStringLiteral("passed");
    QTest::newRow("failed")
        << QJsonObject{{QStringLiteral("passed"), false},
                       {QStringLiteral("detail"), QStringLiteral("row 3 missing from index idx_runs")},
                       {QStringLiteral("checked_at_utc"), stamp}}
        << QString()
        << QString::fromUtf8("数据完整性检查未通过：row 3 missing from index idx_runs")
        << QStringLiteral("failed");
    QTest::newRow("older-collector")
        << QJsonObject() << QString::fromLatin1(WorkflowBackend::kUnknownType)
        << QString::fromUtf8("当前后台服务不支持数据完整性检查，请更新软件后重试。") << QStringLiteral("unsupported");
    // Any other refusal is not an older Collector (review 2026-12-16 M11).
    QTest::newRow("refused")
        << QJsonObject() << QStringLiteral("ERR_BAD_REQUEST")
        << QString::fromUtf8("数据完整性检查未完成：fixture refusal") << QStringLiteral("error");
    QTest::newRow("busy")
        << QJsonObject() << QStringLiteral("ERR_DB_BUSY")
        << QString::fromUtf8("数据完整性检查未完成：fixture refusal") << QStringLiteral("error");
}

void SettingsPageTests::integrityButtonShowsTheCollectorsAnswer()
{
    QFETCH(QJsonObject, answer);
    QFETCH(QString, failure);
    QFETCH(QString, expected);
    QFETCH(QString, state);
    SettingsFixture fixture;
    const QString type = QStringLiteral("CheckDatabaseIntegrity");
    if (failure.isEmpty())
        fixture.backend.answers.insert(type, answer);
    else
        fixture.backend.failures.insert(type, failure);
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(fixture.selectTab(QStringLiteral("data")));

    QQuickItem *button = fixture.item(QStringLiteral("integrityCheckButton"));
    QQuickItem *line = fixture.item(QStringLiteral("integrityCheckResultText"));
    QVERIFY(button);
    QVERIFY(line);
    QVERIFY(button->isEnabled());
    QVERIFY(!line->isVisible());

    QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
    QCOMPARE(fixture.backend.counts.value(type), 1);
    QCOMPARE(fixture.backend.lastPayloads.value(type), QJsonObject());
    // The reply is queued: the button waits for it and cannot start a second check.
    QVERIFY(fixture.controller.integrityCheckRunning());
    QVERIFY(!button->isEnabled());
    fixture.controller.checkDatabaseIntegrity();
    QCOMPARE(fixture.backend.counts.value(type), 1);

    QTRY_VERIFY(!fixture.controller.integrityCheckRunning());
    QVERIFY(button->isEnabled());
    QVERIFY(line->isVisible());
    QCOMPARE(line->property("text").toString(), expected);
    QCOMPARE(fixture.controller.integrityCheckResult().value(QStringLiteral("state")).toString(), state);
    const QColor colour = line->property("color").value<QColor>();
    const QColor red = fixture.item(QStringLiteral("baselineErrorText"))->property("color").value<QColor>();
    QCOMPARE(colour == red, state == QLatin1String("failed"));
}

// 记录 on 设置 · 通用: the question is asked only when no clear arrived before the
// duty was left, and the 心得 prompt follows a clear, not only a confirmation.
void SettingsPageTests::theRecordSwitchesSayWhenTheyAct()
{
    SettingsFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QQuickItem *scene = qobject_cast<QQuickWindow *>(fixture.root.get())->contentItem();

    QQuickItem *ask = findWithProperty(scene, "label", QString::fromUtf8("结束后询问本次结果"));
    QVERIFY(ask);
    QCOMPARE(ask->property("description").toString(),
             QString::fromUtf8("未收到通关结算就离开副本时，软件会询问本次结果。关闭后可在总览的「待处理」中确认。"));

    QQuickItem *note = findWithProperty(scene, "label", QString::fromUtf8("通关后提醒记笔记"));
    QVERIFY(note);
    QCOMPARE(note->property("description").toString(),
             QString::fromUtf8("通关后按下方方式提醒；关闭提醒后仍可从历史记录补写。"));

    // The tray menu item is 「显示主窗口」 (TrayController); the switch names it as shown.
    QQuickItem *tray = findWithProperty(scene, "label", QString::fromUtf8("关闭时最小化到托盘"));
    QVERIFY(tray);
    QCOMPARE(tray->property("description").toString(),
             QString::fromUtf8("关闭窗口后仍在后台运行；可从托盘菜单选择「显示主窗口」或「退出」"));
}

MR_DESKTOP_TEST_SUITE(SettingsPage)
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
    SettingsPageTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "SettingsPageTests.moc"
