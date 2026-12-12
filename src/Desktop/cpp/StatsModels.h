#pragma once

// ---------------------------------------------------------------------------
// Read-only list models over the statistics responses.
//
// Both models expose one role, "row", holding the whole record as a map, so
// the QML side reads the very field names of contracts/ipc-v1.schema.json.
// ---------------------------------------------------------------------------

#include <QAbstractListModel>
#include <QJsonObject>
#include <QQmlEngine>
#include <QVariantMap>
#include <memory>

#include "LiveText.h"

namespace mr {

class IBackend;

/// Fetch every statistics page, then publish one complete snapshot.
class StatsRowsModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(int count READ rowCountProperty NOTIFY countChanged)
    /// How many distinct rows exist server-side, not how many this page holds.
    /// Reads $defs/DungeonStats.distinct_count when the Collector sends it and
    /// falls back to page_info.total. Top-N is applied to the complete snapshot.
    Q_PROPERTY(int distinctCount READ distinctCount NOTIFY countChanged)
    Q_PROPERTY(int maxAttemptCount READ maxAttemptCount NOTIFY countChanged)
    Q_PROPERTY(int totalAttemptCount READ totalAttemptCount NOTIFY countChanged)
    Q_PROPERTY(bool loading READ isLoading NOTIFY loadingChanged)
    /// Why the last read failed, or empty after an answer. While it is set the
    /// counts are not a result, and the page must not show them as one.
    Q_PROPERTY(QString loadError READ loadError NOTIFY loadErrorChanged)

public:
    enum Roles : quint16 { RowRole = Qt::UserRole + 1 };

    explicit StatsRowsModel(QObject *parent = nullptr);

    void setBackend(IBackend *backend);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int rowCountProperty() const { return static_cast<int>(m_rows.size()); }
    int distinctCount() const;
    /// Largest attempt_count in the set, for bar scaling. At least 1.
    int maxAttemptCount() const { return m_totals.maxAttempts; }
    /// Sum of attempt_count over every row, for share percentages.
    int totalAttemptCount() const;
    bool isLoading() const { return m_loading; }
    QString loadError() const { return m_loadError.text(); }
    Q_INVOKABLE QVariantMap rowAt(int row) const;
    /// The first \a limit rows, for a "Top N" view.
    Q_INVOKABLE QVariantList topRows(int limit) const;

public Q_SLOTS:
    void setFilter(const QVariantMap &filter);
    void reload();

Q_SIGNALS:
    void countChanged();
    /// A complete read, including a quiet refresh whose aggregate rows are identical.
    void snapshotReady();
    void loadingChanged();
    void loadFailed(const QString &code, const QString &message);
    void loadErrorChanged();

protected:
    /// Message type this model requests, e.g. "GetDungeonStats".
    virtual QString messageType() const = 0;

    /// Joins the bundled duty catalogue into one statistics row: duty_level,
    /// duty_expansion and the derived duty_meta the table shows under the
    /// name. Overridden as a no-op where it does not apply.
    virtual QJsonObject decorate(const QJsonObject &row) const { return row; }
    /// After a language switch: rebuild whatever text decorate() wrote into the
    /// held rows. Nothing by default.
    virtual void retranslateRows() {}

    quint64 m_loadGeneration = 0;
    quint64 m_snapshotGeneration = 0;
    IBackend *m_backend = nullptr;
    QList<QJsonObject> m_rows;
    // Published together with m_rows. Every bar reads the same denominators.
    struct {
        int maxAttempts = 1;
        qint64 attempts = 0;
        qint64 completed = 0;
    } m_totals;
    QJsonObject m_filter;
    int m_distinctCount = 0;
    bool m_loading = false;
    /// m_rows is a complete answer for m_loadedFilter; a refresh of the same
    /// filter is then quiet and an identical answer changes nothing.
    bool m_hasSnapshot = false;
    QJsonObject m_loadedFilter;
    /// A recipe, so a language switch re-renders it (LiveText.h).
    LiveText m_loadError;

private:
    void loadPage(quint64 generation, int page, QList<QJsonObject> rows, int total = -1,
                  QString snapshot = {}, bool canRetry = true);
    void failLoad(quint64 generation, const QString &code, const LiveText &message);
    void setLoadError(const LiveText &error);
    /// Re-announce the rows and the error after a language switch, so pages that
    /// cache rows or breakdowns (they reload on countChanged) read them again.
    void retranslate();
};

class DungeonStatsModel : public StatsRowsModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("DungeonStatsModel is provided by the application controller")
    Q_PROPERTY(qint64 totalCompletedCount READ totalCompletedCount NOTIFY countChanged)
    Q_PROPERTY(bool categoryLoadFailed READ categoryLoadFailed NOTIFY categoryLoadFailedChanged)

public:
    using StatsRowsModel::StatsRowsModel;

    /// 全部已发布统计行的通关次数；不受页面 Top-N 选择影响。
    qint64 totalCompletedCount() const { return m_totals.completed; }
    /// 按返回的副本类型聚合通关次数，缺类型时查本地目录，仍未知则单列。
    /// 讨伐中由目录稳定身份确认的极神另列互斥桶，排除幻巧，不改原记录类型。
    /// 桶含稳定 key、翻译后的 label、completed_count、share 和 color_token；
    /// 分母为全部通关次数，零时 share 为空。页面偏好只保存 key，不保存 label。
    Q_INVOKABLE QVariantList categoryBreakdown() const;
    /// Only a visible composition chart needs the completed runs behind the ranking.
    Q_INVOKABLE void ensureCategoryBreakdown(bool active);
    bool categoryLoadFailed() const { return m_categoryLoadFailed; }
    /// 导随通关中的主线三本、行会令、其他和未知，始终保留四个桶。
    /// 主线仅使用安装资源的 content_id 成员表，行会令使用本地目录类型。
    /// 桶结构与 categoryBreakdown 相同，key 不随语言、计数或排序改变。
    Q_INVOKABLE QVariantList specialDutyBreakdown() const;

protected:
    QString messageType() const override { return QStringLiteral("GetDungeonStats"); }
    QJsonObject decorate(const QJsonObject &row) const override;
    void retranslateRows() override;

Q_SIGNALS:
    void categoryBreakdownChanged();
    void categoryLoadFailedChanged();

private:
    struct CategoryRead;
    struct CategoryTotals;
    void readCategoryPage(quint64 generation, int page, const std::shared_ptr<CategoryRead> &read);
    void setCategoryLoadFailed(bool failed);
    bool m_categoryLoadFailed = false;
    bool m_categoryActive = false;
    quint64 m_categoryGeneration = 0;
    std::shared_ptr<const CategoryTotals> m_categories;
};

class JobStatsModel : public StatsRowsModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("JobStatsModel is provided by the application controller")

public:
    using StatsRowsModel::StatsRowsModel;

    /// Aggregation by role group, for the donut chart and its legend. Each entry
    /// carries `history_filter`: the group's played jobs as a RunFilter part
    /// (`job_id`), empty when no filter can name its runs.
    Q_INVOKABLE QVariantList roleBreakdown() const;

    /// The prototype's fine-grained Chinese role group for one $defs/JobStatsRow.
    /// Public so the unit tests can pin the contract-to-legend mapping.
    static QString roleGroupOf(const QJsonObject &row);

protected:
    QString messageType() const override { return QStringLiteral("GetJobStats"); }
    QJsonObject decorate(const QJsonObject &row) const override;
};

} // namespace mr
