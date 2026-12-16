#include "RunCompletionCoordinator.h"
#include "UtcTimestamp.h"

#include <QCoreApplication>
#include <QSignalSpy>
#include <QStringList>
#include <QTest>

#include <memory>
#include <utility>

namespace {
QJsonObject completedRun(const QString &id = QStringLiteral("run-one"))
{
    return {{QStringLiteral("run_id"), id},
            {QStringLiteral("result"), QStringLiteral("COMPLETED")},
            {QStringLiteral("ended_at_utc"), QStringLiteral("2026-10-23T10:00:00Z")}};
}

struct Harness
{
    QStringList calls;
    QString database = QStringLiteral("database-one");
    bool verified = true;
    bool reflectionEnabled = true;
    bool resultEnabled = true;
    bool synchronous = false;
    bool statisticsOk = true;
    QList<mr::RunCompletionCoordinator::DashboardDone> waiting;

    mr::RunCompletionCoordinator::Hooks hooks()
    {
        return {
            .refreshHistory = [this] { calls << QStringLiteral("history"); },
            .refreshCurrentRun = [this] { calls << QStringLiteral("current"); },
            .refreshReflections = [this] { calls << QStringLiteral("reflections"); },
            .refreshRecovery = [this] { calls << QStringLiteral("recovery"); },
            .adoptRunRevision = [this](const QJsonObject &) { calls << QStringLiteral("revision"); },
            .requestDashboard = [this](mr::RunCompletionCoordinator::DashboardDone done) {
                calls << QStringLiteral("statistics");
                if (synchronous) {
                    if (done) done(statisticsOk);
                } else if (done) {
                    waiting.append(std::move(done));
                }
            },
            .databaseKey = [this] { return database; },
            .identityVerified = [this] { return verified; },
            .reflectionPromptEnabled = [this] { return reflectionEnabled; },
            .resultPromptEnabled = [this] { return resultEnabled; },
            .offerRecovery = [this](const QVariantMap &, const QString &kind) { calls << kind + QStringLiteral("-offer"); },
        };
    }
};

QDateTime cutoff()
{
    return QDateTime::fromString(QStringLiteral("2026-10-23T09:00:00Z"), Qt::ISODate);
}
} // namespace

namespace {

class RunCompletionCoordinatorTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void regionalSpeechReadKeepsTheSelectedDashboardFresh();
    void completionPreservesPromptBeforeStatisticsAndSpeech_data();
    void completionPreservesPromptBeforeStatisticsAndSpeech();
    void lateStatisticsIgnoreChangedContext_data();
    void lateStatisticsIgnoreChangedContext();
    void firstDatabaseIdentityKeepsPendingCompletion();
    void changedDatabaseDiscardsPendingStatistics();
    void deletingOwnerDiscardsPendingStatistics();
    void deletingCoordinatorDuringRefreshStopsTheFlow();
    void promptListenerCanInvalidateCompletionBeforeStatistics();
    void stateChangeReadsStatisticsWithoutTerminalSpeech();
    void terminalStateWithoutRowStillRefreshes();
    void pendingReadsNeverCombinePromptsOrSpeechAcrossRuns();
    void pendingRefreshStopsWhenItsDatabaseChanges();
    void promptsWaitForAcknowledgmentAndRespectResultDialog();
    void unverifiedIdentityPersistsWithoutOpeningPrompt();
    void replayAndRepeatedCompletionDoNotSpeakAgain();
    void scopeResetDropsOldDeferredPrompt();
    void manualCompletionNeverOffersReflectionWork();
    void wireTimestampsPreserveTimezoneMeaning();
    void wireTimestampsRejectNonStringJson();
};

} // namespace

void RunCompletionCoordinatorTests::wireTimestampsPreserveTimezoneMeaning()
{
    const QDateTime utc(QDate(2026, 11, 9), QTime(2, 3, 4, 123), QTimeZone::UTC);
    QCOMPARE(mr::parseUtcTimestamp(QStringLiteral("2026-11-09T02:03:04.123")), utc);
    QCOMPARE(mr::parseUtcTimestamp(QStringLiteral("2026-11-09T02:03:04.123Z")), utc);
    const QDateTime offset = mr::parseUtcTimestamp(QStringLiteral("2026-11-09T10:03:04.123+08:00"));
    QCOMPARE(offset.toUTC(), utc);
    QCOMPARE(offset.offsetFromUtc(), 8 * 60 * 60);
    QCOMPARE(mr::parseUtcTimestamp(QStringLiteral("2026-11-09T02:03:04")).timeSpec(), Qt::UTC);
    QVERIFY(!mr::parseUtcTimestamp(QStringLiteral("invalid")).isValid());
    QVERIFY(!mr::parseUtcTimestamp(QString()).isValid());
}

void RunCompletionCoordinatorTests::wireTimestampsRejectNonStringJson()
{
    for (const QJsonValue &value : {QJsonValue(), QJsonValue(true), QJsonValue(20261109)})
        QVERIFY(!mr::parseUtcTimestamp(value).isValid());
    QCOMPARE(mr::parseUtcTimestamp(QJsonValue(QStringLiteral("2026-11-09T02:03:04Z"))),
             mr::parseUtcTimestamp(QStringLiteral("2026-11-09T02:03:04Z")));
}

void RunCompletionCoordinatorTests::manualCompletionNeverOffersReflectionWork()
{
    Harness harness;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    QSignalSpy prompts(&coordinator, &mr::RunCompletionCoordinator::reflectionPromptRequested);
    auto manual = completedRun();
    manual.insert(QStringLiteral("manually_created"), true);
    coordinator.offerReflection(manual);
    coordinator.stateChanged(QStringLiteral("COMPLETED"), manual);
    coordinator.runChanged(QStringLiteral("COMPLETED"), manual, false);
    QCOMPARE(prompts.count(), 0);
    QVERIFY(!harness.calls.contains(QStringLiteral("reflection-offer")));
    coordinator.offerReflection(completedRun(QStringLiteral("automatic")));
    QCOMPARE(prompts.count(), 1);
    QVERIFY(harness.calls.contains(QStringLiteral("reflection-offer")));
}

void RunCompletionCoordinatorTests::regionalSpeechReadKeepsTheSelectedDashboardFresh()
{
    Harness harness;
    auto hooks = harness.hooks();
    mr::RunCompletionCoordinator::DashboardDone regionalDone;
    QString requestedRegion;
    bool dashboardRefreshed = false;
    hooks.requestDashboard = [&](const mr::RunCompletionCoordinator::DashboardDone &done) {
        dashboardRefreshed = true;
        QVERIFY(!done); // Current-view data cannot authorize another region's spoken progress.
    };
    hooks.requestRegionalAchievement = [&](const QString &region, mr::RunCompletionCoordinator::DashboardDone done) {
        QVERIFY(dashboardRefreshed);
        requestedRegion = region;
        regionalDone = std::move(done);
    };
    mr::RunCompletionCoordinator coordinator(std::move(hooks), nullptr, cutoff());
    QSignalSpy speech(&coordinator, &mr::RunCompletionCoordinator::announcementRequested);
    auto run = completedRun();
    run.insert(QStringLiteral("region"), QStringLiteral("TC"));
    coordinator.runChanged(QStringLiteral("COMPLETED"), run, true);
    QVERIFY(dashboardRefreshed);
    QCOMPARE(requestedRegion, QStringLiteral("TC"));
    QCOMPARE(speech.size(), 0);
    QVERIFY(regionalDone);
    regionalDone(true);
    QCOMPARE(speech.size(), 1);
    QVERIFY(speech.first().at(2).toBool());
}

void RunCompletionCoordinatorTests::completionPreservesPromptBeforeStatisticsAndSpeech_data()
{
    QTest::addColumn<bool>("synchronous");
    QTest::addColumn<bool>("ok");
    QTest::addColumn<bool>("unknownResult");
    for (const bool synchronous : {false, true})
        for (const bool ok : {false, true})
            for (const bool unknown : {false, true})
                QTest::newRow(qPrintable(QStringLiteral("%1-%2-%3").arg(synchronous).arg(ok).arg(unknown)))
                    << synchronous << ok << unknown;
}

void RunCompletionCoordinatorTests::completionPreservesPromptBeforeStatisticsAndSpeech()
{
    QFETCH(bool, synchronous);
    QFETCH(bool, ok);
    QFETCH(bool, unknownResult);
    Harness harness;
    harness.synchronous = synchronous;
    harness.statisticsOk = ok;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    connect(&coordinator, &mr::RunCompletionCoordinator::reflectionPromptRequested, this,
            [&harness] { harness.calls << QStringLiteral("reflection-prompt"); });
    connect(&coordinator, &mr::RunCompletionCoordinator::resultConfirmationRequested, this,
            [&harness] { harness.calls << QStringLiteral("result-prompt"); });
    connect(&coordinator, &mr::RunCompletionCoordinator::announcementRequested, this,
            [&harness] { harness.calls << QStringLiteral("speech"); });
    QSignalSpy speech(&coordinator, &mr::RunCompletionCoordinator::announcementRequested);
    auto run = completedRun();
    const QString state = unknownResult ? QStringLiteral("UNKNOWN_FINAL_STATE") : QStringLiteral("COMPLETED");
    if (unknownResult) {
        run.insert(QStringLiteral("result"), QStringLiteral("UNKNOWN"));
        run.insert(QStringLiteral("pending_review"), true);
    }
    coordinator.runChanged(state, run, true);
    const QString promptKind = unknownResult ? QStringLiteral("result") : QStringLiteral("reflection");
    QStringList expected{QStringLiteral("history"), QStringLiteral("current"), QStringLiteral("reflections"),
                         QStringLiteral("recovery"), QStringLiteral("revision"), promptKind + QStringLiteral("-offer"),
                         promptKind + QStringLiteral("-prompt"), QStringLiteral("statistics")};
    if (!synchronous) {
        QCOMPARE(harness.calls, expected);
        QCOMPARE(speech.count(), 0);
        QCOMPARE(harness.waiting.size(), 1);
        harness.waiting.takeFirst()(ok);
    }
    expected << QStringLiteral("speech");
    QCOMPARE(harness.calls, expected);
    QCOMPARE(speech.count(), 1);
    QCOMPARE(speech.first().at(0).toString(), state);
    QCOMPARE(speech.first().at(1).toJsonObject(), run);
    QCOMPARE(speech.first().at(2).toBool(), ok);
    // A read that failed on the live connection may still speak the earlier snapshot.
    QVERIFY(speech.first().at(3).toBool());
}

void RunCompletionCoordinatorTests::lateStatisticsIgnoreChangedContext_data()
{
    QTest::addColumn<bool>("resetPrompts");
    QTest::newRow("connection-changed") << false;
    QTest::newRow("database-switched-away-and-back") << true;
}

/// Late numbers never speak for another database. A connection that dropped
/// and came back to the same one still gets the terminal line, without numbers:
/// the replayed run_finished is deduplicated and would not speak it again
/// (audit 2026-12-02, I1-4).
void RunCompletionCoordinatorTests::lateStatisticsIgnoreChangedContext()
{
    QFETCH(bool, resetPrompts);
    Harness harness;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    QSignalSpy speech(&coordinator, &mr::RunCompletionCoordinator::announcementRequested);
    coordinator.runChanged(QStringLiteral("COMPLETED"), completedRun(), true);
    const auto original = coordinator.captureContext();
    coordinator.invalidateContext(resetPrompts);
    QVERIFY(!coordinator.isCurrentContext(original));
    if (resetPrompts)
        harness.database = QStringLiteral("database-two");
    coordinator.invalidateContext(resetPrompts);
    // cppcheck-suppress [unreadVariable, redundantAssignment] ; the coordinator's hooks read the harness
    harness.database = QStringLiteral("database-one");
    harness.waiting.takeFirst()(true);
    if (resetPrompts) {
        QCOMPARE(speech.count(), 0);
    } else {
        QCOMPARE(speech.count(), 1);
        QCOMPARE(speech.first().at(2).toBool(), false);
        // Nor the snapshot read before the run: it does not count the run just announced
        // (audit 2026-12-06, I1-1).
        QCOMPARE(speech.first().at(3).toBool(), false);
    }
}

void RunCompletionCoordinatorTests::firstDatabaseIdentityKeepsPendingCompletion()
{
    Harness harness;
    harness.database.clear();
    harness.verified = false;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    QSignalSpy speech(&coordinator, &mr::RunCompletionCoordinator::announcementRequested);
    coordinator.runChanged(QStringLiteral("COMPLETED"), completedRun(), true);
    // cppcheck-suppress unreadVariable ; the coordinator's hooks read the harness
    harness.database = QStringLiteral("database-one");
    harness.waiting.takeFirst()(false);
    QCOMPARE(speech.count(), 1);
    QCOMPARE(speech.first().at(2).toBool(), false);
}

void RunCompletionCoordinatorTests::changedDatabaseDiscardsPendingStatistics()
{
    Harness harness;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    QSignalSpy speech(&coordinator, &mr::RunCompletionCoordinator::announcementRequested);
    coordinator.runChanged(QStringLiteral("COMPLETED"), completedRun(), true);
    // The identity comparison also guards a replacement observed before its
    // owner has delivered the usual invalidation notification.
    // cppcheck-suppress unreadVariable ; the coordinator's hooks read the harness
    harness.database = QStringLiteral("database-two");
    harness.waiting.takeFirst()(true);
    QCOMPARE(speech.count(), 0);
}

void RunCompletionCoordinatorTests::deletingOwnerDiscardsPendingStatistics()
{
    Harness harness;
    const auto announcements = std::make_shared<int>(0);
    auto *owner = new QObject;
    auto *coordinator = new mr::RunCompletionCoordinator(harness.hooks(), owner, cutoff());
    connect(coordinator, &mr::RunCompletionCoordinator::announcementRequested, this,
            [announcements] { ++*announcements; });
    coordinator->runChanged(QStringLiteral("COMPLETED"), completedRun(), true);
    delete owner;
    harness.waiting.takeFirst()(true);
    QCOMPARE(*announcements, 0);
}

void RunCompletionCoordinatorTests::deletingCoordinatorDuringRefreshStopsTheFlow()
{
    Harness harness;
    auto hooks = harness.hooks();
    mr::RunCompletionCoordinator *coordinator = nullptr;
    hooks.refreshHistory = [&] {
        harness.calls << QStringLiteral("history");
        delete coordinator;
        coordinator = nullptr;
    };
    coordinator = new mr::RunCompletionCoordinator(std::move(hooks), nullptr, cutoff());
    coordinator->runChanged(QStringLiteral("COMPLETED"), completedRun(), true);
    QVERIFY(!coordinator);
    QCOMPARE(harness.calls, QStringList{QStringLiteral("history")});
}

void RunCompletionCoordinatorTests::promptListenerCanInvalidateCompletionBeforeStatistics()
{
    Harness harness;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    connect(&coordinator, &mr::RunCompletionCoordinator::resultConfirmationRequested, this,
            [&coordinator] { coordinator.invalidateContext(true); });
    auto run = completedRun();
    run.insert(QStringLiteral("result"), QStringLiteral("UNKNOWN"));
    run.insert(QStringLiteral("pending_review"), true);
    coordinator.runChanged(QStringLiteral("UNKNOWN_FINAL_STATE"), run, true);
    QVERIFY(!harness.calls.contains(QStringLiteral("statistics")));
    QVERIFY(harness.waiting.isEmpty());
}

void RunCompletionCoordinatorTests::stateChangeReadsStatisticsWithoutTerminalSpeech()
{
    Harness harness;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    QSignalSpy prompts(&coordinator, &mr::RunCompletionCoordinator::reflectionPromptRequested);
    QSignalSpy speech(&coordinator, &mr::RunCompletionCoordinator::announcementRequested);
    coordinator.stateChanged(QStringLiteral("COMPLETED"), completedRun());
    QCOMPARE(harness.calls, QStringList({QStringLiteral("statistics"), QStringLiteral("reflection-offer")}));
    QCOMPARE(prompts.count(), 1);
    QCOMPARE(speech.count(), 0);
    QVERIFY(harness.waiting.isEmpty());
}

void RunCompletionCoordinatorTests::terminalStateWithoutRowStillRefreshes()
{
    Harness harness;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    coordinator.deferTerminalRefresh();
    coordinator.stateChanged(QStringLiteral("COMPLETED"), {});
    QVERIFY(harness.calls.isEmpty());
    QTRY_COMPARE(harness.calls, QStringList({"current", "recovery", "statistics"}));
}

void RunCompletionCoordinatorTests::pendingReadsNeverCombinePromptsOrSpeechAcrossRuns()
{
    Harness harness;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    QSignalSpy prompts(&coordinator, &mr::RunCompletionCoordinator::reflectionPromptRequested);
    QSignalSpy speech(&coordinator, &mr::RunCompletionCoordinator::announcementRequested);
    for (const auto &id : {QStringLiteral("first"), QStringLiteral("second")}) {
        const auto run = completedRun(id);
        coordinator.runChanged({}, run, false);
        coordinator.runChanged(QStringLiteral("COMPLETED"), run, true);
    }
    QCOMPARE(harness.calls.count("revision"), 4);
    QCOMPARE(prompts.count(), 2);
    QCOMPARE(harness.waiting.size(), 2);
    harness.waiting.takeLast()(true);
    harness.waiting.takeFirst()(false);
    QCOMPARE(speech.count(), 2);
    QCOMPARE(speech.first().at(1).toJsonObject().value("run_id").toString(), QStringLiteral("second"));
    QCOMPARE(speech.last().at(1).toJsonObject().value("run_id").toString(), QStringLiteral("first"));
    QTRY_COMPARE(harness.calls.count("history"), 1);
    QCOMPARE(harness.calls.count("current"), 1);
    QCOMPARE(harness.calls.count("reflections"), 1);
    QCOMPARE(harness.calls.count("recovery"), 1);
}

void RunCompletionCoordinatorTests::pendingRefreshStopsWhenItsDatabaseChanges()
{
    Harness harness;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    coordinator.runChanged({}, completedRun(), false);
    const auto before = harness.calls;
    // cppcheck-suppress unreadVariable ; the coordinator's hooks read the harness
    harness.database = QStringLiteral("database-two");
    QTest::qWait(50);
    QCOMPARE(harness.calls, before);
}

void RunCompletionCoordinatorTests::promptsWaitForAcknowledgmentAndRespectResultDialog()
{
    Harness harness;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    QSignalSpy results(&coordinator, &mr::RunCompletionCoordinator::resultConfirmationRequested);
    QSignalSpy reflections(&coordinator, &mr::RunCompletionCoordinator::reflectionPromptRequested);
    auto pending = completedRun(QStringLiteral("pending"));
    pending.insert(QStringLiteral("pending_review"), true);
    coordinator.offerResult(QStringLiteral("UNKNOWN_FINAL_STATE"), pending);
    QCOMPARE(results.count(), 1);
    coordinator.resultConfirmationShown(QStringLiteral("pending"));
    coordinator.offerReflection(completedRun(QStringLiteral("reflection")));
    QCOMPARE(reflections.count(), 0);
    coordinator.resultConfirmationClosed();
    coordinator.reflectionPromptClosed();
    QCOMPARE(reflections.count(), 1);
    coordinator.reflectionPromptShown(QStringLiteral("reflection"));
    coordinator.offerReflection(completedRun(QStringLiteral("reflection")));
    QCOMPARE(reflections.count(), 1);
    coordinator.offerReflection(completedRun(QStringLiteral("next")));
    coordinator.reflectionPromptClosed();
    QCOMPARE(reflections.count(), 2);
    QCOMPARE(reflections.last().at(0).toMap().value(QStringLiteral("run_id")).toString(), QStringLiteral("next"));
}

void RunCompletionCoordinatorTests::unverifiedIdentityPersistsWithoutOpeningPrompt()
{
    Harness harness;
    harness.verified = false;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    QSignalSpy prompts(&coordinator, &mr::RunCompletionCoordinator::reflectionPromptRequested);
    coordinator.offerReflection(completedRun());
    QCOMPARE(harness.calls, QStringList{QStringLiteral("reflection-offer")});
    QCOMPARE(prompts.count(), 0);
    // cppcheck-suppress unreadVariable ; the coordinator's hooks read the harness
    harness.verified = true;
    coordinator.offerReflection(completedRun());
    QCOMPARE(prompts.count(), 1);
}

void RunCompletionCoordinatorTests::replayAndRepeatedCompletionDoNotSpeakAgain()
{
    Harness harness;
    harness.synchronous = true;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    QSignalSpy prompts(&coordinator, &mr::RunCompletionCoordinator::reflectionPromptRequested);
    QSignalSpy speech(&coordinator, &mr::RunCompletionCoordinator::announcementRequested);
    auto old = completedRun(QStringLiteral("old"));
    old.insert(QStringLiteral("ended_at_utc"), QStringLiteral("2026-10-23T08:00:00Z"));
    coordinator.runChanged(QStringLiteral("COMPLETED"), old, true);
    QCOMPARE(prompts.count(), 0);
    QCOMPARE(speech.count(), 0);
    coordinator.runChanged(QStringLiteral("COMPLETED"), completedRun(), true);
    coordinator.runChanged(QStringLiteral("COMPLETED"), completedRun(), true);
    QCOMPARE(prompts.count(), 1);
    QCOMPARE(speech.count(), 1);
}

void RunCompletionCoordinatorTests::scopeResetDropsOldDeferredPrompt()
{
    Harness harness;
    mr::RunCompletionCoordinator coordinator(harness.hooks(), nullptr, cutoff());
    QSignalSpy prompts(&coordinator, &mr::RunCompletionCoordinator::reflectionPromptRequested);
    connect(&coordinator, &mr::RunCompletionCoordinator::reflectionPromptRequested, this,
            [&coordinator](const QVariantMap &run) {
        coordinator.reflectionPromptDeferred(run.value(QStringLiteral("run_id")).toString());
    });
    coordinator.offerReflection(completedRun());
    coordinator.invalidateContext(true);
    QCoreApplication::processEvents();
    QCOMPARE(prompts.count(), 1);
    coordinator.offerReflection(completedRun());
    QCOMPARE(prompts.count(), 2);
}

QTEST_GUILESS_MAIN(RunCompletionCoordinatorTests)
#include "RunCompletionCoordinatorTests.moc"
