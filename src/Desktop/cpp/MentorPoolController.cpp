#include "MentorPoolController.h"

#include "IBackend.h"

namespace mr {

MentorPoolController::MentorPoolController(IBackend *backend, QObject *parent)
    : QObject(parent), m_backend(backend)
{
    m_poll.setSingleShot(true);
    connect(&m_poll, &QTimer::timeout, this, [this] { send(QStringLiteral("browse"), true); });
    if (backend) {
        connect(backend, &IBackend::connectionChanged, this, [this] {
            // send() also cancels polling and invalidates in-flight replies
            // when disconnected. A closed view has no region to reload.
            if (!m_backend || !m_backend->isConnected() || m_unavailable)
                send(QStringLiteral("browse"));
        });
    }
}

void MentorPoolController::browse(const QString &region)
{
    if (m_region != region) {
        m_region = region;
        clearSnapshot();
    }
    send(QStringLiteral("browse"));
}

void MentorPoolController::clearSnapshot()
{
    if (m_snapshot.isEmpty())
        return;
    m_snapshot.clear();
    Q_EMIT snapshotChanged();
    Q_EMIT dutiesChanged();
}

void MentorPoolController::setOnline(bool online)
{
    if (!m_busy && !m_unavailable)
        send(online ? QStringLiteral("enable") : QStringLiteral("disable"));
}

void MentorPoolController::refresh()
{
    const QString status = m_snapshot.value(QStringLiteral("status")).toString();
    if (!m_busy && !m_unavailable && m_snapshot.value(QStringLiteral("consent")).toString() == QLatin1String("enabled")
        && status != QLatin1String("refreshing") && status != QLatin1String("blocked"))
        send(QStringLiteral("refresh"));
}

void MentorPoolController::stopPolling()
{
    // The Collector owns any ongoing download. Closing only abandons this view.
    ++m_serial;
    m_poll.stop();
    m_region.clear();
    m_busy = false;
    Q_EMIT changed();
}

void MentorPoolController::send(const QString &action, bool polling)
{
    if (m_region.isEmpty())
        return;
    m_poll.stop();
    const auto serial = ++m_serial;
    m_unavailable = !m_backend || !m_backend->isConnected();
    m_busy = !polling && !m_unavailable;
    if (m_unavailable)
        clearSnapshot();
    Q_EMIT changed();
    if (m_unavailable)
        return;

    auto *reply = m_backend->mentorPool({{QStringLiteral("region"), m_region}, {QStringLiteral("action"), action}});
    reply->whenDone(this, [this, serial](bool ok, const QVariantMap &payload, const QString &, const QString &) {
        // A region switch, close or permission change supersedes an earlier read.
        if (serial != m_serial)
            return;
        m_busy = false;
        m_unavailable = !ok || payload.value(QStringLiteral("region")).toString() != m_region
                        || !payload.contains(QStringLiteral("consent"));
        if (!m_unavailable) {
            // A status-only change must not recreate the list or lose the scroll position.
            if (payload != m_snapshot) {
                const bool newDuties = duties() != payload.value(QStringLiteral("duties")).toList();
                m_snapshot = payload;
                Q_EMIT snapshotChanged();
                if (newDuties)
                    Q_EMIT dutiesChanged();
            }
            // A local status read also picks up a background update started by GetStatus.
            const QString status = payload.value(QStringLiteral("status")).toString();
            if (status != QLatin1String("blocked")
                && payload.value(QStringLiteral("consent")).toString() == QLatin1String("enabled"))
                m_poll.start(status == QLatin1String("refreshing") ? 1000 : 30000);
        }
        Q_EMIT changed();
    });
}

} // namespace mr
