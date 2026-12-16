// The offline backend's CorrectRun (MockBackend, as --backend mock runs it): a pending review is
// acknowledged only by an explicit outcome, a refused correction changes nothing, and an
// acknowledgement is one change of the revision it writes. Split from HistoryPageTests.cpp.
#include "DesktopTestRunner.h"
#include "TestCollectorGuard.h"
#include "TestFonts.h"
#include "MockBackend.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QQuickStyle>
#include <QStandardPaths>
#include <QTest>

namespace {
class MockRunCorrectionTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void mockCorrectionAcknowledgesOnlyExplicitOutcome_data();
    void mockCorrectionAcknowledgesOnlyExplicitOutcome();
};
} // namespace

void MockRunCorrectionTests::mockCorrectionAcknowledgesOnlyExplicitOutcome_data()
{
    QTest::addColumn<QJsonObject>("changes");
    QTest::addColumn<bool>("initialPending");
    QTest::addColumn<bool>("succeeds");
    QTest::addColumn<bool>("finalPending");
    QTest::addColumn<QString>("errorCode");
    QTest::newRow("note-only-keeps-review")
        << QJsonObject{{QStringLiteral("note"), QStringLiteral("new note")}}
        << true << true << true << QString();
    QTest::newRow("explicit-false-acknowledges")
        << QJsonObject{{QStringLiteral("pending_review"), false}}
        << true << true << false << QString();
    QTest::newRow("same-result-acknowledges")
        << QJsonObject{{QStringLiteral("result"), QStringLiteral("UNKNOWN")}}
        << true << true << false << QString();
    QTest::newRow("changed-result-acknowledges")
        << QJsonObject{{QStringLiteral("result"), QStringLiteral("COMPLETED")}}
        << true << true << false << QString();
    QTest::newRow("true-is-refused-without-partial-note-change")
        << QJsonObject{{QStringLiteral("pending_review"), true},
                       {QStringLiteral("note"), QStringLiteral("must not be saved")}}
        << true << false << true << QStringLiteral("ERR_BAD_REQUEST");
    QTest::newRow("already-acknowledged-false-is-not-a-change")
        << QJsonObject{{QStringLiteral("pending_review"), false}}
        << false << false << false << QStringLiteral("ERR_NO_CHANGES");
    QTest::newRow("same-result-without-review-is-not-a-change")
        << QJsonObject{{QStringLiteral("result"), QStringLiteral("UNKNOWN")}}
        << false << false << false << QStringLiteral("ERR_NO_CHANGES");
}

void MockRunCorrectionTests::mockCorrectionAcknowledgesOnlyExplicitOutcome()
{
    QFETCH(QJsonObject, changes);
    QFETCH(bool, initialPending);
    QFETCH(bool, succeeds);
    QFETCH(bool, finalPending);
    QFETCH(QString, errorCode);
    mr::MockBackend backend;
    QJsonObject initial{{QStringLiteral("run_id"), QStringLiteral("fixture-run")},
                        {QStringLiteral("revision"), 1},
                        {QStringLiteral("result"), QStringLiteral("UNKNOWN")},
                        {QStringLiteral("pending_review"), initialPending},
                        {QStringLiteral("note"), QStringLiteral("original note")},
                        {QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-08T01:00:00Z")},
                        {QStringLiteral("entered_at_utc"), QStringLiteral("2026-09-08T01:01:00Z")},
                        {QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-08T01:30:00Z")},
                        {QStringLiteral("duration_ms"), 1740000}};
    backend.resetRuns(QJsonArray{initial});
    bool done = false;
    bool ok = false;
    QString code;
    backend.correctRun(QStringLiteral("fixture-run"), 1, changes, QStringLiteral("review regression"))
        ->whenDone(this, [&](bool success, const QVariantMap &, const QString &failure, const QString &) {
            ok = success;
            code = failure;
            done = true;
        });
    QTRY_VERIFY(done);
    QCOMPARE(ok, succeeds);
    QCOMPARE(code, errorCode);
    done = false;
    QVariantMap actual;
    backend.queryRuns({}, 1, 10)->whenDone(this,
        [&](bool success, const QVariantMap &payload, const QString &, const QString &) {
            ok = success;
            const auto items = payload.value(QStringLiteral("items")).toList();
            if (!items.isEmpty()) actual = items.first().toMap();
            done = true;
        });
    QTRY_VERIFY(done);
    QVERIFY(ok);
    QCOMPARE(actual.value(QStringLiteral("pending_review")).toBool(), finalPending);
    QCOMPARE(actual.value(QStringLiteral("revision")).toInt(), succeeds ? 2 : 1);
    if (!succeeds)
        QCOMPARE(actual.value(QStringLiteral("note")).toString(), QStringLiteral("original note"));
    done = false;
    QVariantList revisions;
    backend.getRunRevisions(QStringLiteral("fixture-run"))->whenDone(this,
        [&](bool success, const QVariantMap &payload, const QString &, const QString &) {
            ok = success;
            revisions = payload.value(QStringLiteral("items")).toList();
            done = true;
        });
    QTRY_VERIFY(done);
    QVERIFY(ok);
    QCOMPARE(revisions.size(), succeeds ? 1 : 0);
    if (succeeds) {
        int acknowledgements = 0;
        const QVariantList changes = revisions.constFirst().toMap().value(QStringLiteral("changes")).toList();
        for (const auto &change : changes) {
            if (change.toMap().value(QStringLiteral("field")).toString() == QLatin1String("pending_review"))
                ++acknowledgements;
        }
        QCOMPARE(acknowledgements, initialPending && !finalPending ? 1 : 0);
    }
}

MR_DESKTOP_TEST_SUITE(MockRunCorrection)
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
    MockRunCorrectionTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "MockRunCorrectionTests.moc"
