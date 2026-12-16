#pragma once

#include "LiveText.h"

#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>

#include <atomic>
#include <memory>

namespace mr {

class IBackend;
class NoteImageStore;

/// 历史记录清理后的附件任务：按页获取、逐记录在工作线程清理、只确认成功项。
/// 借用后端及图片存储，拥有重试定时器、在途队列和清理用的工作线程；回调以本对象为上下文，销毁后不执行，
/// 销毁时等正在清理的那一条做完。
class HistoryImageCleanupController final : public QObject
{
    Q_OBJECT
public:
    explicit HistoryImageCleanupController(IBackend *backend, QObject *parent = nullptr);
    ~HistoryImageCleanupController() override;
    Q_DISABLE_COPY_MOVE(HistoryImageCleanupController)
    /// 非空存储启动分钟重试并立即检查；空值停止定时检查，在途批次按原失败路径收尾。
    void setStore(NoteImageStore *store);
    void retry();
    bool running() const { return m_running; }
    QString feedback() const { return m_feedback.text(); }

Q_SIGNALS:
    void changed();
    void toastRequested(const QString &message);

private:
    /// Cleans the batch in m_ids on m_worker, then acknowledge().
    void drain();
    void acknowledge();
    void finish(const LiveText &feedback);

    QPointer<IBackend> m_backend;
    QPointer<NoteImageStore> m_store;
    QTimer m_timer;
    bool m_running = false;
    LiveText m_feedback;
    QStringList m_ids;
    QStringList m_successful;
    QStringList m_failures;
    /// Set when this object goes: the batch on m_worker stops after the record in hand.
    std::shared_ptr<std::atomic_bool> m_stop = std::make_shared<std::atomic_bool>(false);
    /// Declared last, so it is destroyed first and waits for that record while everything
    /// else still exists.
    QThreadPool m_worker;
};

} // namespace mr
