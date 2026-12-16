#include "DesktopTestRunner.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "IBackend.h"
#include "RunListModel.h"
#include "TtsService.h"
#include <QDate>
#include <QGuiApplication>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {
class EventBackend final : public mr::IBackend
{
public:
    QHash<QString, int> calls;
    /// GetCurrentRun replies, for a test that answers them itself.
    QList<QPointer<mr::BackendReply>> currentRunReads;
    QList<QPointer<mr::BackendReply>> statusReads;
    QList<QPointer<mr::BackendReply>> subscriptions;
    QList<QPointer<mr::BackendReply>> reflectionReads;
    QStringList dashboardRegions;
    bool connected = true;
    QString backendName() const override { return QStringLiteral("mock"); }
    bool isConnected() const override { return connected; }
    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        ++calls[type];
        // Pending replies isolate event routing from asynchronous reply effects.
        auto *reply = new mr::BackendReply(QString::number(calls[type]), type, this);
        if (type == QLatin1String("GetCurrentRun"))
            currentRunReads.append(reply);
        else if (type == QLatin1String("GetStatus"))
            statusReads.append(reply);
        else if (type == QLatin1String("SubscribeLiveEvents"))
            subscriptions.append(reply);
        else if (type == QLatin1String("GetReflectionSummary"))
            reflectionReads.append(reply);
        else if (type == QLatin1String("GetDashboardStats"))
            dashboardRegions.append(payload.value("filter").toObject().value("region").toString());
        return reply;
    }
    void send(qint64 sequence, const QString &id = {})
    {
        Q_EMIT liveEvent({{"kind", "heartbeat"}, {"event_type", "Heartbeat"},
                         {"sequence", sequence}, {"event_id", id.isEmpty() ? QString::number(sequence) : id}});
    }
    void connection(bool value)
    {
        connected = value;
        Q_EMIT connectionChanged();
    }
};

class AppLiveEventTests final : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void subscriptionRefusalHasABoundedRetryEvenWhenStatusKeepsWorking()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        const auto healthy = app.collectorStatusText();
        for (int attempt = 1; attempt <= 3; ++attempt) {
            QTRY_COMPARE(backend.subscriptions.size(), attempt);
            backend.subscriptions.last()->fail("ERR_BAD_REQUEST", "refused");
            app.refreshStatus();
            backend.statusReads.last()->succeed({});
            QVERIFY(app.backendConnected());
        }
        QVERIFY(app.collectorStatusText().contains(QStringLiteral("实时通知")));
        QCOMPARE(app.toastMessage(), app.collectorStatusText());
        QTest::qWait(1700);
        QCOMPARE(backend.subscriptions.size(), 3);
        backend.send(1);
        QCOMPARE(app.collectorStatusText(), healthy);
    }

    void subscriptionRetryRecoversAndDoesNotCrossConnections()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        const auto healthy = app.collectorStatusText();
        QCOMPARE(backend.subscriptions.size(), 1);
        backend.subscriptions.last()->fail("ERR_DB_BUSY", "busy");
        QTRY_COMPARE(backend.subscriptions.size(), 2);
        backend.subscriptions.last()->succeed({{"heartbeat_interval_ms", 5000}});
        QCOMPARE(app.collectorStatusText(), healthy);
        backend.connection(false);
        backend.connection(true);
        QCOMPARE(backend.subscriptions.size(), 3);
        backend.subscriptions.last()->fail("ERR_DB_BUSY", "busy");
        backend.connection(false);
        backend.connection(true);
        QCOMPARE(backend.subscriptions.size(), 4);
        backend.subscriptions.last()->succeed({});
        QTest::qWait(700);
        QCOMPARE(backend.subscriptions.size(), 4);
        QCOMPARE(app.collectorStatusText(), healthy);
    }

    void subscriptionAckAloneCannotHideAStalledEventPump()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        const auto healthy = app.collectorStatusText();
        QCOMPARE(backend.subscriptions.size(), 1);
        backend.subscriptions.last()->succeed({{"heartbeat_interval_ms", 1000}});
        for (int attempt = 2; attempt <= 3; ++attempt) {
            Q_EMIT backend.liveEventsStalled();
            QCOMPARE(backend.subscriptions.size(), attempt);
            backend.subscriptions.last()->succeed({{"heartbeat_interval_ms", 1000}});
            app.refreshStatus();
            backend.statusReads.last()->succeed({});
            QVERIFY(app.collectorStatusText().contains(QStringLiteral("实时通知")));
            QVERIFY(app.backendConnected());
        }
        Q_EMIT backend.liveEventsStalled();
        QCOMPARE(backend.subscriptions.size(), 3);
        backend.send(1);
        QCOMPARE(app.collectorStatusText(), healthy);
        Q_EMIT backend.liveEventsStalled();
        QCOMPARE(backend.subscriptions.size(), 4);
        backend.subscriptions.last()->fail("ERR_BAD_REQUEST", "duplicate");
        backend.send(2);
        QTest::qWait(700);
        QCOMPARE(backend.subscriptions.size(), 4);
        QCOMPARE(app.collectorStatusText(), healthy);
    }

    void replayingTheSameRetainedEventDoesNotRenewTheSubscriptionBudget()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        const auto healthy = app.collectorStatusText();
        const QVariantMap retained{{"kind", "stats_invalidated"}, {"event_id", "retained"}, {"sequence", 1}};
        QCOMPARE(backend.subscriptions.size(), 1);
        backend.subscriptions.last()->succeed({});
        Q_EMIT backend.liveEvent(retained);
        for (int retry = 1; retry <= 3; ++retry) {
            Q_EMIT backend.liveEventsStalled();
            QCOMPARE(backend.subscriptions.size(), 1 + retry);
            backend.subscriptions.last()->succeed({});
            Q_EMIT backend.liveEvent(retained);
            QVERIFY(app.collectorStatusText().contains(QStringLiteral("实时通知")));
        }
        Q_EMIT backend.liveEventsStalled();
        QCOMPARE(backend.subscriptions.size(), 4);
        backend.send(2);
        QCOMPARE(app.collectorStatusText(), healthy);
        Q_EMIT backend.liveEventsStalled();
        QCOMPARE(backend.subscriptions.size(), 5);
    }

    void reconnectToAnotherDatabaseReplacesTheReflectionSummary()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        QVERIFY(!backend.statusReads.isEmpty());
        backend.statusReads.last()->succeed({{"database_path", "first.db"}});
        QCOMPARE(backend.reflectionReads.size(), 1); // first identity needs no extra read
        backend.reflectionReads.last()->succeed({{"total", 1}});
        QCOMPARE(app.reflectionSummary().value("total").toInt(), 1);

        backend.connection(false);
        backend.connection(true);
        QCOMPARE(backend.reflectionReads.size(), 2);
        const auto beforeIdentity = backend.reflectionReads.last();
        QSignalSpy changes(&app, &mr::AppController::reflectionsChanged);
        backend.statusReads.last()->succeed({{"database_path", "second.db"}});
        QCOMPARE(changes.count(), 1);
        QVERIFY(app.reflectionSummary().isEmpty());
        QCOMPARE(backend.reflectionReads.size(), 3);
        beforeIdentity->succeed({{"total", 7}});
        QVERIFY(app.reflectionSummary().isEmpty());
        backend.reflectionReads.last()->succeed({{"total", 2}});
        QCOMPARE(app.reflectionSummary().value("total").toInt(), 2);

        backend.connection(false);
        backend.connection(true);
        backend.statusReads.last()->succeed({{"database_path", "second.db"}});
        QCOMPARE(backend.reflectionReads.size(), 4); // reconnect to the same database
        backend.reflectionReads.last()->succeed({{"total", 3}});
        QCOMPARE(app.reflectionSummary().value("total").toInt(), 3);
    }

    void dailyBackupWaitsForFreshIdleAfterMatch()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        mr::AppSettings settings(directory.filePath(QStringLiteral("settings.ini")), nullptr);
        settings.setAutoBackup(true);
        EventBackend backend;
        mr::AppController app(&backend, &settings, nullptr, nullptr, mr::TtsService::EngineMode::None);
        // One day throughout: a run across midnight would otherwise see two (review R5 L8).
        app.setTodayForTest([] { return QDate(2026, 10, 3); });
        QVERIFY(!backend.currentRunReads.isEmpty());
        backend.currentRunReads.last()->succeed({{"state", "IDLE"}});
        Q_EMIT backend.liveEvent({{"kind", "run_state_changed"}, {"state", "MENTOR_MATCHED"}});
        app.runDailyBackupIfDue();
        QCOMPARE(backend.calls.value("BackupDatabase"), 0);
        backend.currentRunReads.last()->failTransport(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timed out"));
        app.runDailyBackupIfDue();
        QCOMPARE(backend.calls.value("BackupDatabase"), 0);
        app.refreshStatus();
        backend.currentRunReads.last()->succeed({{"state", "IDLE"}});
        QCOMPARE(backend.calls.value("BackupDatabase"), 1);
    }

    void terminalEventsShareReadsButKeepRevisionAndRegionalStatistics()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        app.setRecordRegion(QStringLiteral("CN"));
        app.selectRun({{"run_id", "one"}, {"revision", 1}});
        QSignalSpy reloads(app.runs(), &mr::RunListModel::reloadStarted);
        QSignalSpy revisions(&app, &mr::AppController::runRevisionChanged);
        backend.calls.clear();
        backend.dashboardRegions.clear();
        // The machine has already cleared its id. Only the row events carry the run.
        const QVariantMap run{{"run_id", "one"}, {"revision", 2}, {"region", "TC"},
                              {"result", "COMPLETED"}, {"ended_at_utc", "2026-10-01T00:00:00Z"}};
        Q_EMIT backend.liveEvent({{"kind", "run_state_changed"}, {"sequence", 1}, {"state", "COMPLETED"}});
        Q_EMIT backend.liveEvent({{"kind", "run_updated"}, {"sequence", 2}, {"run", run}});
        QCOMPARE(revisions.count(), 1);
        QCOMPARE(app.selectedRun().value("revision").toInt(), 2);
        Q_EMIT backend.liveEvent({{"kind", "run_finished"}, {"sequence", 3}, {"state", "COMPLETED"}, {"run", run}});
        QCOMPARE(backend.dashboardRegions, QStringList({"CN", "TC"}));
        Q_EMIT backend.liveEvent({{"kind", "stats_invalidated"}, {"sequence", 4}});
        QTest::qWait(50); // the fallback must not issue a second round
        QCOMPARE(backend.dashboardRegions, QStringList({"CN", "TC", "CN"}));
        QCOMPARE(reloads.count(), 1);
        QCOMPARE(backend.calls.value("GetCurrentRun"), 1);
        QCOMPARE(backend.calls.value("GetReflectionSummary"), 1);
        QCOMPARE(revisions.count(), 1);
        // An independent invalidation must always read again, even without another run event.
        Q_EMIT backend.liveEvent({{"kind", "stats_invalidated"}, {"sequence", 5}});
        QCOMPARE(reloads.count(), 2);
        QCOMPARE(backend.calls.value("GetReflectionSummary"), 2);
        QCOMPARE(backend.calls.value("GetCurrentRun"), 1);
    }

    void missingInvalidationStillRefreshesAndRejectsOlderReplies()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        QSignalSpy reloads(app.runs(), &mr::RunListModel::reloadStarted);
        QVERIFY(!backend.currentRunReads.isEmpty() && !backend.reflectionReads.isEmpty());
        const auto oldCurrent = backend.currentRunReads.last();
        const auto oldSummary = backend.reflectionReads.last();
        backend.calls.clear();
        const QVariantMap run{{"run_id", "one"}, {"ended_at_utc", "2026-10-01T00:00:00Z"}};
        Q_EMIT backend.liveEvent({{"kind", "run_updated"}, {"run", run}});
        oldCurrent->succeed({{"state", "ENTERED_DUTY"}});
        QCOMPARE(app.currentRunState(), QStringLiteral("IDLE"));
        QTRY_COMPARE(reloads.count(), 1);
        QCOMPARE(backend.calls.value("GetCurrentRun"), 1);
        QCOMPARE(backend.calls.value("GetReflectionSummary"), 1);
        QCOMPARE(backend.calls.value("GetDashboardStats"), 0);
        backend.reflectionReads.last()->succeed({{"total", 2}});
        oldSummary->succeed({{"total", 1}});
        QCOMPARE(app.reflectionSummary().value("total").toInt(), 2);
    }

    void reconnectReplacesPendingTerminalRefresh()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        Q_EMIT backend.liveEvent({{"kind", "run_state_changed"}, {"state", "UNKNOWN_FINAL_STATE"}});
        backend.connection(false);
        backend.connection(true);
        backend.calls.clear();
        QTest::qWait(50);
        QCOMPARE(backend.calls.value("GetCurrentRun"), 0);
        QCOMPARE(backend.calls.value("GetDashboardStats"), 0);
    }

    void contiguousHeartbeatsDoNotRefresh()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        const int before = backend.calls.value("GetDashboardStats");
        backend.send(20); // A late subscriber starts at an arbitrary sequence.
        backend.send(21);
        backend.send(22);
        QCoreApplication::processEvents();
        QCOMPARE(backend.calls.value("GetDashboardStats"), before);
    }

    void heartbeatGapResynchronizesLostStateAndCoalescesBursts()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        const auto before = backend.calls;
        backend.send(1);
        backend.send(4);
        backend.send(9);
        QCOMPARE(backend.calls.value("GetDashboardStats"), before.value("GetDashboardStats"));
        QTRY_COMPARE(backend.calls.value("GetDashboardStats"), before.value("GetDashboardStats") + 1);
        QVERIFY(backend.calls.value("GetCurrentRun") > before.value("GetCurrentRun"));
        QVERIFY(backend.calls.value("QueryRuns") > before.value("QueryRuns"));
        QVERIFY(backend.calls.value("GetDungeonStats") > before.value("GetDungeonStats"));
        QVERIFY(backend.calls.value("GetJobStats") > before.value("GetJobStats"));
        backend.send(12);
        QTRY_COMPARE(backend.calls.value("GetDashboardStats"), before.value("GetDashboardStats") + 2);
    }

    void regularEventGapAlsoResynchronizes()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        const int before = backend.calls.value("GetDashboardStats");
        backend.send(10);
        Q_EMIT backend.liveEvent({{"kind", "calibration_changed"}, {"event_id", "calibration"}, {"sequence", 13}});
        QTRY_COMPARE(backend.calls.value("GetDashboardStats"), before + 1);
    }

    void replayDoesNotRewindWatermarkOrCauseFalseGap()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        const int before = backend.calls.value("GetDashboardStats");
        const QVariantMap event{{"kind", "calibration_changed"}, {"event_id", "replayed"}, {"sequence", 10}};
        Q_EMIT backend.liveEvent(event);
        backend.send(11);
        backend.send(12);
        Q_EMIT backend.liveEvent(event);
        backend.send(13);
        QCoreApplication::processEvents();
        QCOMPARE(backend.calls.value("GetDashboardStats"), before);
    }

    void idleHeartbeatsDoNotEvictReplayableEventIdentities()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        const QVariantMap event{{"kind", "calibration_changed"}, {"event_id", "retained"}, {"sequence", 1}};
        Q_EMIT backend.liveEvent(event);
        for (int sequence = 2; sequence <= 300; ++sequence)
            backend.send(sequence);
        QCoreApplication::processEvents();
        const auto before = backend.calls;
        Q_EMIT backend.liveEvent(event);
        backend.send(301);
        QCoreApplication::processEvents();
        QCOMPARE(backend.calls, before);
    }

    void restartedCollectorStartsANewSequence()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        const int before = backend.calls.value("GetDashboardStats");
        backend.send(100, "old-process");
        backend.send(1, "new-process-1");
        backend.send(2, "new-process-2");
        QCoreApplication::processEvents();
        QCOMPARE(backend.calls.value("GetDashboardStats"), before);
        backend.send(4, "new-process-4");
        QTRY_COMPARE(backend.calls.value("GetDashboardStats"), before + 1);
    }

    void reconnectSupersedesQueuedResynchronization()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        backend.send(1);
        backend.send(4);
        backend.connection(false);
        backend.connection(true);
        const int afterReconnect = backend.calls.value("GetDashboardStats");
        QCoreApplication::processEvents();
        QCOMPARE(backend.calls.value("GetDashboardStats"), afterReconnect);
    }

    // A read that times out behind a long database request does not blank the
    // duty in progress; only a lost connection does (audit 2026-12-02, I1-3).
    void aFailedCurrentRunReadOnALivePipeKeepsTheRun()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        backend.connection(false);
        backend.connection(true);
        QVERIFY(!backend.currentRunReads.isEmpty() && backend.currentRunReads.constLast());
        backend.currentRunReads.constLast()->succeed({{QStringLiteral("state"), QStringLiteral("ENTERED_DUTY")}});
        QCOMPARE(app.currentRunState(), QStringLiteral("ENTERED_DUTY"));

        const qsizetype before = backend.currentRunReads.size();
        backend.send(1);
        backend.send(4); // a gap: everything is read again
        QTRY_VERIFY(backend.currentRunReads.size() > before);
        QVERIFY(backend.currentRunReads.constLast());
        backend.currentRunReads.constLast()->failTransport(QStringLiteral("ERR_INTERNAL"), QStringLiteral("timed out"));
        QCOMPARE(app.currentRunState(), QStringLiteral("ENTERED_DUTY"));

        backend.connection(false);
        QCOMPARE(app.currentRunState(), QStringLiteral("IDLE"));
    }

    // The pipe client reports every failed reconnect. Only the first one after a
    // connection clears what the window shows; the ones after it change nothing.
    void aReconnectThatFailsAgainClearsNothingMore()
    {
        EventBackend backend;
        mr::AppController app(&backend, nullptr, nullptr, nullptr, mr::TtsService::EngineMode::None);
        QSignalSpy status(&app, &mr::AppController::statusChanged);
        QSignalSpy run(&app, &mr::AppController::currentRunChanged);
        QSignalSpy settings(&app, &mr::AppController::captureSettingsChanged);
        QSignalSpy backendState(&app, &mr::AppController::backendChanged);
        backend.connection(false);
        const auto statusAfterDrop = status.count();
        const auto runAfterDrop = run.count();
        const auto settingsAfterDrop = settings.count();
        const auto backendAfterDrop = backendState.count();
        QVERIFY(statusAfterDrop >= 1 && runAfterDrop >= 1 && settingsAfterDrop >= 1);
        for (int attempt = 0; attempt < 3; ++attempt)
            backend.connection(false);
        QCOMPARE(status.count(), statusAfterDrop);
        QCOMPARE(run.count(), runAfterDrop);
        QCOMPARE(settings.count(), settingsAfterDrop);
        // Each attempt is still passed on: the service row and the Collector supervision count them.
        QCOMPARE(backendState.count(), backendAfterDrop + 3);

        // A connection in between makes the next drop clear the window again.
        backend.connection(true);
        status.clear();
        backend.connection(false);
        QVERIFY(status.count() >= 1);
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(AppLiveEvent)
{
    mrtest::disableCollectorLaunch();
    QGuiApplication app(argc, argv);
    AppLiveEventTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "AppLiveEventTests.moc"
