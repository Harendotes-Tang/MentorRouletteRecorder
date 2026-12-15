// The float's counted sentences pick their plural form from the count (qsTr("…%n…", "", n)), so
// English reads 「1 run」 and 「1 attempt」, never 「1 runs」 (review 2026-12-14, #39): the 待处理
// tip (OverlayData), the 副本统计 total (OverlayDutyStatsModule) and each 职业 column's tip
// (OverlayJobsModule). The scene is the statistics float's (StatisticsSceneFixture.h), as
// StatisticsOverlay's, which is past its size.
#include "DesktopTestRunner.h"
#include "StatisticsSceneFixture.h"
#include "TestCollectorGuard.h"
#include "BundledFonts.h"
#include "RecoveryController.h"
#include "StatisticsOverlayController.h"
#include "StatsModels.h"

#include <QApplication>
#include <QDateTime>
#include <QFont>
#include <QHash>
#include <QQuickStyle>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTest>
#include <QTranslator>

namespace {

// Translates nothing; remembers the count each text with a plural form was last asked for with
// (context|source -> n), so a test tells qsTr("…%n…", "", n) from a count joined with arg().
class PluralProbe final : public QTranslator
{
public:
    mutable QHash<QString, int> asked;
    bool isEmpty() const override { return false; }
    QString translate(const char *context, const char *source, const char *, int n) const override
    {
        if (n >= 0)
            asked.insert(QString::fromUtf8(context) + QLatin1Char('|') + QString::fromUtf8(source), n);
        return {};
    }
};

/// A run whose result the software could not tell: one more record 待处理.
QVariantMap unknownResultRun(int sequence)
{
    const QString now = QDateTime::currentDateTimeUtc().addSecs(1).toString(Qt::ISODateWithMs);
    const QString earlier = QDateTime::currentDateTimeUtc().addSecs(-1200).toString(Qt::ISODateWithMs);
    return {{QStringLiteral("run_id"), QStringLiteral("5f0cc3bd-3333-4444-8555-%1").arg(sequence, 12, 10, QLatin1Char('0'))},
            {QStringLiteral("revision"), 1}, {QStringLiteral("source"), QStringLiteral("AUTO_NETWORK")},
            {QStringLiteral("state"), QStringLiteral("UNKNOWN_FINAL_STATE")}, {QStringLiteral("result"), QStringLiteral("UNKNOWN")},
            {QStringLiteral("mentor_roulette_id"), 9}, {QStringLiteral("mentor_confirmed"), true}, {QStringLiteral("is_mentor"), true},
            {QStringLiteral("duty_name"), QStringLiteral("天狼星灯塔")}, {QStringLiteral("duty_category"), QStringLiteral("四人迷宫")},
            {QStringLiteral("job_id"), 24}, {QStringLiteral("job_name"), QStringLiteral("白魔法师")},
            {QStringLiteral("created_at_utc"), earlier}, {QStringLiteral("matched_at_utc"), earlier},
            {QStringLiteral("entered_at_utc"), earlier}, {QStringLiteral("ended_at_utc"), now},
            {QStringLiteral("duration_ms"), 965000}, {QStringLiteral("pending_review"), true},
            {QStringLiteral("soft_deleted"), false}};
}

class OverlayPluralTextTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        registerSceneQmlTypes();
    }

    void theFloatsCountsPickTheirPluralForm()
    {
        Scene scene;
        scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QVERIFY(scene.showFloating());
        QTRY_VERIFY(scene.app->recovery()->identityVerified());
        PluralProbe plurals;
        QCoreApplication::installTranslator(&plurals);
        const auto removePlurals = qScopeGuard([&plurals] { QCoreApplication::removeTranslator(&plurals); });
        scene.engine.retranslate();

        const QString pending = QString::fromUtf8("OverlayData|%n 条记录待处理，点击逐条处理");
        QTRY_COMPARE(plurals.asked.value(pending, -1), scene.app->recovery()->count());
        scene.app->recovery()->offer(unknownResultRun(1), QStringLiteral("result"));
        QTRY_COMPARE(plurals.asked.value(pending, -1), 1);
        scene.app->recovery()->offer(unknownResultRun(2), QStringLiteral("result"));
        QTRY_COMPARE(plurals.asked.value(pending, -1), 2);

        // 副本统计's total and a 职业 column's tip, with the attempts the float shows.
        const QString attempts = QString::fromUtf8("OverlayDutyStatsModule|通关 %1 · 尝试 %n · 通关率 %2");
        QTRY_VERIFY(plurals.asked.contains(attempts));
        QTRY_COMPARE(plurals.asked.value(attempts), scene.overlay()->dungeons()->totalAttemptCount());
        const QString job = QString::fromUtf8("OverlayJobsModule|%1 · 尝试 %n 次（%2）");
        QTRY_VERIFY(!qmlList(scene.item(QStringLiteral("floatingJobStatistics"))->property("columns")).isEmpty());
        QTRY_VERIFY(plurals.asked.contains(job));
        QStringList counts;
        const QVariantList columns = qmlList(scene.item(QStringLiteral("floatingJobStatistics"))->property("columns"));
        for (const QVariant &column : columns)
            counts << column.toMap().value(QStringLiteral("count")).toString();
        QVERIFY2(counts.contains(QString::number(plurals.asked.value(job))), qPrintable(counts.join(u',')));
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }
};

} // namespace

MR_DESKTOP_TEST_SUITE(OverlayPluralText)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    OverlayPluralTextTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "OverlayPluralTextTests.moc"
