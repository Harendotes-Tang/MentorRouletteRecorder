#include "DesktopTestRunner.h"
#include "CollectorRefusalTestSupport.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "DutyCatalog.h"
#include "Formatters.h"
#include "GameNames.h"
#include "IBackend.h"
#include "JobCatalog.h"
#include "LanguageManager.h"
#include "RoleCatalog.h"
#include "StatsModels.h"

#include <QDir>
#include <QFile>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <QTimer>
#include <algorithm>
#include <limits>
#include <memory>
#include <tuple>
#include <utility>
#include "DungeonCompositionFixture.h"


namespace {
class DungeonCompositionTests : public QObject
{
    Q_OBJECT

private:
private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(QFile::exists(QStringLiteral(":/i18n/mentor_recorder_en.qm")));
        QVERIFY(mrtest::registerShippingQml());
    }

    void installedMainScenarioResourceMatchesBothCatalogues()
    {
        QFile resource(QStringLiteral(":/resources/statistics/main-scenario-membership.json"));
        QVERIFY(resource.open(QIODevice::ReadOnly));
        const QJsonObject membership = QJsonDocument::fromJson(resource.readAll()).object();
        QCOMPARE(membership.value(QStringLiteral("scope")).toString(), QStringLiteral("MENTOR_COMPLETIONS"));
        const auto members = membership.value(QStringLiteral("duties")).toArray();
        QCOMPARE(members.size(), 3);
        for (const char *region : {"cn", "global"}) {
            QFile source(QString::fromUtf8(MR_SOURCE_DIR) + QStringLiteral("/data/duties/")
                         + QString::fromLatin1(region) + QStringLiteral(".2026-09-04.json"));
            QVERIFY(source.open(QIODevice::ReadOnly));
            const auto catalogue = QJsonDocument::fromJson(source.readAll()).object()
                                       .value(QStringLiteral("duties")).toArray();
            for (const auto &member : members) {
                const QJsonObject record = member.toObject();
                const int id = record.value(QStringLiteral("content_id")).toInt();
                QJsonObject found;
                for (const auto &value : catalogue) {
                    if (value.toObject().value(QStringLiteral("content_id")).toInt() == id)
                        found = value.toObject();
                }
                QVERIFY(!found.isEmpty());
                const QString expected = record.value(QString::fromLatin1(qstrcmp(region, "cn") == 0
                                      ? "local_name" : "official_name")).toString();
                // The GLOBAL export uses sentence-case names; content IDs are the join key.
                QCOMPARE(found.value(QStringLiteral("localized_name")).toString().compare(expected, Qt::CaseInsensitive), 0);
            }
        }
    }

    void compositionsUseCompletionsAndPreserveUnknownIdentities()
    {
        StatisticsBackend backend;
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        model.reload();
        QTRY_COMPARE(model.rowCount(), 8);
        QCOMPARE(model.totalCompletedCount(), static_cast<qint64>(42));
        QVERIFY(model.totalAttemptCount() > model.totalCompletedCount());
        const auto categories = model.categoryBreakdown();
        const auto special = model.specialDutyBreakdown();
        QCOMPARE(total(categories), static_cast<qint64>(42));
        QCOMPARE(total(special), static_cast<qint64>(42));
        QCOMPARE(count(categories, "四人迷宫"), static_cast<qint64>(22));
        QCOMPARE(count(categories, "讨伐歼灭战"), static_cast<qint64>(9));
        QCOMPARE(count(categories, "行会令"), static_cast<qint64>(5));
        QCOMPARE(count(categories, "未识别"), static_cast<qint64>(6));
        QCOMPARE(count(special, "主线副本"), static_cast<qint64>(10));
        QCOMPARE(count(special, "行会令"), static_cast<qint64>(5));
        QCOMPARE(count(special, "其他副本"), static_cast<qint64>(10));
        QCOMPARE(count(special, "未识别"), static_cast<qint64>(17));
        QCOMPARE(bucket(special, QString::fromUtf8("主线副本")).value("share").toDouble(), 10.0 / 42.0);
        QCOMPARE(bucket(categories, QString::fromUtf8("大型任务")).value("completed_count").toLongLong(), static_cast<qint64>(0));
        QCOMPARE(bucket(categories, QString::fromUtf8("大型任务")).value("share").toDouble(), 0.0);
        // A type has one colour in both charts; 其他副本 is the quiet neutral.
        QCOMPARE(bucket(special, QString::fromUtf8("行会令")).value("color_token").toString(),
                 bucket(categories, QString::fromUtf8("行会令")).value("color_token").toString());
        QCOMPARE(bucket(special, QString::fromUtf8("主线副本")).value("color_token").toString(),
                 QStringLiteral("dutyMainScenario"));
        QCOMPARE(bucket(special, QString::fromUtf8("其他副本")).value("color_token").toString(),
                 QStringLiteral("dutyOther"));
        // What lists a segment's runs in 历史记录: its category, or for named special groups the
        // member duties that were cleared. With no 极神 among the trials the
        // category is exact for them too. 未识别 and 其他副本 name nothing a
        // filter can say, and neither does a segment nothing was cleared in.
        QCOMPARE(history(categories, "四人迷宫"), byCategory("四人迷宫"));
        QCOMPARE(history(categories, "讨伐歼灭战"), byCategory("讨伐歼灭战"));
        QCOMPARE(history(categories, "行会令"), byCategory("行会令"));
        QVERIFY(history(categories, "极神").isEmpty());
        QVERIFY(history(categories, "未识别").isEmpty());
        QCOMPARE(history(special, "主线副本"), byContent({15, 16, 830}));
        QCOMPARE(history(special, "行会令"), byContent({42}));
        QVERIFY(history(special, "其他副本").isEmpty());
        QVERIFY(history(special, "未识别").isEmpty());
    }

    void guildhestHistoryUsesTheSameIdentitiesAsTheSpecialChart()
    {
        StatisticsBackend backend;
        backend.rows = {duty(42, QStringLiteral("四人迷宫"), 3), duty(32, QStringLiteral("行会令"), 7),
                        duty(43, QStringLiteral("行会令"), 0)};
        mr::AppController app(&backend, nullptr);
        app.setRecordRegion(QStringLiteral("CN"));
        app.dungeons()->reload();
        QTRY_COMPARE(app.dungeons()->totalCompletedCount(), 10);
        const auto special = app.dungeons()->specialDutyBreakdown();
        QCOMPARE(count(special, "行会令"), 3);
        QCOMPARE(count(app.dungeons()->categoryBreakdown(), "行会令"), 7);
        QCOMPARE(history(app.dungeons()->categoryBreakdown(), "行会令"), byCategory("行会令"));
        app.showHistoryForCompletions(history(special, "行会令"));
        QCOMPARE(app.currentPage(), 1);
        const auto filter = app.historyFilter();
        QCOMPARE(filter.value("content_id").toList(), QVariantList{42});
        QCOMPARE(filter.value("result").toList(), QVariantList{QStringLiteral("COMPLETED")});
        QCOMPARE(filter.value("region").toString(), QStringLiteral("CN"));
        QVERIFY(!filter.contains("duty_category"));
    }

    void specialClassificationUsesCatalogueRatherThanMutableNamesOrRouletteIds()
    {
        StatisticsBackend backend;
        auto spoof = duty(1, QString::fromUtf8("行会令"), 7, 20,
                          QString::fromUtf8("究极神兵破坏作战"));
        spoof.insert(QStringLiteral("mentor_roulette_id"), 3);
        backend.rows = {spoof, duty(15, QJsonValue::Null, 5, 20, QStringLiteral("renamed"))};
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        model.reload();
        QTRY_COMPARE(model.rowCount(), 2);
        QCOMPARE(count(model.specialDutyBreakdown(), "主线副本"), static_cast<qint64>(5));
        QCOMPARE(count(model.specialDutyBreakdown(), "行会令"), static_cast<qint64>(0));
        QCOMPARE(count(model.specialDutyBreakdown(), "其他副本"), static_cast<qint64>(7));
        // Category composition preserves the backend's corrected category, while
        // a missing category falls back to the installed catalogue.
        QCOMPARE(count(model.categoryBreakdown(), "四人迷宫"), static_cast<qint64>(5));
        QCOMPARE(count(model.categoryBreakdown(), "行会令"), static_cast<qint64>(7));
    }

    void specialClassificationLooksEachRowUpInItsOwnRegion()
    {
        // Content 1029 is in the TC catalogue only: a TC record of it is a known
        // duty in both pies, never 未识别 because the CN catalogue lacks it.
        StatisticsBackend backend;
        auto tc = duty(1029, QJsonValue::Null, 4, 10);
        tc.insert(QStringLiteral("region"), QStringLiteral("TC"));
        backend.rows = {tc};
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        model.reload();
        QTRY_COMPARE(model.rowCount(), 1);
        QCOMPARE(count(model.categoryBreakdown(), "讨伐歼灭战"), static_cast<qint64>(4));
        QCOMPARE(count(model.specialDutyBreakdown(), "其他副本"), static_cast<qint64>(4));
        QCOMPARE(count(model.specialDutyBreakdown(), "未识别"), static_cast<qint64>(0));
    }

    void extremeTrialsUseBundledIdentityWithoutChangingDifficultySelection()
    {
        const auto *catalogue = mr::DutyCatalog::shared();
        QVERIFY(!catalogue->isExtremeTrial(56)); // 伊弗利特讨伐战
        QVERIFY(catalogue->isExtremeTrial(63)); // 伊弗利特歼殛战
        QVERIFY(catalogue->isExtremeTrial(91)); // 圆桌骑士幻想歼灭战
        QVERIFY(catalogue->isExtremeTrial(846)); // 终极之战
        QVERIFY(!catalogue->isExtremeTrial(1118)); // 神龙幻巧战
        QVERIFY(!catalogue->isExtremeTrial(32)); // A known dungeon is not a trial.
        QVERIFY(!catalogue->isExtremeTrial(999999));
        QVERIFY(!catalogue->isExtremeTrial(QVariant()));
        QVERIFY(!catalogue->isExtremeTrial(QJsonValue(QJsonValue::Null).toVariant()));
        QVERIFY(!catalogue->isExtremeTrial(QString::fromUtf8("伊弗利特歼殛战")));
        QVERIFY(!catalogue->isExtremeTrial(QStringLiteral("63")));
        QVERIFY(!catalogue->isExtremeTrial(63.25));
        // Unreal remains in the existing 极 difficulty selector. Only the new
        // completion display classification excludes it.
        QCOMPARE(mr::DutyCatalog::difficultyForName(QString::fromUtf8("神龙幻巧战")), QString::fromUtf8("极"));
        QCOMPARE(catalogue->lookup(1118).value("difficulty").toString(), QString::fromUtf8("极"));
    }

    void globalExtremesAndSavageRaidsAreKnownByTheirEnglishNames()
    {
        // Audit 2026-11-26 I2-3: the Global catalogue names its duties in English, so 极神 was
        // always 0 there and the wizard's 极 / 零式 filters listed no Global duty.
        const auto *catalogue = mr::DutyCatalog::shared();
        const QString global = QStringLiteral("GLOBAL");
        QVERIFY(!catalogue->isExtremeTrial(56, global)); // the Bowl of Embers
        QVERIFY(catalogue->isExtremeTrial(63, global)); // the Bowl of Embers (Extreme)
        QVERIFY(catalogue->isExtremeTrial(846, global)); // the Minstrel's Ballad: Endsinger's Aria
        QVERIFY(!catalogue->isExtremeTrial(1118, global)); // Shinryu's Domain (Unreal)
        QCOMPARE(catalogue->lookup(63, global).value("difficulty").toString(), QString::fromUtf8("极"));
        QCOMPARE(catalogue->lookup(1118, global).value("difficulty").toString(), QString::fromUtf8("极"));
        QCOMPARE(catalogue->lookup(256, global).value("difficulty").toString(), QString::fromUtf8("零式"));
        QCOMPARE(catalogue->lookup(56, global).value("difficulty").toString(), QString::fromUtf8("普通"));
        QCOMPARE(mr::DutyCatalog::difficultyForName(QStringLiteral("the Unending Coil of Bahamut (Ultimate)")),
                 QString::fromUtf8("普通"));
    }

    void extremeCompositionCarvesOnlyTrialRowsAndPreservesRecordedCategories()
    {
        StatisticsBackend backend;
        const QString trials = QString::fromUtf8("讨伐歼灭战");
        const QString misleading = QString::fromUtf8("伊弗利特歼殛战");
        backend.rows = {duty(56, trials, 2), duty(63, trials, 3),
                        duty(91, QJsonValue::Null, 4), duty(1118, trials, 5),
                        duty(56, trials, 6, 100, misleading),
                        duty(999999, trials, 7, 100, misleading),
                        duty(QJsonValue::Null, trials, 8, 100, misleading),
                        duty(QJsonValue::Null, QJsonValue::Null, 9, 100, misleading),
                        duty(32, trials, 10, 100, misleading),
                        // A supplied category remains authoritative: only
                        // completions already in the trial category are carved out.
                        duty(846, QString::fromUtf8("四人迷宫"), 11)};
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        model.reload();
        QTRY_COMPARE(model.rowCount(), 10);
        const auto categories = model.categoryBreakdown();
        QCOMPARE(model.totalCompletedCount(), static_cast<qint64>(65));
        QCOMPARE(total(categories), model.totalCompletedCount());
        QCOMPARE(count(categories, "极神"), static_cast<qint64>(7));
        QCOMPARE(count(categories, "讨伐歼灭战"), static_cast<qint64>(38));
        QCOMPARE(count(categories, "四人迷宫"), static_cast<qint64>(11));
        QCOMPARE(count(categories, "未识别"), static_cast<qint64>(9));
        const auto extreme = bucket(categories, QString::fromUtf8("极神"));
        QCOMPARE(extreme.value("share").toDouble(), 7.0 / 65.0);
        QVERIFY(!extreme.value("is_unknown").toBool());
        QCOMPARE(extreme.value("color_token").toString(), QStringLiteral("dutyExtreme"));
        const QStringList ordinary{QString::fromUtf8("四人迷宫"), trials, QString::fromUtf8("大型任务"),
                                   QString::fromUtf8("团队任务"), QString::fromUtf8("行会令")};
        const QStringList tokens{QStringLiteral("dutyDungeon"), QStringLiteral("dutyTrial"),
                                 QStringLiteral("dutyAlliance"), QStringLiteral("dutyRaid"),
                                 QStringLiteral("dutyGuild")};
        for (qsizetype i = 0; i < ordinary.size(); ++i)
            QCOMPARE(bucket(categories, ordinary.at(i)).value("color_token").toString(), tokens.at(i));
        // 极神 is listed by its duties. One trial row here has no number, so the
        // other trials can only be named by the category, 极神 included.
        QCOMPARE(history(categories, "极神"), byContent({63, 91}));
        QCOMPARE(history(categories, "讨伐歼灭战"), byCategory("讨伐歼灭战"));
        // With every trial numbered, the rest are listed by duty as well, and the
        // two lists share nothing. A duty nobody cleared is in neither.
        StatisticsBackend numberedBackend;
        numberedBackend.rows = {duty(56, trials, 2), duty(63, trials, 3), duty(1118, trials, 5),
                                duty(57, trials, 0), duty(64, trials, 0)};
        mr::DungeonStatsModel numbered;
        numbered.setBackend(&numberedBackend);
        numbered.reload();
        QTRY_COMPARE(numbered.rowCount(), 5);
        QCOMPARE(history(numbered.categoryBreakdown(), "极神"), byContent({63}));
        QCOMPARE(history(numbered.categoryBreakdown(), "讨伐歼灭战"), byContent({56, 1118}));
        const auto published = model.topRows(0);
        for (qsizetype i = 0; i < published.size(); ++i) {
            const auto source = backend.rows.at(i).toObject();
            const auto row = published.at(i).toMap();
            QCOMPARE(row.value("content_id"), source.value("content_id").toVariant());
            QCOMPARE(row.value("duty_category"), source.value("duty_category").toVariant());
            QCOMPARE(row.value("duty_name").toString(), source.value("duty_name").toString());
        }
    }

    void extremeCompositionSurvivesTopNAndTranslationWithoutAnotherRead()
    {
        mr::LanguageManager language(nullptr);
        language.initialize(QStringLiteral("zh-CN"));
        StatisticsBackend backend;
        backend.rows = {duty(56, QString::fromUtf8("讨伐歼灭战"), 2),
                        duty(63, QString::fromUtf8("讨伐歼灭战"), 3),
                        duty(1118, QString::fromUtf8("讨伐歼灭战"), 5),
                        duty(QJsonValue::Null, QJsonValue::Null, 7)};
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        model.reload();
        QTRY_COMPARE(model.rowCount(), 4);
        const auto chinese = model.categoryBreakdown();
        QCOMPARE(count(chinese, "极神"), static_cast<qint64>(3));
        for (const int limit : {1, 5, 0}) {
            QCOMPARE(model.topRows(limit).size(), limit == 1 ? 1 : 4);
            QCOMPARE(model.categoryBreakdown(), chinese);
        }
        const int requests = backend.requests;
        language.setLanguage(QStringLiteral("en"));
        const auto english = model.categoryBreakdown();
        QCOMPARE(count(english, "Extreme Trials"), static_cast<qint64>(3));
        QCOMPARE(total(english), static_cast<qint64>(17));
        QCOMPARE(english.size(), chinese.size());
        for (qsizetype i = 0; i < chinese.size(); ++i) {
            auto before = chinese.at(i).toMap();
            auto after = english.at(i).toMap();
            before.remove(QStringLiteral("label"));
            after.remove(QStringLiteral("label"));
            QCOMPARE(after, before);
        }
        QCOMPARE(backend.requests, requests);
        language.setLanguage(QStringLiteral("zh-CN"));
        QCOMPARE(model.categoryBreakdown(), chinese);
    }

    void allPagesAndTailUnknownCompletionsSurviveTopN()
    {
        StatisticsBackend backend;
        backend.rows = {};
        for (int i = 0; i < 401; ++i)
            backend.rows.append(duty(5000 + i, QString::fromUtf8("四人迷宫"), 1));
        backend.rows.append(duty(830, QString::fromUtf8("讨伐歼灭战"), 99));
        backend.rows.append(duty(QJsonValue::Null, QJsonValue::Null, 30));
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        QSignalSpy published(&model, &mr::StatsRowsModel::countChanged);
        model.reload();
        QTRY_COMPARE(model.rowCount(), 403);
        QCOMPARE(backend.requests, 3);
        QCOMPARE(published.count(), 1);
        QCOMPARE(model.topRows(10).size(), 10);
        QCOMPARE(model.topRows(20).size(), 20);
        QCOMPARE(model.topRows(0).size(), 403);
        QCOMPARE(model.totalCompletedCount(), static_cast<qint64>(530));
        QCOMPARE(total(model.categoryBreakdown()), static_cast<qint64>(530));
        QCOMPARE(count(model.categoryBreakdown(), "未识别"), static_cast<qint64>(30));
        QCOMPARE(count(model.specialDutyBreakdown(), "主线副本"), static_cast<qint64>(99));
    }

    void emptyTotalsKeepZeroBucketsAndUndefinedShares()
    {
        StatisticsBackend backend;
        backend.rows = {};
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        model.reload();
        QTRY_VERIFY(!model.isLoading());
        QCOMPARE(model.totalCompletedCount(), static_cast<qint64>(0));
        QCOMPARE(model.specialDutyBreakdown().size(), 4);
        QCOMPARE(model.categoryBreakdown().size(), 7);
        QVERIFY(!bucket(model.categoryBreakdown(), QString::fromUtf8("极神")).isEmpty());
        QVERIFY(!bucket(model.categoryBreakdown(), QString::fromUtf8("未识别")).isEmpty());
        for (const auto &group : {model.categoryBreakdown(), model.specialDutyBreakdown()}) {
            for (const QVariant &value : group) {
                QCOMPARE(value.toMap().value("completed_count").toLongLong(), static_cast<qint64>(0));
                QVERIFY(value.toMap().value("share").isNull());
            }
        }
        backend.rows = {duty(63, QString::fromUtf8("讨伐歼灭战"), 0),
                        duty(56, QString::fromUtf8("讨伐歼灭战"), 1)};
        model.reload();
        QTRY_COMPARE(model.totalCompletedCount(), static_cast<qint64>(1));
        const auto extreme = bucket(model.categoryBreakdown(), QString::fromUtf8("极神"));
        QCOMPARE(extreme.value("completed_count").toLongLong(), static_cast<qint64>(0));
        QCOMPARE(extreme.value("share").toDouble(), 0.0);
        QVERIFY(!extreme.value("is_unknown").toBool());
    }

    void aggregateDoesNotOverflowIndividualInt32Counts()
    {
        StatisticsBackend backend;
        backend.rows = {duty(15, QString::fromUtf8("四人迷宫"), std::numeric_limits<int>::max()),
                        duty(16, QString::fromUtf8("四人迷宫"), std::numeric_limits<int>::max())};
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        model.reload();
        QTRY_COMPARE(model.rowCount(), 2);
        const qint64 expected = static_cast<qint64>(std::numeric_limits<int>::max()) * 2;
        QCOMPARE(model.totalCompletedCount(), expected);
        QCOMPARE(count(model.categoryBreakdown(), "四人迷宫"), expected);
        QCOMPARE(count(model.specialDutyBreakdown(), "主线副本"), expected);
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(DungeonComposition)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
#ifdef Q_OS_WIN
    // Offscreen Qt does not enumerate the Windows CJK fallback fonts reliably.
    // Register the real system fonts, as the production screenshot harness does.
    const QString windowsDir = qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows"));
    QStringList cjkFamilies;
    for (const char *file : {"Fonts/msyh.ttc", "Fonts/simhei.ttf", "Fonts/simsun.ttc", "Fonts/consola.ttf"}) {
        const int fontId = QFontDatabase::addApplicationFont(
            QDir(windowsDir).filePath(QString::fromLatin1(file)));
        if (fontId >= 0 && cjkFamilies.isEmpty() && QByteArray(file).contains("msyh"))
            cjkFamilies = QFontDatabase::applicationFontFamilies(fontId);
    }
    QFont::insertSubstitutions(QStringLiteral("Noto Serif SC"),
                              {QStringLiteral("SimSun"), QStringLiteral("NSimSun")});
    if (!cjkFamilies.isEmpty()) {
        QFont font = QGuiApplication::font();
        font.setFamilies(cjkFamilies);
        QGuiApplication::setFont(font);
    }
#endif
    DungeonCompositionTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DungeonCompositionTests.moc"
