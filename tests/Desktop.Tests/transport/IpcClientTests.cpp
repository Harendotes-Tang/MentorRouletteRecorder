// The named-pipe client itself: whom it connects to, how soon it reconnects, what a
// request it never wrote says, and when a connection that has stopped speaking is
// dropped. The request envelopes are IpcRequestTests; the deadlines per message type
// are LifecycleTests.
#include "DesktopTestRunner.h"
#include "TestNamedPipe.h"
#include "TestCollectorGuard.h"
#include "IBackend.h"
#include "IpcClient.h"
#include "IpcFraming.h"

#include <QGuiApplication>
#include <QJsonObject>
#include <QPointer>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

namespace {

class IpcClientTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void theClientConnectsToAPipeThisUserServes();
    void aNewlyStartedCollectorIsReachedWithoutTheGrownBackoff();
    void theClientRefusesAPipeServedByAnotherAccount();
    void aRequestThatNeverLeftTheClientSaysSo();
    void traceOmitsImportContentAndSecretsBeforeCommit();
    void aSubscribedConnectionThatFallsSilentIsDropped();
    void heartbeatEchoIsBoundedBeforeCalculatingDeadlines_data();
    void heartbeatEchoIsBoundedBeforeCalculatingDeadlines();
    void aReplacementSubscriptionTimeoutPreservesOtherWrites();
    void anUnansweredSubscriptionDropsTheConnection();
    void aFrameAlreadyWaitingIsReadBeforeASilenceDrop();
    void aSilenceCheckThatRanLateWaitsOneMoreLimit();
    void aRequestCutOffByTheCollectorIsToldInTheInterfaceLanguage();
};

#ifdef Q_OS_WIN
/// Connects \a client to \a pipe and answers its live-event subscription with a
/// heartbeat interval of \a heartbeatMs.
bool subscribe(const mrtest::TestPipe &pipe, mr::IpcClient &client, int heartbeatMs)
{
    client.setServerName(pipe.serverName);
    client.start();
    if (!QTest::qWaitFor([&client] { return client.isConnected(); }, 5000))
        return false;
    const QString type = QStringLiteral("SubscribeLiveEvents");
    auto *reply = new mr::BackendReply(mr::ipc::newRequestId(), type, &client);
    QSignalSpy ack(reply, &mr::BackendReply::done);
    client.send(reply, type, {});
    QByteArray bytes;
    QJsonObject request;
    if (!QTest::qWaitFor([&] { return !request.isEmpty() || pipe.takeRequest(bytes, request); }, 5000))
        return false;
    return pipe.writeReply(request, {{QStringLiteral("subscription_id"), QStringLiteral("s")},
                                     {QStringLiteral("heartbeat_interval_ms"), heartbeatMs}})
        && QTest::qWaitFor([&] { return !ack.isEmpty(); }, 5000)
        && ack.first().first().toBool();
}
#endif

} // namespace

/// The real owner check on a real pipe this user created: the Desktop must
/// still connect to its own Collector after the check was added.
void IpcClientTests::theClientConnectsToAPipeThisUserServes()
{
#ifndef Q_OS_WIN
    QSKIP("Named pipe ownership is a Windows check.");
#else
    mrtest::TestPipe pipe("owner");
    QVERIFY(pipe.isValid());
    QVERIFY(mr::IpcClient::pipeOwnedByCurrentUser(qintptr(pipe.handle)));

    mr::IpcClient client;
    client.setServerName(pipe.serverName);
    client.start();
    QTRY_VERIFY_WITH_TIMEOUT(client.isConnected(), 5000);
    QVERIFY(client.lastError().isEmpty());
    client.stop();
#endif
}

void IpcClientTests::traceOmitsImportContentAndSecretsBeforeCommit()
{
#ifndef Q_OS_WIN
    QSKIP("The production named-pipe transport fixture requires Windows.");
#else
    const auto oldTrace = qgetenv("MR_IPC_TRACE");
    const auto restore = qScopeGuard([oldTrace] {
        if (oldTrace.isNull())
            qunsetenv("MR_IPC_TRACE");
        else
            qputenv("MR_IPC_TRACE", oldTrace);
    });
    qputenv("MR_IPC_TRACE", "1");
    mrtest::TestPipe pipe("trace");
    QVERIFY(pipe.isValid());
    mr::IpcClient client;
    client.setServerName(pipe.serverName);
    client.start();
    QTRY_VERIFY(client.isConnected());

    const QString type = QStringLiteral("PreviewRunImport");
    const QJsonObject preview{{"source_kind", "SCREENSHOT"}, {"source_name", "private-file.png"},
                              {"rows", QJsonArray{QJsonObject{{"reflection", "private-ocr-sentinel"}}}},
                              {"page_size", 12}};
    QTest::ignoreMessage(QtInfoMsg, R"(--> PreviewRunImport {"page_size":12,"row_count":1,"source_kind":"SCREENSHOT"})");
    client.send(new mr::BackendReply(mr::ipc::newRequestId(), type, &client), type, preview);
    QByteArray bytes;
    QJsonObject request;
    QTRY_VERIFY(!request.isEmpty() || pipe.takeRequest(bytes, request));
    QCOMPARE(request.value("payload").toObject(), preview);

    // Even malformed metadata cannot become an escape hatch for free text.
    QTest::ignoreMessage(QtInfoMsg, "--> PreviewRunImport {}");
    client.send(new mr::BackendReply(mr::ipc::newRequestId(), type, &client), type,
                {{"source_kind", "private-kind"}, {"page", "private-page"}, {"text", "private-paste"}});
    const QString speech = QStringLiteral("UpdateSpeechSettings");
    QTest::ignoreMessage(QtInfoMsg, "--> UpdateSpeechSettings {}");
    client.send(new mr::BackendReply(mr::ipc::newRequestId(), speech, &client), speech,
                {{"api_key", "private-key"}, {"endpoint", "private-endpoint"}});
    client.stop();
#endif
}

/// A Collector of our own that has just started is reached at once, not after
/// the reconnect backoff grown while nobody served the pipe (review 2026-12-02
/// I5-1).
void IpcClientTests::aNewlyStartedCollectorIsReachedWithoutTheGrownBackoff()
{
#ifndef Q_OS_WIN
    QSKIP("The named-pipe fixture requires Windows.");
#else
    mrtest::TestPipe pipe("late");
    pipe.close();
    mr::IpcClient client;
    client.setServerName(pipe.serverName);
    client.start();
    // Attempts at 0, 0.5, 1.5 and 3.5 s; the next one would come at 7.5 s.
    QTest::qWait(4000);
    QVERIFY(!client.isConnected());
    QVERIFY(pipe.reopen());
    client.reconnectSoon();
    QTRY_VERIFY_WITH_TIMEOUT(client.isConnected(), 2000);
    client.stop();
#endif
}

/// The pipe name is derived from the user's SID but is machine-global, so
/// another local account can create it first. The client must refuse such a
/// server before a single request - an online-speech key among them - is sent
/// to it (review OH-4 / OF-2).
void IpcClientTests::theClientRefusesAPipeServedByAnotherAccount()
{
#ifndef Q_OS_WIN
    QSKIP("Named pipe ownership is a Windows check.");
#else
    mrtest::TestPipe pipe("owner");
    QVERIFY(pipe.isValid());

    mr::IpcClient client;
    client.setServerName(pipe.serverName);
    int checks = 0;
    client.setServerOwnerCheckForTest([&checks](qintptr) {
        ++checks;
        return false;
    });
    bool everConnected = false;
    QObject::connect(&client, &mr::IpcClient::connectionChanged, &client,
                     [&client, &everConnected] { everConnected |= client.isConnected(); });
    client.start();

    QTRY_VERIFY_WITH_TIMEOUT(checks >= 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!client.lastError().isEmpty(), 5000);
    QVERIFY(!client.isConnected());
    QVERIFY(!everConnected);
    QVERIFY2(client.lastError().contains(QString::fromUtf8("属于另一个 Windows 用户")),
             qPrintable(client.lastError()));

    // Nothing is ever written to it: a request fails locally.
    auto *reply = new mr::BackendReply(QStringLiteral("11111111-2222-4333-8444-555555555555"),
                                       QStringLiteral("GetVersion"), &client);
    QString code;
    reply->whenDone(&client, [&code](bool, const QVariantMap &, const QString &errorCode,
                                     const QString &) { code = errorCode; });
    client.send(reply, QStringLiteral("GetVersion"), {});
    QCOMPARE(code, QStringLiteral("ERR_INTERNAL"));
    client.stop();
#endif
}

/// A request the client never wrote cannot have been applied, so the form that
/// sent it may stay editable; one that was written and then got no answer may
/// have been. Both fail with ERR_INTERNAL, and the reply says which it was
/// (review V4-1).
void IpcClientTests::aRequestThatNeverLeftTheClientSaysSo()
{
    {
        // No connection: refused inside send(), nothing written.
        mr::IpcClient client;
        auto *reply = new mr::BackendReply(QStringLiteral("11111111-2222-4333-8444-555555555551"),
                                           QStringLiteral("CreateManualRun"), &client);
        const QPointer<mr::BackendReply> unsent(reply);
        client.send(reply, QStringLiteral("CreateManualRun"), {});
        QVERIFY(unsent && unsent->isFinished());
        QCOMPARE(unsent->errorCode(), QStringLiteral("ERR_INTERNAL"));
        QVERIFY(unsent->neverSent());
    }
#ifdef Q_OS_WIN
    // Written to a server that never answers, then the connection closes.
    mrtest::TestPipe pipe("owner");
    QVERIFY(pipe.isValid());
    mr::IpcClient client;
    client.setServerName(pipe.serverName);
    client.start();
    QTRY_VERIFY_WITH_TIMEOUT(client.isConnected(), 5000);
    auto *reply = new mr::BackendReply(QStringLiteral("11111111-2222-4333-8444-555555555552"),
                                       QStringLiteral("CreateManualRun"), &client);
    const QPointer<mr::BackendReply> sent(reply);
    QString code;
    bool neverSent = true;
    reply->whenDone(&client, [&code, &neverSent, sent](bool, const QVariantMap &,
                                                      const QString &errorCode, const QString &) {
        code = errorCode;
        neverSent = sent && sent->neverSent();
    });
    client.send(reply, QStringLiteral("CreateManualRun"), {});
    QVERIFY(code.isEmpty());
    client.stop();
    QCOMPARE(code, QStringLiteral("ERR_INTERNAL"));
    QVERIFY(!neverSent);
#endif
}

// A server that stops writing but keeps the pipe open is dropped after three
// heartbeat intervals; a busy answer in between counts as a sign of life.
void IpcClientTests::aSubscribedConnectionThatFallsSilentIsDropped()
{
#ifndef Q_OS_WIN
    QSKIP("The production named-pipe transport fixture requires Windows.");
#else
    mrtest::TestPipe pipe("silent");
    QVERIFY(pipe.isValid());
    mr::IpcClient client;
    QVERIFY(subscribe(pipe, client, 1000));
    QCOMPARE(client.silenceLimitMs(), 3000);
    QSignalSpy stalled(&client, &mr::IpcClient::liveEventsStalled);

    // Halfway through the window the server answers a status poll as busy.
    QTest::qWait(2000);
    QVERIFY(client.isConnected());
    const QString status = QStringLiteral("GetStatus");
    auto *poll = new mr::BackendReply(mr::ipc::newRequestId(), status, &client);
    QSignalSpy pollDone(poll, &mr::BackendReply::done);
    client.send(poll, status, {});
    QByteArray bytes;
    QJsonObject request;
    QTRY_VERIFY(!request.isEmpty() || pipe.takeRequest(bytes, request));
    QJsonObject busy = mr::ipc::makeRequest(request.value(QStringLiteral("request_id")).toString(), status, {});
    busy.insert(QStringLiteral("ok"), false);
    busy.insert(QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), QStringLiteral("ERR_DB_BUSY")},
                                                     {QStringLiteral("message"), QStringLiteral("busy")},
                                                     {QStringLiteral("retryable"), true}});
    QVERIFY(pipe.writeFrame(mr::ipc::encodeFrame(busy)));
    QTRY_COMPARE(pollDone.size(), 1);
    QTest::qWait(2000);
    client.runSilenceCheckForTest();
    QVERIFY2(client.isConnected(), "a busy answer is a sign of life");
    QCOMPARE(stalled.size(), 1); // the reply does not prove the event stream is alive
    client.runSilenceCheckForTest();
    QCOMPARE(stalled.size(), 1);

    // Then nothing at all: the connection is dropped within the window.
    QSignalSpy changed(&client, &mr::IpcClient::connectionChanged);
    QTRY_VERIFY_WITH_TIMEOUT(!client.isConnected(), 4000);
    QVERIFY(!changed.isEmpty());
    QCOMPARE(client.silenceLimitMs(), 0);
#endif
}

void IpcClientTests::heartbeatEchoIsBoundedBeforeCalculatingDeadlines_data()
{
    QTest::addColumn<int>("interval");
    QTest::addColumn<int>("expected");
    QTest::newRow("below") << 999 << 15000;
    QTest::newRow("min") << 1000 << 3000;
    QTest::newRow("max") << 60000 << 180000;
    QTest::newRow("above") << 60001 << 15000;
    QTest::newRow("overflow") << 2147483647 << 15000;
}

void IpcClientTests::heartbeatEchoIsBoundedBeforeCalculatingDeadlines()
{
#ifndef Q_OS_WIN
    QSKIP("The production named-pipe transport fixture requires Windows.");
#else
    QFETCH(int, interval);
    QFETCH(int, expected);
    mrtest::TestPipe pipe("heartbeat-range");
    mr::IpcClient client;
    QVERIFY(subscribe(pipe, client, interval));
    QCOMPARE(client.silenceLimitMs(), expected);
#endif
}

void IpcClientTests::aReplacementSubscriptionTimeoutPreservesOtherWrites()
{
#ifndef Q_OS_WIN
    QSKIP("The production named-pipe transport fixture requires Windows.");
#else
    mrtest::TestPipe pipe("replace-subscription");
    mr::IpcClient client;
    QVERIFY(subscribe(pipe, client, 1000));
    const QString save = QStringLiteral("UpdateCaptureSettings");
    auto *write = new mr::BackendReply(mr::ipc::newRequestId(), save, &client);
    QSignalSpy saved(write, &mr::BackendReply::done);
    client.send(write, save, {{"shared_calibration_enabled", false}});
    QByteArray bytes;
    QJsonObject request;
    QTRY_VERIFY(!request.isEmpty() || pipe.takeRequest(bytes, request));
    const QString type = QStringLiteral("SubscribeLiveEvents");
    auto *retry = new mr::BackendReply(mr::ipc::newRequestId(), type, &client);
    QSignalSpy timedOut(retry, &mr::BackendReply::done);
    client.send(retry, type, {}, 100);
    QTRY_COMPARE(timedOut.size(), 1);
    QVERIFY(!timedOut.first().first().toBool());
    QVERIFY(client.isConnected());
    QVERIFY(saved.isEmpty());
    QVERIFY(pipe.writeReply(request, {{"shared_calibration_enabled", false}}));
    QTRY_COMPARE(saved.size(), 1);
    QVERIFY(saved.first().first().toBool());
#endif
}

// A Collector that accepts the connection but never answers its subscription is not
// serving it: the connection is held to the default limit from the start, and goes
// when the subscription's deadline passes (review 2026-12-02 RV-DC-1).
void IpcClientTests::anUnansweredSubscriptionDropsTheConnection()
{
#ifndef Q_OS_WIN
    QSKIP("The production named-pipe transport fixture requires Windows.");
#else
    mrtest::TestPipe pipe("unanswered");
    QVERIFY(pipe.isValid());
    mr::IpcClient client;
    client.setServerName(pipe.serverName);
    client.setRequestTimeoutMs(300);
    client.start();
    QTRY_VERIFY(client.isConnected());
    QCOMPARE(client.silenceLimitMs(),
             mr::IpcClient::kDefaultHeartbeatIntervalMs * mr::IpcClient::kSilentIntervalsBeforeReconnect);

    const QString type = QStringLiteral("SubscribeLiveEvents");
    auto *subscription = new mr::BackendReply(mr::ipc::newRequestId(), type, &client);
    QString code;
    bool transportFailed = false;
    QObject context;
    subscription->whenDone(&context, [&](bool, const QVariantMap &, const QString &errorCode, const QString &) {
        code = errorCode;
        transportFailed = subscription->transportFailed();
    });
    client.send(subscription, type, {});
    QByteArray bytes;
    QJsonObject request;
    QTRY_VERIFY(!request.isEmpty() || pipe.takeRequest(bytes, request));
    QCOMPARE(request.value(QStringLiteral("message_type")).toString(), type);

    // Never answered: the subscription times out, and the connection goes with it.
    QSignalSpy changed(&client, &mr::IpcClient::connectionChanged);
    QTRY_VERIFY_WITH_TIMEOUT(!client.isConnected(), 3000);
    QCOMPARE(code, QStringLiteral("ERR_INTERNAL"));
    QVERIFY(transportFailed);
    QVERIFY(!changed.isEmpty());
    QCOMPARE(client.silenceLimitMs(), 0);
    QVERIFY2(client.lastError().contains(QString::fromUtf8("长时间没有回应")), qPrintable(client.lastError()));
#endif
}

// A frame already in the socket when the check runs is a sign of life, even while
// the event loop has not delivered readyRead (review 2026-12-02 RV-DC-2).
void IpcClientTests::aFrameAlreadyWaitingIsReadBeforeASilenceDrop()
{
#ifndef Q_OS_WIN
    QSKIP("The production named-pipe transport fixture requires Windows.");
#else
    mrtest::TestPipe pipe("waiting");
    QVERIFY(pipe.isValid());
    mr::IpcClient client;
    QVERIFY(subscribe(pipe, client, 1000));
    QTest::qWait(1700);
    QSignalSpy events(&client, &mr::IpcClient::eventReceived);
    const QJsonObject heartbeat{{QStringLiteral("protocol_version"), mr::ipc::kProtocolVersion},
                                {QStringLiteral("message_type"), QStringLiteral("Event")},
                                {QStringLiteral("payload"), QJsonObject{{QStringLiteral("event_type"),
                                                                         QStringLiteral("heartbeat")}}}};
    QVERIFY(pipe.writeFrame(mr::ipc::encodeFrame(heartbeat)));
    // No event loop from here: the frame waits past the 3 s limit.
    QTest::qSleep(1500);
    client.runSilenceCheckForTest();
    QVERIFY2(client.isConnected(), "a frame that is already waiting is a sign of life");
    QCOMPARE(events.size(), 1);
#endif
}

// A check that runs long after the one before it means this process was not running
// either (sleep, a blocked GUI thread): the Collector gets one more limit, and is
// dropped only if it stays silent through that (review 2026-12-02 RV-DC-2).
void IpcClientTests::aSilenceCheckThatRanLateWaitsOneMoreLimit()
{
#ifndef Q_OS_WIN
    QSKIP("The production named-pipe transport fixture requires Windows.");
#else
    mrtest::TestPipe pipe("late-check");
    QVERIFY(pipe.isValid());
    mr::IpcClient client;
    QVERIFY(subscribe(pipe, client, 1000));
    QTest::qSleep(mr::IpcClient::kLateSilenceCheckMs + 500);
    client.runSilenceCheckForTest();
    QVERIFY2(client.isConnected(), "a check that ran late restarts the clock");
    QTRY_VERIFY_WITH_TIMEOUT(!client.isConnected(), 5000);
#endif
}

// The Collector going away mid-request is said in the interface language, never in
// the socket's own (English) wording.
void IpcClientTests::aRequestCutOffByTheCollectorIsToldInTheInterfaceLanguage()
{
#ifndef Q_OS_WIN
    QSKIP("The named-pipe fixture requires Windows.");
#else
    mrtest::TestPipe pipe("cut-off");
    QVERIFY(pipe.isValid());
    mr::IpcClient client;
    client.setServerName(pipe.serverName);
    client.start();
    QTRY_VERIFY_WITH_TIMEOUT(client.isConnected(), 5000);
    const QString type = QStringLiteral("GetStatus");
    auto *reply = new mr::BackendReply(mr::ipc::newRequestId(), type, &client);
    QString message;
    bool done = false;
    reply->whenDone(&client, [&](bool, const QVariantMap &, const QString &, const QString &text) {
        message = text;
        done = true;
    });
    client.send(reply, type, {});
    QByteArray bytes;
    QJsonObject request;
    QTRY_VERIFY(!request.isEmpty() || pipe.takeRequest(bytes, request));
    pipe.close();
    QTRY_VERIFY_WITH_TIMEOUT(done, 5000);
    QVERIFY2(message.contains(QString::fromUtf8("连接已中断")), qPrintable(message));
    client.stop();
#endif
}

MR_DESKTOP_TEST_SUITE(IpcClient)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QGuiApplication app(argc, argv);
    IpcClientTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "IpcClientTests.moc"
