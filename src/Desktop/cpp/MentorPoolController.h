#pragma once

#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QVariantMap>

namespace mr {
class IBackend;

/// AppController owns the dialog's view of the Collector's regional pool.
/// Browsing never grants permission or changes the statistics region.
class MentorPoolController final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantMap snapshot READ snapshot NOTIFY snapshotChanged)
    Q_PROPERTY(QVariantList duties READ duties NOTIFY dutiesChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool unavailable READ unavailable NOTIFY changed)

public:
    explicit MentorPoolController(IBackend *backend, QObject *parent = nullptr);
    QVariantMap snapshot() const { return m_snapshot; }
    QVariantList duties() const { return m_snapshot.value(QStringLiteral("duties")).toList(); }
    bool busy() const { return m_busy; }
    bool unavailable() const { return m_unavailable; }

    Q_INVOKABLE void browse(const QString &region);
    Q_INVOKABLE void setOnline(bool online);
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void stopPolling();

Q_SIGNALS:
    void changed();
    void snapshotChanged();
    void dutiesChanged();

private:
    void clearSnapshot();
    void send(const QString &action, bool polling = false);
    QPointer<IBackend> m_backend;
    QTimer m_poll;
    QString m_region;
    QVariantMap m_snapshot;
    quint64 m_serial = 0;
    bool m_busy = false;
    bool m_unavailable = false;
};

} // namespace mr
