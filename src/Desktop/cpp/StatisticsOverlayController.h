#pragma once

#include <QObject>
#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QRect>
#include <QStringList>
#include <QVariantList>
#include <QTimeZone>
#include <QWindow>
#include <functional>
#include <utility>
#include "StatsModels.h"

class QTimer;
namespace mr {
class AppSettings;
class IBackend;

/// Owns presentation preferences/runtime state for the one statistics float.
/// Borrows settings/backend through QPointer and owns independent period models.
/// Counts and rows share the selected range without changing the main models.
///
/// The float has two forms (docs/ui-design.md §4.9): the full window with its
/// modules, and the one-line mini bar. Both keep the same position; only the
/// full form has a size of its own.
class StatisticsOverlayController final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool visible READ visible NOTIFY visibleChanged)
    Q_PROPERTY(bool locked READ locked WRITE setLocked NOTIFY lockedChanged)
    Q_PROPERTY(bool captureExclusionFailed READ captureExclusionFailed NOTIFY captureExclusionFailedChanged)
    Q_PROPERTY(double opacity READ opacity WRITE setOpacity NOTIFY opacityChanged)
    Q_PROPERTY(QRect geometry READ geometry NOTIFY geometryChanged)
    /// The modules on screen, in order. Switching one off keeps its place in
    /// `moduleRows`, so it returns where it was.
    Q_PROPERTY(QStringList modules READ modules WRITE setModules NOTIFY modulesChanged)
    Q_PROPERTY(QVariantList moduleOptions READ moduleOptions NOTIFY moduleOptionsChanged)
    /// Every module in its order, as {key, title, hint, on}: the 自定义 list.
    Q_PROPERTY(QVariantList moduleRows READ moduleRows NOTIFY modulesChanged)
    /// "full" or "mini".
    Q_PROPERTY(QString form READ form WRITE setForm NOTIFY formChanged)
    /// 文字标签: module and legend names on screen; off, they are tooltips.
    Q_PROPERTY(bool labels READ labels WRITE setLabels NOTIFY labelsChanged)
    Q_PROPERTY(QString attemptPeriod READ attemptPeriod WRITE setAttemptPeriod NOTIFY attemptPeriodChanged)
    Q_PROPERTY(QVariantList attemptPeriodOptions READ attemptPeriodOptions NOTIFY attemptPeriodOptionsChanged)
    Q_PROPERTY(int attemptCount READ attemptCount NOTIFY attemptsChanged)
    Q_PROPERTY(bool attemptsKnown READ attemptsKnown NOTIFY attemptsChanged)
    Q_PROPERTY(bool attemptsLoading READ attemptsLoading NOTIFY attemptsChanged)
    Q_PROPERTY(QString attemptsError READ attemptsError NOTIFY attemptsChanged)
    Q_PROPERTY(mr::DungeonStatsModel *dungeons READ dungeons CONSTANT)
    Q_PROPERTY(mr::JobStatsModel *jobs READ jobs CONSTANT)
    Q_PROPERTY(bool hasPeriodStatistics READ hasPeriodStatistics NOTIFY modulesChanged)
    Q_PROPERTY(bool statisticsConnected READ statisticsConnected NOTIFY attemptsChanged)
public:
    static constexpr double kDefaultOpacity = 0.85;
    static constexpr double kMinimumOpacity = 0.3;

    using CalendarClock = std::function<QDateTime()>;
    /// The desktop supplies its launch instant. Standalone controllers use the
    /// first reading of the injected clock (by default the display-zone clock).
    explicit StatisticsOverlayController(AppSettings *settings, QObject *parent = nullptr,
                                         CalendarClock clock = {}, const QDateTime &desktopStartedUtc = {});
    bool visible() const { return m_visible; }
    bool locked() const { return m_locked; }
    bool captureExclusionFailed() const { return m_captureExclusionFailed; }
    /// Observe the QML-owned statistics window without creating a native surface. The windows
    /// of its popups (its tips) are excluded from capture with it.
    Q_INVOKABLE void bindStatisticsWindow(QWindow *window);
    /// Test seam for accepting or refusing a request on the actual floating window and its popups.
    using CaptureRequest = std::function<bool(QWindow *, bool exclude)>;
    void setCaptureRequestForTesting(CaptureRequest request) { m_captureRequest = std::move(request); }
    /// Whether the application's windows are watched for the float's popups right now.
    bool watchingSurfacesForTesting() const { return m_watchingSurfaces; }
    double opacity() const { return m_opacity; }
    QRect geometry() const { return m_geometry; }
    QStringList modules() const { return m_modules; }
    QVariantList moduleOptions() const;
    QVariantList moduleRows() const;
    QString form() const { return m_form; }
    bool labels() const { return m_labels; }
    QString attemptPeriod() const { return m_attemptPeriod; }
    QVariantList attemptPeriodOptions() const;
    int attemptCount() const { return m_attemptCount; }
    bool attemptsKnown() const { return m_attemptsKnown; }
    bool attemptsLoading() const { return m_attemptsLoading; }
    QString attemptsError() const;
    DungeonStatsModel *dungeons() const { return m_dungeons; }
    JobStatsModel *jobs() const { return m_jobs; }
    bool hasPeriodStatistics() const;
    bool statisticsConnected() const;
    /// Launch uses UTC instants, calendar periods also carry local day bounds. All is unbounded.
    static QJsonObject attemptFilter(const QString &period, const QDateTime &now, const QDateTime &desktopStartedUtc);
    /// Borrows the backend; replacing/destroying it invalidates outstanding replies.
    void setBackend(IBackend *backend);
    void setRecordRegion(const QString &region);
    /// Refreshes every enabled full-form period module; legacy name retained for callers.
    Q_INVOKABLE void refreshAttempts();
    static QStringList defaultModules();
    static QRect validGeometry(QRect geometry);
    /// Fits to one available screen, including negative-coordinate monitors.
    static QRect fitGeometry(QRect geometry, QRect available);
    /// Opens the float. The full form is fitted to a screen here; the mini bar
    /// is fitted by its window, which alone knows the bar's height.
    Q_INVOKABLE void show();
    Q_INVOKABLE void hide();
    Q_INVOKABLE void toggle();
    Q_INVOKABLE void unlock() { setLocked(false); }
    Q_INVOKABLE void setGeometry(QRect geometry);
    /// The mini bar moved: keep \a shown (its own size) on screen and store its
    /// position with the full form's size, which is not fitted here.
    Q_INVOKABLE void setPosition(QRect shown);
    Q_INVOKABLE void toggleModule(const QString &key);
    Q_INVOKABLE void moveModule(const QString &key, int direction);
    /// Drag-and-drop: put \a key at \a index of the full order.
    Q_INVOKABLE void moveModuleTo(const QString &key, int index);
    /// 恢复默认: module order and selection (提醒与宏 off again), period, opacity
    /// and labels; the form and geometry stay.
    Q_INVOKABLE void reset();
    void setLocked(bool locked);
    void setOpacity(double opacity);
    void setModules(const QStringList &modules);
    void setForm(const QString &form);
    void setLabels(bool labels);
    void setAttemptPeriod(const QString &period);
    bool eventFilter(QObject *watched, QEvent *event) override;
Q_SIGNALS:
    void visibleChanged();
    void lockedChanged();
    void captureExclusionFailedChanged();
    void opacityChanged();
    void geometryChanged();
    void modulesChanged();
    void moduleOptionsChanged();
    void formChanged();
    void labelsChanged();
    void attemptPeriodChanged();
    void attemptPeriodOptionsChanged();
    void attemptsChanged();
    /// Manual open only: the existing models may refresh once.
    void opened();
private:
    void syncCaptureExclusion();
    void setCaptureExclusionFailed(bool failed);
    bool requestCapture(QWindow *window, bool exclude);
    /// A window of the float's own: a popup (OverlayToolTip, Popup.Window) opened from it.
    bool opensFromStatisticsWindow(const QWindow *window) const;
    void adoptPopupWindow(QWindow *window);
    /// Filters the application's events for the float's surfaces, or stops; starting, it takes
    /// up the float's popups already open.
    void watchSurfaces(bool watch);
    QPointer<QWindow> m_statisticsWindow;
    /// The float's popup windows seen so far; they follow the float's exclusion.
    QList<QPointer<QWindow>> m_popupWindows;
    CaptureRequest m_captureRequest;
    bool m_captureExclusionFailed = false;
    // Clear only a surface we have touched, including after failed verification.
    bool m_captureResetNeeded = false;
    /// This object filters the application's events (watchSurfaces()).
    bool m_watchingSurfaces = false;
    QPointer<AppSettings> m_settings;
    QPointer<IBackend> m_backend;
    DungeonStatsModel *m_dungeons;
    JobStatsModel *m_jobs;
    CalendarClock m_clock;
    const QDateTime m_desktopStartedUtc;
    QTimer *m_calendarTimer = nullptr;
    quint64 m_attemptGeneration = 0;
    QDate m_attemptDate;
    QByteArray m_attemptZoneId;
    int m_attemptUtcOffset = 0;
    QString m_recordRegion;
    QString m_attemptPeriod;
    int m_attemptCount = 0;
    /// The filter m_attemptCount answers. A refresh with the same filter keeps
    /// the count on screen until the new one arrives (review I2-4).
    QJsonObject m_attemptsFilter;
    bool m_attemptsKnown = false;
    bool m_attemptsLoading = false;
    bool m_attemptsFailed = false;
    bool attemptsApplicable() const;
    bool statisticsApplicable() const;
    void invalidateAttempts();
    void updateAttemptsActivity();
    void checkAttemptCalendar();
    void storeModules();
    QRect m_geometry;
    /// Every module key in display order; m_modules is the enabled subset.
    QStringList m_order;
    QStringList m_modules;
    QString m_form;
    bool m_visible = false;
    bool m_locked = false;
    bool m_labels = false;
    double m_opacity = kDefaultOpacity;
};
} // namespace mr
