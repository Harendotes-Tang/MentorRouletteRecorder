// ---------------------------------------------------------------------------
// 「匹配成功」 announced from run_state_changed: only a match the event says the
// server made is said, and a queue-inferred or unsourced match before it does not
// use up the line that match still has to say. The rest of the announcement routing
// is in TtsServiceTests. Nothing here makes a sound: the announcements go to Qt's
// silent mock speech engine, and are skipped where that plugin is missing.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "IBackend.h"
#include "TtsService.h"

#include <QDateTime>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <QTextToSpeech>
#include <QTimer>

namespace {

/// Answers every request on the next turn of the event loop, and passes on the live
/// events a test hands it.
class AnnouncementBackend final : public mr::IBackend
{
public:
    QString backendName() const override { return QStringLiteral("ipc"); }
    bool isConnected() const override { return true; }

    mr::BackendReply *request(const QString &messageType, const QJsonObject & = {}) override
    {
        auto *reply = new mr::BackendReply(QStringLiteral("test"), messageType, this);
        // An empty record list as the contract shapes it, so the recorded-region probe
        // does not count the read as failed and read again.
        const QJsonObject answer = messageType == QLatin1String("QueryRuns")
            ? QJsonObject{{QStringLiteral("items"), QJsonArray{}},
                          {QStringLiteral("page_info"), QJsonObject{{QStringLiteral("total"), 0}}}}
            : QJsonObject{};
        QTimer::singleShot(0, reply, [reply, answer] { reply->succeed(answer); });
        return reply;
    }

    void emitEvent(const QVariantMap &event) { Q_EMIT liveEvent(event); }
};

/// $defs/LiveEvent run_state_changed, published now, with an event_id and sequence of
/// its own as every event on the bus has. \a matchFromQueue is left out when invalid.
QVariantMap stateChanged(const QString &state, const QString &runId, const QVariant &matchFromQueue)
{
    static qint64 sequence = 0;
    ++sequence;
    QVariantMap event{
        {QStringLiteral("event_id"), QStringLiteral("22222222-3333-4444-8555-%1").arg(sequence, 12, 10, QLatin1Char('0'))},
        {QStringLiteral("event_type"), QStringLiteral("StateChanged")},
        {QStringLiteral("kind"), QStringLiteral("run_state_changed")},
        {QStringLiteral("emitted_at_utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {QStringLiteral("sequence"), sequence},
        {QStringLiteral("state"), state},
        {QStringLiteral("run"), QVariantMap{{QStringLiteral("run_id"), runId}, {QStringLiteral("revision"), 1}}}};
    if (matchFromQueue.isValid())
        event.insert(QStringLiteral("match_from_queue"), matchFromQueue);
    return event;
}

class MatchAnnouncementTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void aServerMatchAfterAnUnconfirmedOneIsStillSaid_data()
    {
        QTest::addColumn<QVariant>("firstFromQueue");
        QTest::newRow("queue") << QVariant(true);
        QTest::newRow("no source") << QVariant();
        QTest::newRow("malformed source") << QVariant(QStringLiteral("false"));
    }

    void aServerMatchAfterAnUnconfirmedOneIsStillSaid()
    {
        QFETCH(QVariant, firstFromQueue);
        mr::AppSettings settings;
        settings.setTtsEnabled(true);
        AnnouncementBackend backend;
        mr::AppController controller(&backend, &settings, nullptr, nullptr, mr::TtsService::EngineMode::Mock);
        const auto *silentEngine = controller.tts()->findChild<QTextToSpeech *>();
        if (!silentEngine || !controller.tts()->isAvailable())
            QSKIP("Qt's mock speech engine plugin is not installed.");
        QCOMPARE(silentEngine->engine(), QStringLiteral("mock"));
        QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);
        const QString run = QStringLiteral("server-after-queue");

        // The player pressed join: the queue saw a match the server has not confirmed.
        backend.emitEvent(stateChanged(QStringLiteral("MENTOR_MATCHED"), run, firstFromQueue));
        QTest::qWait(50);
        QCOMPARE(spoke.count(), 0);

        // The server's own match for the same offer is said once, and not again when sent again.
        const QVariantMap server = stateChanged(QStringLiteral("MENTOR_MATCHED"), run, false);
        backend.emitEvent(server);
        QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);
        QCOMPARE(spoke.first().at(0).toString(), QStringLiteral("matched"));
        backend.emitEvent(stateChanged(QStringLiteral("MENTOR_MATCHED"), run, false));
        backend.emitEvent(stateChanged(QStringLiteral("ENTERED_DUTY"), run, QVariant()));
        QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 2, 3000);
        QCOMPARE(spoke.last().at(0).toString(), QStringLiteral("entered"));
        QTest::qWait(50);
        QCOMPARE(spoke.count(), 2);
    }
};

} // namespace

MR_DESKTOP_TEST_SUITE(MatchAnnouncement)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    // Keep the developer's real desktop.ini untouched.
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    MatchAnnouncementTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "MatchAnnouncementTests.moc"
