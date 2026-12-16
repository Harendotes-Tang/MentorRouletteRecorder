#include "DesktopTestRunner.h"
#include "FileTestSupport.h"
#include "TestCollectorGuard.h"
#include "workflows/HistoryImageCleanupController.h"
#include "AppController.h"
#include "IBackend.h"
#include "MockBackend.h"
#include "NoteImageStore.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QPointer>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <algorithm>
#include <memory>
#include <utility>

namespace {
QString firstRun()
{
    return QStringLiteral("00000000-0000-0000-0000-000000000001");
}
QString secondRun()
{
    return QStringLiteral("00000000-0000-0000-0000-000000000002");
}

class CleanupBackend final : public mr::IBackend
{
public:
    QString backendName() const override { return QStringLiteral("cleanup-controlled"); }
    bool isConnected() const override { return true; }
    int reads = 0;
    QList<QStringList> acknowledgements;
    QPointer<mr::BackendReply> pendingRead;
    QPointer<mr::BackendReply> pendingAck;
    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        auto *reply = new mr::BackendReply(QStringLiteral("cleanup-test"), type, this);
        if (type == QLatin1String("GetPendingImageCleanup")) {
            ++reads;
            pendingRead = reply;
        } else if (type == QLatin1String("AcknowledgeImageCleanup")) {
            QStringList ids;
            const QJsonArray runIds = payload.value(QStringLiteral("run_ids")).toArray();
            for (const auto &id : runIds)
                ids.append(id.toString());
            acknowledgements.append(ids);
            pendingAck = reply;
        }
        return reply;
    }
};

/// The whole application on a MockBackend whose cleanup queue answers at once: pages of up
/// to 2000 run ids, and acknowledgements that fail while failAck is set.
class QueueCleanupBackend final : public mr::MockBackend {
public:
    QStringList pending;
    QList<QStringList> acknowledgements;
    bool failAck = false;
    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override {
        if (type != QLatin1String("GetPendingImageCleanup") && type != QLatin1String("AcknowledgeImageCleanup"))
            return MockBackend::request(type, payload);
        auto *reply = new mr::BackendReply(QStringLiteral("cleanup"), type, this);
        if (type == QLatin1String("GetPendingImageCleanup")) {
            const QStringList page = pending.mid(0, 2000);
            QJsonArray ids; for (const QString &id : page) ids.append(id);
            reply->succeed({{QStringLiteral("run_ids"), ids}});
        } else {
            QStringList ids;
            const QJsonArray runIds = payload.value(QStringLiteral("run_ids")).toArray();
            for (const auto &id : runIds) ids.append(id.toString());
            acknowledgements.append(ids);
            if (failAck) { reply->fail(QStringLiteral("ERR_PIPE_CLOSED"), QStringLiteral("连接中断"));
            } else {
                for (const QString &id : std::as_const(ids)) pending.removeAll(id);
                reply->succeed({{QStringLiteral("acknowledged_count"), ids.size()}});
            }
        }
        return reply;
    }
};
bool putFile(const QString &path) {
    QFile file(path); return file.open(QIODevice::WriteOnly) && file.write("fixture") == 7;
}
/// A share on a host that cannot exist: .invalid is reserved and never resolves (RFC 6761).
QString unreachableShare()
{
    return QStringLiteral("//mentorrecorder-test.invalid/share/");
}

class HistoryImageCleanupControllerTests final : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void oneReadAtATimeAndFailureAllowsRetry()
    {
        QTemporaryDir root;
        mr::NoteImageStore store(root.path());
        CleanupBackend backend;
        mr::HistoryImageCleanupController controller(&backend);
        controller.setStore(&store);
        QVERIFY(controller.running());
        controller.retry();
        QCOMPARE(backend.reads, 1);
        backend.pendingRead->fail(QStringLiteral("ERR_PIPE_CLOSED"), QStringLiteral("closed"));
        QVERIFY(!controller.running());
        QVERIFY(controller.feedback().contains(QStringLiteral("closed")));
        controller.retry();
        QCOMPARE(backend.reads, 2);
    }

    void acknowledgesSuccessfulFilesAndRetriesFailedReceipt()
    {
        QTemporaryDir root;
        mr::NoteImageStore store(root.path());
        QVERIFY(QDir().mkpath(store.runDirectory(firstRun())));
        QVERIFY(QDir().mkpath(store.runDirectory(secondRun()) + QStringLiteral("/nested")));
        QFile image(store.runDirectory(firstRun()) + QStringLiteral("/note.png"));
        QVERIFY(image.open(QIODevice::WriteOnly));
        image.write("fixture");
        image.close();
        QVERIFY(QFile::setPermissions(image.fileName(), QFileDevice::ReadOwner | QFileDevice::ReadUser));
        CleanupBackend backend;
        mr::HistoryImageCleanupController controller(&backend);
        controller.setStore(&store);
        backend.pendingRead->succeed({{QStringLiteral("run_ids"), QJsonArray{firstRun(), secondRun()}}});
        QTRY_COMPARE(backend.acknowledgements.size(), 1);
        QCOMPARE(backend.acknowledgements.first(), QStringList{firstRun()});
        QVERIFY(!QFile::exists(image.fileName()));
        backend.pendingAck->fail(QStringLiteral("ERR_PIPE_CLOSED"), QStringLiteral("closed"));
        QVERIFY(!controller.running());
        QVERIFY(controller.feedback().contains(QStringLiteral("清理结果还没保存")));
        controller.retry();
        backend.pendingRead->succeed({{QStringLiteral("run_ids"), QJsonArray{firstRun()}}});
        QTRY_COMPARE(backend.acknowledgements.size(), 2);
        backend.pendingAck->succeed({});
        QVERIFY(!controller.running());
        QVERIFY(controller.feedback().isEmpty());
    }

    void lateReadAfterDestructionDoesNotRemoveFiles()
    {
        QTemporaryDir root;
        mr::NoteImageStore store(root.path());
        QVERIFY(QDir().mkpath(store.runDirectory(firstRun())));
        CleanupBackend backend;
        auto controller = std::make_unique<mr::HistoryImageCleanupController>(&backend);
        controller->setStore(&store);
        controller.reset();
        backend.pendingRead->succeed({{QStringLiteral("run_ids"), QJsonArray{firstRun()}}});
        QCoreApplication::processEvents();
        QVERIFY(QDir(store.runDirectory(firstRun())).exists());
        QVERIFY(backend.acknowledgements.isEmpty());
    }

    void unavailableStoreStopsBatchWithoutAcknowledgement()
    {
        QTemporaryDir root;
        CleanupBackend backend;
        auto store = std::make_unique<mr::NoteImageStore>(root.path());
        mr::HistoryImageCleanupController controller(&backend);
        controller.setStore(store.get());
        store.reset();
        backend.pendingRead->succeed({{QStringLiteral("run_ids"), QJsonArray{firstRun()}}});
        QVERIFY(!controller.running());
        QVERIFY(backend.acknowledgements.isEmpty());
        QVERIFY(controller.feedback().contains(QStringLiteral("图片服务已关闭")));
    }

    void backendDestructionBetweenRowsLeavesReceiptUnconfirmed()
    {
        QTemporaryDir root;
        mr::NoteImageStore store(root.path());
        auto backend = std::make_unique<CleanupBackend>();
        mr::HistoryImageCleanupController controller(backend.get());
        controller.setStore(&store);
        backend->pendingRead->succeed({{QStringLiteral("run_ids"), QJsonArray{firstRun()}}});
        QVERIFY(controller.running());
        backend.reset();
        QTRY_VERIFY(!controller.running());
        QVERIFY(controller.feedback().contains(QStringLiteral("清理结果还没保存")));
    }

    void cleanupRejectsTraversalAndUnexpectedDirectories()
    {
        QTemporaryDir dir;
        mr::NoteImageStore store(dir.filePath(QStringLiteral("images")));
        QVERIFY(QDir().mkpath(store.runDirectory(firstRun()) + QStringLiteral("/nested")));
        QVERIFY(putFile(store.runDirectory(firstRun()) + QStringLiteral("/kept.png")));
        QVERIFY(!store.cleanupRun(QStringLiteral("../escape")).value(QStringLiteral("ok")).toBool());
        QVERIFY(!store.cleanupRun(firstRun()).value(QStringLiteral("ok")).toBool());
        QVERIFY(QFileInfo::exists(store.runDirectory(firstRun()) + QStringLiteral("/kept.png")));
        QVERIFY(QDir(store.runDirectory(firstRun())).rmdir(QStringLiteral("nested")));
        QVERIFY(store.cleanupRun(firstRun()).value(QStringLiteral("ok")).toBool());
        QVERIFY(QDir(store.rootDirectory()).exists());
        QVERIFY(!QDir(store.runDirectory(firstRun())).exists());
        QVERIFY(store.cleanupRun(firstRun()).value(QStringLiteral("ok")).toBool());
    }

    // An image folder that was never made holds nothing to clean, but one on a drive or share
    // that is not there right now (a NAS asleep, a removable disk) may hold the run's images:
    // the cleanup task stays until it can be reached (review 2026-12-16, 4.2).
    void cleanupWaitsForAnImageFolderThatCannotBeReached()
    {
        QTemporaryDir dir;
        mr::NoteImageStore notMadeYet(dir.filePath(QStringLiteral("images")));
        QVERIFY(notMadeYet.cleanupRun(firstRun()).value(QStringLiteral("ok")).toBool());
#ifdef Q_OS_WIN
        // A drive letter nothing is mounted on, or - every letter in use - a share on a host the
        // reserved .invalid domain guarantees does not exist (RFC 6761).
        QString absent = unreachableShare();
        const QFileInfoList drives = QDir::drives();
        for (char letter = 'Z'; letter >= 'A'; --letter) {
            const QString root = QString(QLatin1Char(letter)) + QStringLiteral(":/");
            const bool mounted = std::ranges::any_of(drives, [&root](const QFileInfo &drive) {
                return drive.absoluteFilePath().compare(root, Qt::CaseInsensitive) == 0;
            });
            if (!mounted) {
                absent = root;
                break;
            }
        }
        mr::NoteImageStore unplugged(absent + QStringLiteral("MentorRecorder/images"));
        const QVariantMap result = unplugged.cleanupRun(firstRun());
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QVERIFY(!result.value(QStringLiteral("error")).toString().isEmpty());
#endif
    }

    // Every look at an image folder on a share that is not there can block for the network's
    // timeout (about 1.5 s for this host here, far longer for a NAS asleep): the cleanup does it
    // off the window's thread, which keeps answering, and keeps the tasks (CR DA3).
    void cleanupNeverHoldsUpTheWindowOnAShareThatIsNotThere()
    {
        mr::NoteImageStore store(unreachableShare() + QStringLiteral("MentorRecorder/images"));
        CleanupBackend backend;
        mr::HistoryImageCleanupController controller(&backend);
        controller.setStore(&store);
        QElapsedTimer clock;
        qint64 lastTick = 0;
        qint64 longestPause = 0;
        QTimer ticks;
        ticks.setInterval(10);
        connect(&ticks, &QTimer::timeout, &ticks, [&] {
            longestPause = std::max(longestPause, clock.elapsed() - lastTick);
            lastTick = clock.elapsed();
        });
        clock.start();
        ticks.start();
        backend.pendingRead->succeed({{QStringLiteral("run_ids"), QJsonArray{firstRun(), secondRun()}}});
        QTRY_VERIFY_WITH_TIMEOUT(!controller.running(), 120000);
        QVERIFY2(longestPause < 500, qPrintable(QString::number(longestPause)));
        QVERIFY(backend.acknowledgements.isEmpty());
        QVERIFY2(controller.feedback().contains(QString::fromUtf8("暂时无法访问")), qPrintable(controller.feedback()));
    }

    void cleanupRejectsJunctionWithoutTouchingItsTarget()
    {
#ifdef Q_OS_WIN
        QTemporaryDir dir;
        mr::NoteImageStore store(dir.filePath(QStringLiteral("images")));
        const QString outside = dir.filePath(QStringLiteral("outside"));
        QVERIFY(QDir().mkpath(store.rootDirectory()));
        QVERIFY(QDir().mkpath(outside));
        QVERIFY(putFile(outside + QStringLiteral("/keep.png")));
        if (!mrtest::makeJunction(store.runDirectory(firstRun()), outside)) QSKIP("mklink /J unavailable");
        auto unlink = qScopeGuard([&] { QDir(store.rootDirectory()).rmdir(firstRun()); });
        QVERIFY(!store.cleanupRun(firstRun()).value(QStringLiteral("ok")).toBool());
        QVERIFY(QFileInfo::exists(outside + QStringLiteral("/keep.png")));
#else
        QSKIP("Windows junction regression");
#endif
    }

    void cleanupAcknowledgesOnlySuccessAndRetriesFailedAcknowledgement()
    {
        QTemporaryDir dir;
        mr::NoteImageStore store(dir.filePath(QStringLiteral("images")));
        QVERIFY(QDir().mkpath(store.runDirectory(firstRun())));
        QVERIFY(QDir().mkpath(store.runDirectory(secondRun()) + QStringLiteral("/nested")));
        QVERIFY(putFile(store.runDirectory(firstRun()) + QStringLiteral("/note.png")));
        QueueCleanupBackend backend;
        backend.pending = {firstRun(), secondRun()};
        backend.failAck = true;
        mr::AppController app(&backend, nullptr);
        app.setNoteImageStore(&store);
        QTRY_VERIFY(!app.historyImageCleanupRunning());
        QCOMPARE(backend.acknowledgements.size(), 1);
        QCOMPARE(backend.acknowledgements.first(), QStringList({firstRun()}));
        QCOMPARE(backend.pending.size(), 2);
        QVERIFY(app.historyImageCleanupFeedback().contains(QStringLiteral("清理结果还没保存")));
        backend.failAck = false;
        QVERIFY(QDir(store.runDirectory(secondRun())).rmdir(QStringLiteral("nested")));
        app.retryHistoryImageCleanup();
        QTRY_VERIFY(!app.historyImageCleanupRunning());
        QVERIFY(backend.pending.isEmpty());
        QVERIFY(app.historyImageCleanupFeedback().isEmpty());
    }

    void cleanupDrainsMoreThanOneFullQueuePage()
    {
        QTemporaryDir dir;
        mr::NoteImageStore store(dir.filePath(QStringLiteral("images")));
        QueueCleanupBackend backend;
        for (int i = 1; i <= 2001; ++i)
            backend.pending.append(QStringLiteral("00000000-0000-0000-0000-%1").arg(i, 12, 16, QLatin1Char('0')));
        mr::AppController app(&backend, nullptr);
        app.setNoteImageStore(&store);
        QTRY_VERIFY_WITH_TIMEOUT(backend.pending.isEmpty(), 10000);
        QCOMPARE(backend.acknowledgements.size(), 2);
        QCOMPARE(backend.acknowledgements.first().size(), 2000);
        QCOMPARE(backend.acknowledgements.last().size(), 1);
        QVERIFY(!app.historyImageCleanupRunning());
    }
};
}

// As MR_DESKTOP_QTEST_SUITE, with the Collector guard first.
MR_DESKTOP_TEST_SUITE(HistoryImageCleanupController)
{
    // The application-level tests build an AppController: never against the user's
    // Collector or data folder (TestCollectorGuard.h). Must precede any construction.
    mrtest::disableCollectorLaunch();
    QGuiApplication app(argc, argv);
    QGuiApplication::setAttribute(Qt::AA_Use96Dpi, true);
    HistoryImageCleanupControllerTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "HistoryImageCleanupControllerTests.moc"
