#include "StatsModels.h"

#include "CollectorText.h"
#include "DutyCatalog.h"
#include "GameNames.h"
#include "IBackend.h"
#include "JobCatalog.h"
#include "RunStatistics.h"
#include <QUuid>

#include <QJsonArray>
#include <QFile>
#include <QJsonDocument>
#include <QJsonValue>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVariantList>

#include <algorithm>
#include <limits>
#include <utility>

namespace mr {

namespace {

qint64 completionCount(const QJsonObject &row)
{
    return qMax(static_cast<qint64>(0), row.value(QStringLiteral("completed_count")).toInteger());
}

struct MainScenarioMembership {
    QSet<qint64> contentIds;
    bool available = false;
};

const MainScenarioMembership &mainScenarioMembership()
{
    // Display classification only: never infer a roulette or create Collector data.
    static const MainScenarioMembership membership = [] {
        MainScenarioMembership result;
        QFile file(QStringLiteral(":/resources/statistics/main-scenario-membership.json"));
        if (!file.open(QIODevice::ReadOnly)) {
            qWarning("cannot open installed main-scenario membership resource");
            return result;
        }
        QJsonParseError error{};
        const QJsonObject root = QJsonDocument::fromJson(file.readAll(), &error).object();
        if (error.error != QJsonParseError::NoError
            || root.value(QStringLiteral("schema_version")).toInt() != 1
            || root.value(QStringLiteral("scope")).toString() != QLatin1String("MENTOR_COMPLETIONS")) {
            qWarning("invalid installed main-scenario membership resource");
            return result;
        }
        const QJsonArray duties = root.value(QStringLiteral("duties")).toArray();
        for (const auto &value : duties) {
            const QJsonValue id = value.toObject().value(QStringLiteral("content_id"));
            if (!id.isDouble() || id.toInteger() <= 0
                || static_cast<double>(id.toInteger()) != id.toDouble()
                || DutyCatalog::shared()->lookup(id.toVariant()).isEmpty()) {
                qWarning("main-scenario member is absent from installed duty catalogue");
                return MainScenarioMembership{};
            }
            result.contentIds.insert(id.toInteger());
        }
        result.available = !result.contentIds.isEmpty();
        return result;
    }();
    return membership;
}

/// \a history is the RunFilter part that lists the bucket's runs in 历史记录
/// (App.showHistoryForCompletions adds 通关 and the region), or empty when no
/// filter can name them: RunFilter cannot say "no category" or "none of these".
QVariantMap completionBucket(const QString &key, const QString &label, qint64 count, qint64 total,
                             const QString &token, bool unknown = false, const QVariantMap &history = {})
{
    return {{QStringLiteral("key"), key},
            {QStringLiteral("label"), label},
            {QStringLiteral("completed_count"), count},
            {QStringLiteral("share"), total > 0 ? QVariant(static_cast<double>(count) / static_cast<double>(total)) : QVariant()},
            {QStringLiteral("color_token"), token},
            {QStringLiteral("is_unknown"), unknown},
            {QStringLiteral("history_filter"), history}};
}

QVariantMap categoryHistory(const QString &category)
{
    return {{QStringLiteral("duty_category"), QVariantList{category}}};
}

/// Keep history filters independent of the order of rows in a ranking.
QVariantList sortedIds(QList<qint64> sorted)
{
    std::ranges::sort(sorted);
    QVariantList ids;
    ids.reserve(sorted.size());
    for (const qint64 id : std::as_const(sorted))
        ids.append(id);
    return ids;
}

QVariantMap contentHistory(const QSet<qint64> &contentIds)
{
    if (contentIds.isEmpty())
        return {};
    return {{QStringLiteral("content_id"), sortedIds(contentIds.values())}};
}

QString dutyCategory(const QJsonObject &row)
{
    QString category = row.value(QStringLiteral("duty_category")).toString().trimmed();
    if (category.isEmpty()) {
        category = DutyCatalog::shared()->lookup(row.value(QStringLiteral("content_id")).toVariant(), row.value(QStringLiteral("region")).toString())
                       .value(QStringLiteral("duty_category")).toString().trimmed();
    }
    // The key of the unknown bucket; categoryBreakdown() labels it for display.
    return category.isEmpty() ? QStringLiteral("未识别") : category;
}

/// Marks a duty_meta decorate() derived, so a language switch can derive it again.
constexpr QLatin1StringView kDerivedMeta("duty_meta_derived");

} // namespace

StatsRowsModel::StatsRowsModel(QObject *parent) : QAbstractListModel(parent)
{
    onLanguageChanged(this, &StatsRowsModel::retranslate);
}

void StatsRowsModel::retranslate()
{
    retranslateRows();
    if (!m_rows.isEmpty())
        Q_EMIT dataChanged(index(0), index(static_cast<int>(m_rows.size()) - 1), {RowRole});
    Q_EMIT loadErrorChanged();
    Q_EMIT countChanged();
}

void StatsRowsModel::setBackend(IBackend *backend)
{
    ++m_loadGeneration;
    m_backend = backend;
    if (m_loading) {
        m_loading = false;
        Q_EMIT loadingChanged();
    }
}

int StatsRowsModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
}

QVariant StatsRowsModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size())
        return {};
    if (role != RowRole)
        return {};
    return m_rows.at(index.row()).toVariantMap();
}

QHash<int, QByteArray> StatsRowsModel::roleNames() const
{
    return {{RowRole, QByteArrayLiteral("row")}};
}

int StatsRowsModel::distinctCount() const
{
    return qMax(m_distinctCount, static_cast<int>(m_rows.size()));
}

int StatsRowsModel::totalAttemptCount() const
{
    // The existing QML property is an int even when a synthetic sum exceeds it.
    return static_cast<int>(qMin<qint64>(m_totals.attempts, std::numeric_limits<int>::max()));
}

void StatsRowsModel::setFilter(const QVariantMap &filter)
{
    m_filter = QJsonObject::fromVariantMap(filter);
    reload();
}

QVariantMap StatsRowsModel::rowAt(int row) const
{
    if (row < 0 || row >= m_rows.size())
        return {};
    return m_rows.at(row).toVariantMap();
}

QVariantList StatsRowsModel::topRows(int limit) const
{
    QVariantList out;
    const int count = limit <= 0 ? static_cast<int>(m_rows.size())
                                 : qMin(limit, static_cast<int>(m_rows.size()));
    out.reserve(count);
    for (int i = 0; i < count; ++i)
        out.append(m_rows.at(i).toVariantMap());
    return out;
}

void StatsRowsModel::reload()
{
    const quint64 generation = ++m_loadGeneration;
    if (!m_backend)
        return;

    // Refreshing the rows already on screen for the same filter is quiet: a
    // live refresh would otherwise blank every consumer that waits for
    // !loading (the overlay's 副本统计 / 职业统计) on each run state change.
    const bool quiet = m_hasSnapshot && isStatisticsRefresh(m_loadedFilter, m_filter) && m_loadError.text().isEmpty();
    if (!quiet) {
        m_loading = true;
        Q_EMIT loadingChanged();
    }
    loadPage(generation, 1, {});
}

void StatsRowsModel::loadPage(quint64 generation, int page, QList<QJsonObject> rows, int total,
                              QString snapshot, bool canRetry)
{
    if (generation != m_loadGeneration || !m_backend)
        return;
    constexpr int pageSize = 200;
    QJsonObject payload;
    payload.insert(QStringLiteral("filter"), m_filter);
    payload.insert(QStringLiteral("page"), page);
    payload.insert(QStringLiteral("page_size"), pageSize);

    BackendReply *reply = m_backend->request(messageType(), payload);
    const QPointer<BackendReply> guard(reply);
    reply->whenDone(this,
            [this, generation, page, rows = std::move(rows), total, pageSize, guard, snapshot = std::move(snapshot), canRetry](
                bool ok, const QVariantMap &response,
                const QString &code, const QString &message) mutable {
                // A filter change or a live refresh supersedes every page of
                // the preceding request, including a failure arriving late.
                if (generation != m_loadGeneration)
                    return;
                if (!ok) {
                    failLoad(generation, code, collector_text::replyErrorText(guard, message));
                    return;
                }

                const QJsonObject object = guard ? guard->payload() : QJsonObject::fromVariantMap(response);
                const QJsonArray items = object.value(QStringLiteral("items")).toArray();
                const QJsonObject info = object.value(QStringLiteral("page_info")).toObject();
                const int reportedTotal = info.value(QStringLiteral("total")).toInt(
                    object.value(QStringLiteral("distinct_count")).toInt(static_cast<int>(items.size())));
                if (total < 0)
                    total = reportedTotal;
                const QString currentSnapshot = object.value(QStringLiteral("snapshot_id")).toString();
                if (page == 1)
                    snapshot = currentSnapshot;
                if (page > 1 && currentSnapshot != snapshot && canRetry) {
                    loadPage(generation, 1, {}, -1, {}, false);
                    return;
                }
                if ((total > pageSize && snapshot.isEmpty()) || currentSnapshot != snapshot
                    || reportedTotal != total || total < 0
                    || info.value(QStringLiteral("page")).toInt(page) != page
                    || info.value(QStringLiteral("page_size")).toInt(pageSize) != pageSize
                    || items.size() != qMin(pageSize, qMax(0, total - static_cast<int>(rows.size())))) {
                    failLoad(generation, QStringLiteral("ERR_BAD_RESPONSE"),
                             LiveText([] { return tr("统计分页在读取时发生变化，请刷新后重试。"); }));
                    return;
                }
                for (const auto &value : items)
                    rows.append(decorate(value.toObject()));
                if (rows.size() < total) {
                    // Queue the next page so a synchronously completed backend
                    // cannot recurse through an arbitrarily large catalogue.
                    QTimer::singleShot(0, this,
                        [this, generation, page, rows = std::move(rows), total, snapshot, canRetry]() mutable {
                            loadPage(generation, page + 1, std::move(rows), total, snapshot, canRetry);
                        });
                    return;
                }

                // The same snapshot again is no change: no reset, no
                // countChanged, so nothing rebuilds from it (audit 2026-12-02, I2-1).
                const bool unchanged = m_hasSnapshot && m_loadError.text().isEmpty()
                                       && m_distinctCount == total && m_rows == rows;
                const bool wasLoading = m_loading;
                m_loading = false;
                m_hasSnapshot = true;
                m_loadedFilter = m_filter;
                m_snapshotGeneration = generation;
                if (!unchanged) {
                    beginResetModel();
                    m_rows = std::move(rows);
                    m_distinctCount = total;
                    m_totals = {};
                    for (const auto &row : std::as_const(m_rows)) {
                        const int attempts = row.value(QStringLiteral("attempt_count")).toInt();
                        m_totals.maxAttempts = qMax(m_totals.maxAttempts, attempts);
                        m_totals.attempts += attempts;
                        m_totals.completed += completionCount(row);
                    }
                    endResetModel();
                }
                setLoadError({});
                if (!unchanged)
                    Q_EMIT countChanged();
                if (wasLoading)
                    Q_EMIT loadingChanged();
                if (generation == m_loadGeneration)
                    Q_EMIT snapshotReady();
            });
}

void StatsRowsModel::setLoadError(const LiveText &error)
{
    if (m_loadError.text() == error.text())
        return;
    m_loadError = error;
    Q_EMIT loadErrorChanged();
}

void StatsRowsModel::failLoad(quint64 generation, const QString &code, const LiveText &message)
{
    if (generation != m_loadGeneration)
        return;
    beginResetModel();
    m_rows.clear();
    m_distinctCount = 0;
    m_totals = {};
    m_loading = false;
    m_hasSnapshot = false;
    endResetModel();
    // Set before countChanged, so whoever rebuilds from the emptied rows can
    // tell a failed read from an answer of zero (review OD-3 / S2-2).
    setLoadError(message.isEmpty() ? LiveText::verbatim(code) : message);
    Q_EMIT countChanged();
    if (generation == m_loadGeneration) {
        Q_EMIT loadingChanged();
        Q_EMIT loadFailed(code, message.text());
    }
}

QJsonObject DungeonStatsModel::decorate(const QJsonObject &row) const
{
    // $defs/DungeonStatsRow is additionalProperties:false and carries neither
    // duty_level nor duty_expansion. The bundled catalogue fills the second line
    // of each row for display only; a value the Collector did send always wins.
    QJsonObject out = row;
    const QVariantMap catalogue =
        DutyCatalog::shared()->lookup(row.value(QStringLiteral("content_id")).toVariant(), row.value(QStringLiteral("region")).toString());

    if (!out.value(QStringLiteral("duty_level")).isDouble()
        && catalogue.contains(QStringLiteral("duty_level"))) {
        out.insert(QStringLiteral("duty_level"),
                   catalogue.value(QStringLiteral("duty_level")).toInt());
    }
    if (out.value(QStringLiteral("duty_expansion")).toString().isEmpty()
        && !catalogue.value(QStringLiteral("duty_expansion")).toString().isEmpty()) {
        out.insert(QStringLiteral("duty_expansion"),
                   catalogue.value(QStringLiteral("duty_expansion")).toString());
    }
    if (out.value(QStringLiteral("duty_name")).toString().isEmpty()
        && !catalogue.value(QStringLiteral("duty_name")).toString().isEmpty()) {
        out.insert(QStringLiteral("duty_name"),
                   catalogue.value(QStringLiteral("duty_name")).toString());
    }

    if (out.value(QStringLiteral("duty_meta")).toString().isEmpty()) {
        // The expansion as shown: the catalogue's English key in the interface
        // language (duty_expansion itself keeps the key).
        const QString expansion =
            GameNames::shared()->expansion(out.value(QStringLiteral("duty_expansion")).toString());
        const QJsonValue level = out.value(QStringLiteral("duty_level"));
        QStringList parts;
        if (!expansion.isEmpty())
            parts.append(expansion);
        if (level.isDouble())
            parts.append(tr("%1级").arg(level.toInt()));
        if (!parts.isEmpty()) {
            out.insert(QStringLiteral("duty_meta"), parts.join(QStringLiteral(" · ")));
            out.insert(kDerivedMeta, true);
        }
    }
    return out;
}

void DungeonStatsModel::retranslateRows()
{
    for (QJsonObject &row : m_rows) {
        if (!row.value(kDerivedMeta).toBool())
            continue;
        row.remove(QStringLiteral("duty_meta"));
        row.remove(kDerivedMeta);
        row = decorate(row);
    }
}

struct DungeonStatsModel::CategoryTotals {
    QJsonObject filter;
    QList<QJsonObject> ranking;
    bool needsDetails = false;
    qint64 completed = 0;
    QMap<QString, qint64> counts;
    qint64 extremeCount = 0;
    QSet<qint64> extremeIds;
    QSet<qint64> ordinaryTrialIds;
    QSet<qint64> otherCategoryIds;
    QSet<QString> unfilterableCategories;
    QSet<qint64> unfilterableTrialIds;
    bool ordinaryTrialsNumbered = true;

    void add(const QString &category, const QJsonValue &id, const QString &region, qint64 count,
             bool matchesHistory = true)
    {
        completed += count;
        const bool trial = category == QStringLiteral("讨伐歼灭战");
        // A display-only label on a shared map cannot identify a history filter.
        if (count > 0 && !matchesHistory) {
            unfilterableCategories.insert(category);
            if (trial && id.isDouble())
                unfilterableTrialIds.insert(id.toInteger());
        }
        if (trial && DutyCatalog::shared()->isExtremeTrial(id.toVariant(), region)) {
            extremeCount += count;
            if (count > 0)
                extremeIds.insert(id.toInteger());
            return;
        }
        counts[category] += count;
        if (count <= 0)
            return;
        if (trial) {
            if (id.isDouble())
                ordinaryTrialIds.insert(id.toInteger());
            else
                ordinaryTrialsNumbered = false;
        } else if (id.isDouble()) {
            otherCategoryIds.insert(id.toInteger());
        }
    }

    QVariantMap trialHistory(const QSet<qint64> &ids) const
    {
        auto history = contentHistory(ids);
        // A custom category on the same duty must not leak into a trial drill-down.
        if (ids.intersects(otherCategoryIds)) {
            if (ids.intersects(unfilterableTrialIds))
                return {};
            history.insert(QStringLiteral("duty_category"), QVariantList{QStringLiteral("讨伐歼灭战")});
        }
        return history;
    }
};

struct DungeonStatsModel::CategoryRead {
    static constexpr int fullPageSize = 200;
    int pageSize = fullPageSize;
    CategoryTotals totals;
    QSet<QUuid> seen;
    QList<QJsonObject> filters;
    qsizetype seenBeforeFilter = 0;
    // A negative key covers all rows without a content id in one region:
    // the ranking has no territory id with which to distinguish them.
    QMap<QString, QHash<qint64, qint64>> remaining;
    int expected = -1;

    void prepareFilters()
    {
        QJsonObject filter = totals.filter;
        filter.insert(QStringLiteral("result"), QJsonArray{QStringLiteral("COMPLETED")});
        // Statistics always exclude deleted runs, including when the caller's
        // original listing filter requested them.
        filter.remove(QStringLiteral("include_deleted"));
        filter.remove(QStringLiteral("deleted_only"));
        for (auto it = remaining.cbegin(); it != remaining.cend(); ++it) {
            QJsonObject scope = filter;
            scope.insert(QStringLiteral("region"), it.key());
            // No content_id can name a shared territory. Only its region needs
            // that broader read; other regions may have long unrelated histories.
            if (it->contains(-1)) {
                filters.append(scope);
                continue;
            }
            // RunFilter also resolves unique territories. Split at the contract
            // limit rather than dropping the filter for large catalogues.
            constexpr qsizetype limit = 500;
            const QVariantList ids = sortedIds(it->keys());
            for (qsizetype i = 0; i < ids.size(); i += limit) {
                scope.insert(QStringLiteral("content_id"), QJsonArray::fromVariantList(ids.mid(i, limit)));
                filters.append(scope);
            }
        }
    }
};

void DungeonStatsModel::setCategoryLoadFailed(bool failed)
{
    if (failed == m_categoryLoadFailed)
        return;
    m_categoryLoadFailed = failed;
    Q_EMIT categoryLoadFailedChanged();
}

void DungeonStatsModel::ensureCategoryBreakdown(bool active)
{
    m_categoryActive = active;
    if (!active || !m_backend || !m_hasSnapshot || m_snapshotGeneration != m_loadGeneration
        || m_categoryGeneration == m_loadGeneration)
        return;
    setCategoryLoadFailed(false);
    // Equal denominators can conceal a changed duty or category. Only an
    // unchanged ranking may keep the last full chart through a failed refresh.
    if (m_categories && (m_categories->filter != m_loadedFilter || m_categories->ranking != m_rows))
        m_categories.reset();
    m_categoryGeneration = m_loadGeneration;
    // Only a uniform chart is fully determined by the ranking. An identical
    // mixed ranking still needs its per-run categories checked on each refresh.
    if (m_categories && !m_categories->needsDetails)
        return;

    auto read = std::make_shared<CategoryRead>();
    read->totals.filter = m_loadedFilter;
    read->totals.ranking = m_rows; // Implicitly shared until the ranking changes.
    // The ranking omits territory ids. If one shared territory needs detail,
    // all unnumbered rows in that region must be counted from the same read.
    QSet<QString> byTerritory;
    for (const auto &row : std::as_const(m_rows)) {
        // A shared territory has no content id on the ranking. Even one clear
        // needs the run's territory to find its display-only common label.
        if (!row.value(QStringLiteral("content_id")).isDouble() && completionCount(row) > 0
            && row.value(QStringLiteral("duty_category")).isNull()
            && row.value(QStringLiteral("duty_name")).toString() != QStringLiteral("未知副本")
            && !row.value(QStringLiteral("region")).toString().isEmpty())
            byTerritory.insert(row.value(QStringLiteral("region")).toString());
    }
    for (const auto &row : std::as_const(m_rows)) {
        const QString region = row.value(QStringLiteral("region")).toString();
        const auto id = row.value(QStringLiteral("content_id"));
        const qint64 count = completionCount(row);
        const bool detail = id.isDouble()
            ? !region.isEmpty() && count > 1 && row.value(QStringLiteral("duty_category")).isNull()
            : byTerritory.contains(region);
        if (detail)
            read->remaining[region][id.toInteger(-1)] += count;
        else
            read->totals.add(dutyCategory(row), id, region, count);
    }
    if (read->remaining.isEmpty()) {
        m_categories = std::make_shared<CategoryTotals>(std::move(read->totals));
        return;
    }
    read->totals.needsDetails = true;
    read->prepareFilters();
    // Defer even the first page: ranking and navigation take precedence.
    QTimer::singleShot(0, this, [this, generation = m_loadGeneration, read] {
        readCategoryPage(generation, 1, read);
    });
}

void DungeonStatsModel::readCategoryPage(quint64 generation, int page, const std::shared_ptr<CategoryRead> &read)
{
    if (!m_backend || generation != m_loadGeneration)
        return;
    if (!m_categoryActive) {
        m_categoryGeneration = 0;
        return;
    }
    const int pageSize = read->pageSize;
    auto *reply = m_backend->queryRuns(read->filters.constFirst(), page, pageSize);
    reply->whenDone(this, [this, generation, page, read, pageSize, reply](bool ok, const QVariantMap &,
                                                                         const QString &, const QString &) {
        if (generation != m_loadGeneration)
            return;
        if (!ok && pageSize == CategoryRead::fullPageSize
            && reply->errorRef().toMap().value(QStringLiteral("key")).toString()
                   == QLatin1String("ipc.response_too_large")) {
            // Escaped notes and reflections can exceed 4 MiB. Resume at
            // exactly the rejected offset, retaining earlier validated pages.
            read->pageSize = 50;
            const int retryPage = ((page - 1) * pageSize / read->pageSize) + 1;
            QTimer::singleShot(0, this, [this, generation, retryPage, read] {
                readCategoryPage(generation, retryPage, read);
            });
            return;
        }
        const auto payload = reply->payload();
        const auto info = payload.value(QStringLiteral("page_info")).toObject();
        const int total = info.value(QStringLiteral("total")).toInt(-1);
        const auto items = payload.value(QStringLiteral("items")).toArray();
        if (page == 1) {
            read->expected = total;
            read->seenBeforeFilter = read->seen.size();
        }
        const qsizetype received = read->seen.size() - read->seenBeforeFilter;
        if (!ok || info.value(QStringLiteral("page")).toInt() != page
            || info.value(QStringLiteral("page_size")).toInt() != pageSize
            || total != read->expected || total <= received
            || items.size() != qMin<qsizetype>(pageSize, total - received)) {
            setCategoryLoadFailed(true);
            return;
        }
        const QString scope = read->filters.constFirst().value(QStringLiteral("region")).toString();
        auto &regionRows = read->remaining[scope];
        const auto *catalogue = DutyCatalog::shared();
        for (const auto &item : items) {
            const auto run = item.toObject();
            const QString id = run.value(QStringLiteral("run_id")).toString().toLower();
            const QUuid runId = QUuid::fromString(id);
            const QString region = run.value(QStringLiteral("region")).toString();
            // The all-zero UUID is valid. Compare the canonical spelling to
            // reject malformed ids without confusing them with that UUID.
            if (runId.toString(QUuid::WithoutBraces) != id
                || read->seen.contains(runId) || scope != region
                || run.value(QStringLiteral("result")).toString() != QLatin1String("COMPLETED")) {
                setCategoryLoadFailed(true);
                return;
            }
            read->seen.insert(runId);
            if (!isConfirmedMentor(run))
                continue;
            auto content = run.value(QStringLiteral("content_id")).toVariant();
            const int territory = run.value(QStringLiteral("territory_id")).toInt(-1);
            QVariantMap mapped;
            if (content.isNull()) {
                mapped = catalogue->uniqueDutyForTerritory(territory, region);
                content = mapped.value(QStringLiteral("content_id"));
            }
            auto remaining = regionRows.find(content.isNull() ? -1 : content.toLongLong());
            if (remaining == regionRows.end())
                continue;
            if (--remaining.value() < 0) {
                setCategoryLoadFailed(true);
                return;
            }
            // A shared zone can supply a category without naming a duty.
            // Completely unknown zones ignore even a free-text category.
            if (content.isNull())
                mapped = catalogue->rankingDuty(content, territory, region);
            const QString effective = !content.isNull() || !mapped.isEmpty()
                ? catalogue->displayedCategory(run.toVariantMap()) : QString();
            QString category = effective.trimmed();
            const bool matchesHistory = !category.isEmpty() && effective == category;
            if (category.isEmpty()) {
                if (mapped.isEmpty() && !content.isNull())
                    mapped = catalogue->rankingDuty(content, territory, region);
                category = mapped.value(QStringLiteral("duty_category")).toString().trimmed();
            }
            read->totals.add(category.isEmpty() ? QStringLiteral("未识别") : category,
                             QJsonValue::fromVariant(content), region, 1, matchesHistory);
        }
        const bool lastPage = read->seen.size() - read->seenBeforeFilter == total;
        if (lastPage) {
            read->filters.removeFirst();
            read->pageSize = CategoryRead::fullPageSize;
        }
        if (!read->filters.isEmpty()) {
            QTimer::singleShot(0, this, [this, generation, next = lastPage ? 1 : page + 1, read] {
                readCategoryPage(generation, next, read);
            });
            return;
        }
        // QueryRuns also lists unconfirmed records. Publish only complete,
        // statistics-eligible totals agreeing with this ranking's denominator.
        if (read->totals.completed != totalCompletedCount()) {
            setCategoryLoadFailed(true);
            return;
        }
        m_categories = std::make_shared<CategoryTotals>(std::move(read->totals));
        Q_EMIT categoryBreakdownChanged();
    });
}

QVariantList DungeonStatsModel::categoryBreakdown() const
{
    // Keep ordinary categories stable, retain any additional canonical category,
    // and retain the raw unknown bucket at zero; the legend controls visibility.
    const QStringList order{QStringLiteral("四人迷宫"), QStringLiteral("讨伐歼灭战"),
                            QStringLiteral("大型任务"), QStringLiteral("团队任务"),
                            QStringLiteral("行会令")};
    const QString unknown = QStringLiteral("未识别");
    const QString trials = QStringLiteral("讨伐歼灭战");
    const qint64 total = totalCompletedCount();
    CategoryTotals aggregate;
    const auto *totals = m_categoryGeneration == m_snapshotGeneration ? m_categories.get() : nullptr;
    if (!totals || totals->filter != m_loadedFilter || totals->completed != total) {
        // A modern chart never presents the ranking's representative category
        // as a result while its own read is pending or has failed.
        if (total > 0 && m_categoryGeneration == m_snapshotGeneration)
            return {};
        // Older backends and readers of the ranking alone have no detailed snapshot.
        for (const auto &row : m_rows)
            aggregate.add(dutyCategory(row), row.value(QStringLiteral("content_id")),
                          row.value(QStringLiteral("region")).toString(), completionCount(row));
        totals = &aggregate;
    }
    const auto &counts = totals->counts;
    const bool trialsByDuty = !totals->extremeIds.isEmpty() && totals->ordinaryTrialsNumbered;

    QStringList categories = order;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        if (!order.contains(it.key()) && it.key() != unknown)
            categories.append(it.key());
    }
    categories.append(unknown);
    // Theme.qml's 副本类型色, in `order`; a category outside the five takes the
    // next token round the list, as it did with the general palette.
    const QStringList tokens{QStringLiteral("dutyDungeon"), QStringLiteral("dutyTrial"),
                             QStringLiteral("dutyAlliance"), QStringLiteral("dutyRaid"),
                             QStringLiteral("dutyGuild"), QStringLiteral("dutyMainScenario")};
    QVariantList out;
    for (qsizetype i = 0; i < categories.size(); ++i) {
        const QString &category = categories.at(i);
        // Categories are the Collector's / the catalogue's (Chinese) words,
        // shown in the interface language; the unknown bucket is this
        // program's own label.
        QVariantMap history;
        if (category == trials && trialsByDuty)
            history = totals->trialHistory(totals->ordinaryTrialIds);
        else if (category != unknown && !totals->unfilterableCategories.contains(category))
            history = categoryHistory(category);
        out.append(completionBucket(category == unknown ? QStringLiteral("unknown")
                                                        : QStringLiteral("category:") + category,
                   category == unknown ? tr("未识别")
                                                        : GameNames::shared()->category(category),
                   counts.value(category), total,
                   category == unknown ? QStringLiteral("neutral500") : tokens.at(i % tokens.size()),
                   category == unknown,
                   history));
        // Insert the display-only slice without changing ordinary category
        // indices/colors. Its separate count cannot collide with a supplied
        // category label, and zero remains a known bucket with the same denominator.
        if (category == trials)
            out.append(completionBucket(QStringLiteral("trial:extreme"), tr("极神"), totals->extremeCount, total,
                                        QStringLiteral("dutyExtreme"), false, totals->trialHistory(totals->extremeIds)));
    }
    return out;
}

QVariantList DungeonStatsModel::specialDutyBreakdown() const
{
    const auto &membership = mainScenarioMembership();
    qint64 counts[4]{};
    // Both named groups use catalogue identities. The category saved on a
    // corrected or imported run can differ and belongs to the type chart.
    QSet<qint64> mainScenarioIds;
    QSet<qint64> guildhestIds;
    for (const QJsonObject &row : m_rows) {
        const QJsonValue id = row.value(QStringLiteral("content_id"));
        // The row's own region, as dutyCategory() does: a TC-only duty is no
        // 未识别 because the CN catalogue lacks it (review I2-3).
        const QVariantMap catalogue = DutyCatalog::shared()->lookup(id.toVariant(), row.value(QStringLiteral("region")).toString());
        int group = 3; // Missing/unknown identity is not evidence of an "other" duty.
        if (id.isDouble() && membership.available && membership.contentIds.contains(id.toInteger()))
            group = 0;
        else if (!catalogue.isEmpty()
                 && catalogue.value(QStringLiteral("duty_category")).toString() == QStringLiteral("行会令"))
            group = 1;
        else if (!catalogue.isEmpty() && membership.available)
            group = 2;
        const auto completed = completionCount(row);
        counts[group] += completed;
        if (group == 0 && completed > 0)
            mainScenarioIds.insert(id.toInteger());
        else if (group == 1 && completed > 0)
            guildhestIds.insert(id.toInteger());
    }
    const qint64 total = totalCompletedCount();
    // 行会令 has the colour it has in the type chart; 其他副本 is the quiet
    // neutral, so the two named groups stand out from the rest.
    return {completionBucket(QStringLiteral("main-scenario"), tr("主线副本"), counts[0], total,
                             QStringLiteral("dutyMainScenario"), false, contentHistory(mainScenarioIds)),
            completionBucket(QStringLiteral("guildhest"), tr("行会令"), counts[1], total,
                             QStringLiteral("dutyGuild"), false, contentHistory(guildhestIds)),
            completionBucket(QStringLiteral("other"), tr("其他副本"), counts[2], total, QStringLiteral("dutyOther")),
            completionBucket(QStringLiteral("unknown"), tr("未识别"), counts[3], total, QStringLiteral("neutral500"), true)};
}

QJsonObject JobStatsModel::decorate(const QJsonObject &row) const
{
    QJsonObject out = row;
    // Presentation metadata shared by the table and the role distribution.
    // Keep the received job_id and row grouping, including name-only records.
    out.insert(QStringLiteral("role_group"), roleGroupOf(row));
    return out;
}

QString JobStatsModel::roleGroupOf(const QJsonObject &row)
{
    // 1. ipc-v1's $defs/JobStatsRow has no role_group: it carries job_id and the
    //    coarse $defs/Role (TANK / HEALER / DPS / UNKNOWN). The fine group is
    //    derived from job_id, or an exact recognized name when the ID is not
    //    available. Both the table and the legend use this display projection.
    const QJsonValue jobId = row.value(QStringLiteral("job_id"));
    static const JobCatalog catalog;
    QString derived = catalog.roleGroup(jobId.toVariant(), row.value(QStringLiteral("job_name")).toString());
    if (!derived.isEmpty() && derived != QStringLiteral("未知"))
        return derived;

    // 2. Only the coarse role is known. TANK and HEALER map one-to-one; a DPS
    //    whose job the catalogue does not know stays 未知 rather than being
    //    assigned to a melee / ranged / magic bucket we cannot justify.
    const QString role = row.value(QStringLiteral("role")).toString();
    if (role == QLatin1String("TANK"))
        return QStringLiteral("坦克");
    if (role == QLatin1String("HEALER"))
        return QStringLiteral("治疗");
    return QStringLiteral("未知");
}

QVariantList JobStatsModel::roleBreakdown() const
{
    // Stable ordinary groups and a raw unknown bucket even at zero. Imported
    // crafting/gathering names can resolve to 其他; retain that group's counts
    // when present instead of dropping them from the distribution.
    QStringList order{QStringLiteral("坦克"), QStringLiteral("治疗"), QStringLiteral("近战"),
                      QStringLiteral("远程物理"), QStringLiteral("魔法"), QStringLiteral("未知")};
    struct RoleTotals {
        int attempts = 0;
        QSet<qint64> played;
    };
    QHash<QString, RoleTotals> totals;
    for (const QJsonObject &row : m_rows) {
        // decorate() already resolved this job for the table.
        const auto group = row.value(QStringLiteral("role_group")).toString();
        auto &role = totals[group];
        const int count = row.value(QStringLiteral("attempt_count")).toInt();
        role.attempts += count;
        // A name-only or unknown job has no history filter.
        const QJsonValue id = row.value(QStringLiteral("job_id"));
        if (count > 0 && id.isDouble() && group != QStringLiteral("未知"))
            role.played.insert(id.toInteger());
    }
    if (totals.contains(QStringLiteral("其他")))
        order.insert(order.size() - 1, QStringLiteral("其他"));

    QVariantList out;
    for (const QString &group : order) {
        const auto role = totals.value(group);
        const auto jobIds = sortedIds(role.played.values());
        QVariantMap entry;
        entry.insert(QStringLiteral("role_group"), group);
        entry.insert(QStringLiteral("attempt_count"), role.attempts);
        entry.insert(QStringLiteral("color_token"), JobCatalog::tokenForRoleGroup(group));
        entry.insert(QStringLiteral("history_filter"),
                     jobIds.isEmpty() ? QVariantMap() : QVariantMap{{QStringLiteral("job_id"), jobIds}});
        out.append(entry);
    }
    return out;
}

} // namespace mr
