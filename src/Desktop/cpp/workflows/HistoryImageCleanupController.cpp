#include "HistoryImageCleanupController.h"

#include "IBackend.h"
#include "NoteImageStore.h"

#include <QCoreApplication>
#include <QFuture>
#include <QPromise>

#include <utility>

namespace mr {

namespace {

LiveText storeClosed()
{
    return LiveText([] {
        return QCoreApplication::translate("mr::AppController", "图片服务已关闭，清理任务仍保留，稍后重试。");
    });
}

} // namespace

HistoryImageCleanupController::HistoryImageCleanupController(IBackend *backend, QObject *parent)
    : QObject(parent), m_backend(backend)
{
    m_worker.setMaxThreadCount(1);
    m_timer.setInterval(60000);
    connect(&m_timer, &QTimer::timeout, this, &HistoryImageCleanupController::retry);
    onLanguageChanged(this, &HistoryImageCleanupController::changed);
}

HistoryImageCleanupController::~HistoryImageCleanupController()
{
    // m_worker, destroyed next, then waits only for the record in hand.
    m_stop->store(true);
}

void HistoryImageCleanupController::setStore(NoteImageStore *store)
{
    m_store = store;
    if (store) {
        m_timer.start();
        retry();
    } else {
        m_timer.stop();
    }
}

void HistoryImageCleanupController::retry()
{
    if (!m_store || !m_backend || !m_backend->isConnected() || m_running)
        return;
    m_running = true;
    Q_EMIT changed();
    m_backend->getPendingImageCleanup()
        ->whenDone(this, [this](bool ok, const QVariantMap &payload, const QString &code, const QString &message) {
            if (!ok) {
                finish(LiveText([reason = message.isEmpty() ? code : message] {
                    return QCoreApplication::translate("mr::AppController", "没能获取待清理的图片：%1").arg(reason);
                }));
                return;
            }
            m_ids = payload.value(QStringLiteral("run_ids")).toStringList();
            m_successful.clear();
            m_failures.clear();
            drain();
        });
}

void HistoryImageCleanupController::drain()
{
    if (!m_store) {
        finish(storeClosed());
        return;
    }
    // 图片根目录在暂时不在的网络共享上时，每次访问都可能卡到网络超时：这一批（最多 2000 条）的文件操作
    // 都放在工作线程，只带走根目录路径与编号，窗口照常响应。结果回到本对象的线程，本对象销毁后不再执行；
    // 销毁时工作线程做完手上这一条就停（CR DA3）。
    QPromise<QList<QVariantMap>> batch;
    batch.future().then(this, [this](const QList<QVariantMap> &results) {
        for (qsizetype i = 0; i < results.size(); ++i) {
            const QString &id = m_ids.at(i);
            if (results.at(i).value(QStringLiteral("ok")).toBool())
                m_successful.append(id);
            else
                m_failures.append(id.left(8) + QStringLiteral(": ") + results.at(i).value(QStringLiteral("error")).toString());
        }
        acknowledge();
    });
    m_worker.start([root = m_store->rootDirectory(), ids = m_ids, stop = m_stop, batch = std::move(batch)]() mutable {
        batch.start();
        QList<QVariantMap> results;
        for (const QString &id : std::as_const(ids)) {
            if (stop->load())
                break;
            results.append(NoteImageStore::cleanupRunUnder(root, id));
        }
        batch.addResult(results);
        batch.finish();
    });
}

void HistoryImageCleanupController::acknowledge()
{
    // The store closed while the batch was cleaned: nothing is confirmed, the tasks stay.
    if (!m_store) {
        finish(storeClosed());
        return;
    }
    const bool hasFailures = !m_failures.isEmpty();
    const auto failureText = [count = m_failures.size(), first = m_failures.value(0)] {
        if (count == 0)
            return QString();
        return QCoreApplication::translate("mr::AppController", "%1 条记录的图片暂时没能清理，软件会自动重试。%2")
            .arg(count).arg(first);
    };
    if (m_successful.isEmpty()) {
        finish(hasFailures ? LiveText(failureText) : LiveText());
        return;
    }
    if (!m_backend) {
        // 后端先析构时不能确认；已删除文件仍可幂等重试，服务端待办保持未确认。
        const LiveText feedback([failureText] {
            return QCoreApplication::translate("mr::AppController", "图片已清理，但清理结果还没保存，软件会自动重试：%1 %2")
                .arg(QStringLiteral("ERR_PIPE_CLOSED"), failureText());
        });
        finish(feedback);
        return;
    }
    m_backend->acknowledgeImageCleanup(m_successful)
        ->whenDone(this, [this, failureText, hasFailures](bool ok, const QVariantMap &, const QString &code, const QString &message) {
            if (!ok) {
                finish(LiveText([reason = message.isEmpty() ? code : message, failureText] {
                    return QCoreApplication::translate("mr::AppController", "图片已清理，但清理结果还没保存，软件会自动重试：%1 %2")
                        .arg(reason, failureText());
                }));
                return;
            }
            const bool nextBatch = !hasFailures && m_ids.size() == 2000;
            finish(hasFailures ? LiveText(failureText) : LiveText());
            if (nextBatch)
                QTimer::singleShot(0, this, &HistoryImageCleanupController::retry);
        });
}

void HistoryImageCleanupController::finish(const LiveText &feedback)
{
    const QString text = feedback.text();
    const bool different = text != m_feedback.text();
    m_running = false;
    m_feedback = feedback;
    Q_EMIT changed();
    if (different && !text.isEmpty())
        Q_EMIT toastRequested(text);
}

} // namespace mr
