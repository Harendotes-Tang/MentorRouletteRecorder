#include "StatsModels.h"

#include "CollectorText.h"
#include "DutyCatalog.h"
#include "GameNames.h"
#include "IBackend.h"
#include "JobCatalog.h"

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

/// The duties themselves, in ascending order so the same rows always give the
/// same filter. No ids, no filter.
QVariantMap contentHistory(const QSet<qint64> &contentIds)
{
    if (contentIds.isEmpty())
        return {};
    QList<qint64> sorted(contentIds.cbegin(), contentIds.cend());
    std::ranges::sort(sorted);
    QVariantList ids;
    for (const qint64 id : std::as_const(sorted))
        ids.append(id);
    return {{QStringLiteral("content_id"), ids}};
}

QString dutyCategory(const QJsonObject &row)
{
    QString category = row.value(QStringLiteral("duty_category")).toString().trimmed();
    if (category.isEmpty()) {
        category = DutyCatalog::shared()->lookup(row.value(QStringLiteral("content_id")).toVariant(), row.value(QStringLiteral("region")).toString())
                       .value(QStringLiteral("duty_category")).toString().trimmed();
    }
    // The key of the unknown bucket; categoryBreakdown() labels it for display.
    return category.isEmpty() ? QString::fromUtf8("未识别") : category;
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

int StatsRowsModel::maxAttemptCount() const
{
    int max = 1;
    for (const QJsonObject &row : m_rows)
        max = qMax(max, row.value(QStringLiteral("attempt_count")).toInt());
    return max;
}

int StatsRowsModel::totalAttemptCount() const
{
    int total = 0;
    for (const QJsonObject &row : m_rows)
        total += row.value(QStringLiteral("attempt_count")).toInt();
    return total;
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
    const bool quiet = m_hasSnapshot && m_loadedFilter == m_filter && m_loadError.text().isEmpty();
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

                const QJsonObject object = QJsonObject::fromVariantMap(response);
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
                if (!unchanged) {
                    beginResetModel();
                    m_rows = std::move(rows);
                    m_distinctCount = total;
                    endResetModel();
                }
                setLoadError({});
                if (!unchanged)
                    Q_EMIT countChanged();
                if (wasLoading)
                    Q_EMIT loadingChanged();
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

qint64 DungeonStatsModel::totalCompletedCount() const
{
    qint64 total = 0;
    for (const QJsonObject &row : m_rows)
        total += completionCount(row);
    return total;
}

QVariantList DungeonStatsModel::categoryBreakdown() const
{
    // Keep ordinary categories stable, retain any additional canonical category,
    // and retain the raw unknown bucket at zero; the legend controls visibility.
    const QStringList order{QString::fromUtf8("四人迷宫"), QString::fromUtf8("讨伐歼灭战"),
                            QString::fromUtf8("大型任务"), QString::fromUtf8("团队任务"),
                            QString::fromUtf8("行会令")};
    QMap<QString, qint64> counts;
    for (const QString &category : order)
        counts.insert(category, 0);
    const QString unknown = QString::fromUtf8("未识别"); // key; labelled below
    counts.insert(unknown, 0);
    qint64 extremeCount = 0;
    const QString trials = QString::fromUtf8("讨伐歼灭战");
    // 极神 is no category a RunFilter knows, so its runs are listed by duty; once
    // it holds any, so are the remaining trials, which the category alone would
    // list together with them. A trial row without a number keeps the category.
    QSet<qint64> extremeIds;
    QSet<qint64> ordinaryTrialIds;
    bool ordinaryTrialsNumbered = true;
    for (const QJsonObject &row : m_rows) {
        const QString category = dutyCategory(row);
        const qint64 completions = completionCount(row);
        const QJsonValue id = row.value(QStringLiteral("content_id"));
        if (category == trials
            && DutyCatalog::shared()->isExtremeTrial(id.toVariant(), row.value(QStringLiteral("region")).toString())) {
            extremeCount += completions;
            if (completions > 0)
                extremeIds.insert(id.toInteger());
        } else {
            counts[category] += completions;
            if (category == trials && completions > 0) {
                if (id.isDouble())
                    ordinaryTrialIds.insert(id.toInteger());
                else
                    ordinaryTrialsNumbered = false;
            }
        }
    }
    const bool trialsByDuty = !extremeIds.isEmpty() && ordinaryTrialsNumbered;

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
    const qint64 total = totalCompletedCount();
    QVariantList out;
    for (qsizetype i = 0; i < categories.size(); ++i) {
        const QString &category = categories.at(i);
        // Categories are the Collector's / the catalogue's (Chinese) words,
        // shown in the interface language; the unknown bucket is this
        // program's own label.
        QVariantMap history;
        if (category != unknown)
            history = category == trials && trialsByDuty ? contentHistory(ordinaryTrialIds) : categoryHistory(category);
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
            out.append(completionBucket(QStringLiteral("trial:extreme"), tr("极神"), extremeCount, total,
                                        QStringLiteral("dutyExtreme"), false, contentHistory(extremeIds)));
    }
    return out;
}

QVariantList DungeonStatsModel::specialDutyBreakdown() const
{
    const auto &membership = mainScenarioMembership();
    qint64 counts[4]{};
    // 主线副本 is a list of duties, so the same duties are what lists its runs;
    // 行会令 is the category it is in the type chart; 其他副本 is "neither",
    // which no filter says.
    QSet<qint64> mainScenarioIds;
    for (const QJsonObject &row : m_rows) {
        const QJsonValue id = row.value(QStringLiteral("content_id"));
        // The row's own region, as dutyCategory() does: a TC-only duty is no
        // 未识别 because the CN catalogue lacks it (review I2-3).
        const QVariantMap catalogue = DutyCatalog::shared()->lookup(id.toVariant(), row.value(QStringLiteral("region")).toString());
        int group = 3; // Missing/unknown identity is not evidence of an "other" duty.
        if (id.isDouble() && membership.available && membership.contentIds.contains(id.toInteger()))
            group = 0;
        else if (!catalogue.isEmpty()
                 && catalogue.value(QStringLiteral("duty_category")).toString() == QString::fromUtf8("行会令"))
            group = 1;
        else if (!catalogue.isEmpty() && membership.available)
            group = 2;
        counts[group] += completionCount(row);
        if (group == 0 && completionCount(row) > 0)
            mainScenarioIds.insert(id.toInteger());
    }
    const qint64 total = totalCompletedCount();
    // 行会令 has the colour it has in the type chart; 其他副本 is the quiet
    // neutral, so the two named groups stand out from the rest.
    return {completionBucket(QStringLiteral("main-scenario"), tr("主线副本"), counts[0], total,
                             QStringLiteral("dutyMainScenario"), false, contentHistory(mainScenarioIds)),
            completionBucket(QStringLiteral("guildhest"), tr("行会令"), counts[1], total,
                             QStringLiteral("dutyGuild"), false, categoryHistory(QString::fromUtf8("行会令"))),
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
    if (!derived.isEmpty() && derived != QString::fromUtf8("未知"))
        return derived;

    // 2. Only the coarse role is known. TANK and HEALER map one-to-one; a DPS
    //    whose job the catalogue does not know stays 未知 rather than being
    //    assigned to a melee / ranged / magic bucket we cannot justify.
    const QString role = row.value(QStringLiteral("role")).toString();
    if (role == QLatin1String("TANK"))
        return QString::fromUtf8("坦克");
    if (role == QLatin1String("HEALER"))
        return QString::fromUtf8("治疗");
    return QString::fromUtf8("未知");
}

QVariantList JobStatsModel::roleBreakdown() const
{
    // Stable ordinary groups and a raw unknown bucket even at zero. Imported
    // crafting/gathering names can resolve to 其他; retain that group's counts
    // when present instead of dropping them from the distribution.
    QStringList order{QString::fromUtf8("坦克"), QString::fromUtf8("治疗"), QString::fromUtf8("近战"),
                      QString::fromUtf8("远程物理"), QString::fromUtf8("魔法"), QString::fromUtf8("未知")};
    for (const QJsonObject &row : m_rows) {
        if (roleGroupOf(row) == QString::fromUtf8("其他")) {
            order.insert(order.size() - 1, QString::fromUtf8("其他"));
            break;
        }
    }

    QVariantList out;
    for (const QString &group : order) {
        int attempts = 0;
        // What lists the group's runs in 历史记录: its jobs that were played, in
        // ascending order. A row known by name only has no number to filter
        // by, and 未知 is "no job", which no filter says.
        QSet<qint64> played;
        for (const QJsonObject &row : m_rows) {
            if (roleGroupOf(row) != group)
                continue;
            const int count = row.value(QStringLiteral("attempt_count")).toInt();
            attempts += count;
            const QJsonValue id = row.value(QStringLiteral("job_id"));
            if (count > 0 && id.isDouble() && group != QString::fromUtf8("未知"))
                played.insert(id.toInteger());
        }
        QList<qint64> sorted(played.cbegin(), played.cend());
        std::ranges::sort(sorted);
        QVariantList jobIds;
        for (const qint64 id : std::as_const(sorted))
            jobIds.append(id);
        QVariantMap entry;
        entry.insert(QStringLiteral("role_group"), group);
        entry.insert(QStringLiteral("attempt_count"), attempts);
        entry.insert(QStringLiteral("color_token"), JobCatalog::tokenForRoleGroup(group));
        entry.insert(QStringLiteral("history_filter"),
                     jobIds.isEmpty() ? QVariantMap() : QVariantMap{{QStringLiteral("job_id"), jobIds}});
        out.append(entry);
    }
    return out;
}

} // namespace mr
