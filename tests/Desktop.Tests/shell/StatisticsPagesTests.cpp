// 副本统计 and 职业统计 on source QML: a failed read is not shown as zero, and a row or chart segment
// opens only a history it can name - none for 未知 / 其他, every duty of a group or every job of a
// role otherwise, kept by the history page's chip. Split from HistoryPageTests.cpp.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "TestFonts.h"
#include "WorkflowSceneFixture.h"
#include "AppController.h"
#include "AppSettings.h"
#include "Formatters.h"
#include "JobCatalog.h"
#include "RoleCatalog.h"

#include <QGuiApplication>
#include <QJsonValue>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

#include <functional>
#include <memory>

namespace {

/// 副本统计 and 职业统计 side by side on one scripted backend.
struct StatsScene {
    mr::AppSettings settings;
    WorkflowBackend backend;
    mr::AppController controller{&backend, nullptr};
    mr::Formatters formatters;
    mr::JobCatalog jobs;
    mr::RoleCatalog roles;
    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QString errors;

    bool create()
    {
        auto *const context = engine.rootContext();
        context->setContextProperty(QStringLiteral("App"), &controller);
        context->setContextProperty(QStringLiteral("Fmt"), &formatters);
        context->setContextProperty(QStringLiteral("Jobs"), &jobs);
        context->setContextProperty(QStringLiteral("Roles"), &roles);
        context->setContextProperty(QStringLiteral("Settings"), &settings);
        context->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder
ApplicationWindow {
    width: 1280; height: 900; visible: true
    RowLayout {
        anchors.fill: parent
        DungeonsPage { objectName: "dungeons"; Layout.fillWidth: true; Layout.fillHeight: true }
        JobsPage { objectName: "jobs"; Layout.fillWidth: true; Layout.fillHeight: true }
    }
})", QUrl());
        root.reset(component.create());
        const auto componentErrors = component.errors();
        for (const auto &error : componentErrors)
            errors += error.toString() + QLatin1Char('\n');
        return root != nullptr;
    }

    QQuickItem *item(const QString &name) const
    {
        auto *scene = qobject_cast<QQuickWindow *>(root.get());
        return scene ? mrtest::findVisualItem(scene->contentItem(), name) : nullptr;
    }
    QStringList visibleTexts() const
    {
        QStringList texts;
        std::function<void(QQuickItem *)> walk = [&](QQuickItem *at) {
            if (!at || !at->isVisible())
                return;
            const QVariant text = at->property("text");
            if (text.isValid() && !text.toString().isEmpty())
                texts.append(text.toString());
            const auto children = at->childItems();
            for (auto *child : children)
                walk(child);
        };
        walk(qobject_cast<QQuickWindow *>(root.get())->contentItem());
        return texts;
    }
};

} // namespace

namespace {
class StatisticsPagesTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void statisticsLoadFailureIsNotShownAsZero();
    void aStatisticsRowWithoutIdentityDoesNotOpenAnUnfilteredHistory();
};
} // namespace

void StatisticsPagesTests::initTestCase()
{
    QVERIFY(mrtest::registerShippingQml());
}

// 审查 OD-3：统计读取失败不能显示成「0 个副本 · 0 次」或「未知职业 0 次」。
void StatisticsPagesTests::statisticsLoadFailureIsNotShownAsZero()
{
    StatsScene scene;
    QSignalSpy warnings(&scene.engine, &QQmlEngine::warnings);
    scene.backend.failures.insert(QStringLiteral("GetDungeonStats"), QStringLiteral("ERR_INTERNAL"));
    scene.backend.failures.insert(QStringLiteral("GetJobStats"), QStringLiteral("ERR_INTERNAL"));
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.controller.dungeons()->reload();
    scene.controller.jobs()->reload();
    QTRY_VERIFY(!scene.controller.dungeons()->loadError().isEmpty());
    QTRY_VERIFY(!scene.controller.jobs()->loadError().isEmpty());
    auto *dungeons = scene.item(QStringLiteral("dungeonsHeader"));
    auto *jobs = scene.item(QStringLiteral("jobsHeader"));
    QVERIFY(dungeons);
    QVERIFY(jobs);
    QVERIFY2(!dungeons->property("subtitle").toString().contains(QString::fromUtf8("0 个副本")),
             qPrintable(dungeons->property("subtitle").toString()));
    QVERIFY2(!jobs->property("subtitle").toString().contains(QString::fromUtf8("未知职业 0 次")),
             qPrintable(jobs->property("subtitle").toString()));
    const QString page = scene.visibleTexts().join(QLatin1Char('\n'));
    QVERIFY2(page.count(QString::fromUtf8("读取失败")) >= 2, qPrintable(page));
    QVERIFY(page.contains(QStringLiteral("fixture refusal")));

    scene.backend.failures.clear();
    scene.controller.dungeons()->reload();
    QTRY_VERIFY(scene.controller.dungeons()->loadError().isEmpty());
    QTRY_VERIFY(dungeons->property("subtitle").toString().contains(QString::fromUtf8("0 个副本")));
    QCOMPARE(warnings.count(), 0);
}

// 审查 OD-4 / OI-4 / OK-3：未知副本、未识别职业那一行没有可用的筛选键。契约表达
// 不了「为空」，下钻只会打开一份不加筛选的全部历史，与该行的数字对不上。这样的
// 行不跳转，只说明原因。
void StatisticsPagesTests::aStatisticsRowWithoutIdentityDoesNotOpenAnUnfilteredHistory()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    fixture.controller.navigate(2);
    const int page = fixture.controller.currentPage();
    const QVariantMap filter = fixture.controller.historyFilter();
    QSignalSpy filters(&fixture.controller, &mr::AppController::historyFilterChanged);

    fixture.controller.showHistoryForContent(QVariant());
    QCOMPARE(filters.count(), 0);
    QCOMPARE(fixture.controller.currentPage(), page);
    QCOMPARE(fixture.controller.historyFilter(), filter);
    QVERIFY(!fixture.controller.toastMessage().isEmpty());

    fixture.controller.navigate(3);
    fixture.controller.showHistoryForJob(QVariant());
    QCOMPARE(filters.count(), 0);
    QCOMPARE(fixture.controller.currentPage(), 3);
    QVERIFY(!fixture.controller.toastMessage().isEmpty());

    // A row with an identity still drills down.
    fixture.controller.showHistoryForJob(19);
    QCOMPARE(filters.count(), 1);
    QCOMPARE(fixture.controller.currentPage(), 1);

    // A chart segment that no filter can name (其他副本, 未识别) sends nothing
    // either. One that is a list of duties opens their completed runs, and the
    // 副本 chip keeps the whole list through a later edit until it is removed.
    fixture.controller.navigate(2);
    fixture.controller.showHistoryForCompletions({});
    QCOMPARE(filters.count(), 1);
    QCOMPARE(fixture.controller.currentPage(), 2);
    const QVariantList members{15, 16, 830};
    fixture.controller.showHistoryForCompletions({{QStringLiteral("content_id"), members}});
    QCOMPARE(fixture.controller.currentPage(), 1);
    QCOMPARE(fixture.controller.historyFilter().value(QStringLiteral("result")).toList(),
             QVariantList{QStringLiteral("COMPLETED")});
    auto *chip = fixture.history()->findChild<QObject *>(QStringLiteral("historyContentFilterChip"));
    QVERIFY(chip);
    QVERIFY(chip->property("visible").toBool());
    QVERIFY2(chip->property("text").toString().endsWith(QString::fromUtf8("等 3 个副本")),
             qPrintable(chip->property("text").toString()));
    QVERIFY(QMetaObject::invokeMethod(fixture.history(), "applyFilter"));
    QCOMPARE(QJsonValue::fromVariant(fixture.controller.historyFilter().value(QStringLiteral("content_id"))),
             QJsonValue::fromVariant(members));
    QCOMPARE(fixture.controller.historyFilter().value(QStringLiteral("result")).toList(),
             QVariantList{QStringLiteral("COMPLETED")});
    QVERIFY(QMetaObject::invokeMethod(chip, "removed"));
    QTRY_VERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("content_id")));
    QVERIFY(!chip->property("visible").toBool());
    QVERIFY(fixture.controller.historyFilter().contains(QStringLiteral("result")));

    // A role segment of 职业统计 is several jobs. The picker shows one job, so it
    // stays on 全部 and the chip names the role and keeps every job of it.
    fixture.controller.navigate(3);
    fixture.controller.showHistoryForJobs({});
    QCOMPARE(fixture.controller.currentPage(), 3);
    const QVariantList tanks{19, 21, 32};
    fixture.controller.showHistoryForJobs({{QStringLiteral("job_id"), tanks}});
    QCOMPARE(fixture.controller.currentPage(), 1);
    QVERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("result")));
    auto *jobs = fixture.history()->findChild<QObject *>(QStringLiteral("retainedJobFilterChip"));
    auto *picker = fixture.history()->findChild<QObject *>(QStringLiteral("historyJobFilter"));
    QVERIFY(jobs && picker);
    QVERIFY(jobs->property("visible").toBool());
    QCOMPARE(jobs->property("text").toString(), QString::fromUtf8("职能：坦克"));
    QCOMPARE(picker->property("currentIndex").toInt(), 0);
    QVERIFY(QMetaObject::invokeMethod(fixture.history(), "applyFilter"));
    QCOMPARE(QJsonValue::fromVariant(fixture.controller.historyFilter().value(QStringLiteral("job_id"))),
             QJsonValue::fromVariant(tanks));
    // Jobs of different roles are named by the first and a count.
    fixture.controller.showHistoryForJobs({{QStringLiteral("job_id"), QVariantList{19, 24}}});
    QVERIFY2(jobs->property("text").toString().endsWith(QString::fromUtf8("等 2 个职业")),
             qPrintable(jobs->property("text").toString()));
    QVERIFY(QMetaObject::invokeMethod(jobs, "removed"));
    QTRY_VERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("job_id")));
    QVERIFY(!jobs->property("visible").toBool());
}

MR_DESKTOP_TEST_SUITE(StatisticsPages)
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
    StatisticsPagesTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "StatisticsPagesTests.moc"
