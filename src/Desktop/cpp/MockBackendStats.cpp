// ---------------------------------------------------------------------------
// MockBackend, part two: filtering, paging and the statistics.
//
// Every number produced here follows docs/statistics-definitions.md literally;
// the awkward parts carry the section number they come from.
// ---------------------------------------------------------------------------

#include "MockBackend.h"
#include "DutyCatalog.h"
#include "JobCatalog.h"
#include "MockData.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QHash>
#include <QJsonDocument>
#include <QJsonValue>
#include <QMap>
#include <QSet>
#include <QTimeZone>
#include <QUuid>

#include <algorithm>
#include <limits>

using namespace mr::mock;

namespace {

bool matchesStringArray(const QJsonObject &filter, const QString &key,
                        const QJsonValue &value)
{
    const QJsonArray allowed = filter.value(key).toArray();
    if (allowed.isEmpty())
        return true;
    return std::ranges::any_of(allowed, [&value](const auto &entry) { return entry == value; });
}

bool matchesIntArray(const QJsonObject &filter, const QString &key,
                     const QJsonValue &value)
{
    const QJsonArray allowed = filter.value(key).toArray();
    if (allowed.isEmpty())
        return true;
    return std::ranges::any_of(allowed, [&value](const auto &entry) {
        return value.isNull() ? entry.isNull() : entry.toInt(-1) == value.toInt(-2);
    });
}

/// DutyCatalog.UniqueTerritoriesOf: the zones of the duties asked for that host that duty
/// and no other. A run that observed only such a zone is a run of that duty.
QSet<qint64> zonesOfOnly(const QJsonArray &contentIds, const QString &region)
{
    QSet<qint64> wanted;
    for (const auto &id : contentIds) {
        if (id.isDouble())
            wanted.insert(static_cast<qint64>(id.toDouble()));
    }
    if (wanted.isEmpty())
        return {};
    QHash<qint64, QSet<qint64>> dutiesByZone;
    const QVariantList duties = mr::DutyCatalog::shared()->allDuties(region);
    for (const QVariant &row : duties) {
        const QVariantMap duty = row.toMap();
        const QVariant zone = duty.value(QStringLiteral("territory_id"));
        if (zone.isValid())
            dutiesByZone[zone.toLongLong()].insert(duty.value(QStringLiteral("content_id")).toLongLong());
    }
    QSet<qint64> zones;
    for (auto it = dutiesByZone.constBegin(); it != dutiesByZone.constEnd(); ++it) {
        if (it.value().size() == 1 && wanted.contains(*it.value().constBegin()))
            zones.insert(it.key());
    }
    return zones;
}

/// RunFilterSql.AddContentIds: content_id IN (...), or - for a run that carries no
/// content id, because capture never back-infers one - a zone that hosts one of those
/// duties alone. A zone several duties share is never expanded (review S33-1).
bool matchesContentIds(const QJsonObject &filter, const QSet<qint64> &dutyZones,
                       const QJsonObject &run)
{
    if (matchesIntArray(filter, QStringLiteral("content_id"), run.value(QStringLiteral("content_id"))))
        return true;
    const QJsonValue zone = run.value(QStringLiteral("territory_id"));
    return run.value(QStringLiteral("content_id")).isNull() && zone.isDouble()
           && dutyZones.contains(static_cast<qint64>(zone.toDouble()));
}

QJsonValue fieldForSort(const QJsonObject &run, const QString &field)
{
    if (field == QLatin1String("history_date")) {
        for (const QString &key : {QStringLiteral("matched_at_utc"), QStringLiteral("entered_at_utc"), QStringLiteral("ended_at_utc")})
            if (run.value(key).isString()) return run.value(key);
        const QJsonObject source = run.value(QStringLiteral("import_metadata")).toObject();
        if (source.value(QStringLiteral("source_recorded_at_utc")).isString())
            return source.value(QStringLiteral("source_recorded_at_utc"));
        const QString raw = source.value(QStringLiteral("source_recorded_at")).toString();
        QDate date = QDate::fromString(raw, QStringLiteral("yyyy-MM-dd"));
        if (!date.isValid()) date = QDate::fromString(raw, QStringLiteral("yyyy/M/d"));
        if (!date.isValid()) date = QDate::fromString(raw, QStringLiteral("yyyy.M.d"));
        if (date.isValid()) return date.toString(QStringLiteral("yyyy-MM-dd")) + QStringLiteral("T00:00:00.000Z");
        return {QJsonValue::Null};
    }
    return run.value(field);
}

/// The raw source day has calendar semantics only when no actual/source instant exists.
QDate sourceCalendarDay(const QJsonObject &run)
{
    for (const QString &key : {QStringLiteral("matched_at_utc"), QStringLiteral("entered_at_utc"), QStringLiteral("ended_at_utc")})
        if (run.value(key).isString()) return {};
    const QJsonObject source = run.value(QStringLiteral("import_metadata")).toObject();
    if (source.value(QStringLiteral("source_recorded_at_utc")).isString()) return {};
    const QString raw = source.value(QStringLiteral("source_recorded_at")).toString();
    QDate date = QDate::fromString(raw, QStringLiteral("yyyy-MM-dd"));
    if (!date.isValid()) date = QDate::fromString(raw, QStringLiteral("yyyy/M/d"));
    if (!date.isValid()) date = QDate::fromString(raw, QStringLiteral("yyyy.M.d"));
    return date;
}

/// RunRepository.Query: ORDER BY (field IS NULL), field <direction>, run_id -
/// a missing value sorts last whichever way the list runs, and run_id breaks
/// ties (review OJ-6). A date-only record sorts from the first instant of its
/// day in \a zone, the 显示时区 the Desktop sent (RunFilterSql.HistorySortDateExpression).
bool sortsBefore(const QJsonObject &a, const QJsonObject &b, const QString &field, bool ascending,
                 const QTimeZone &zone)
{
    const auto sortValue = [&field, &zone](const QJsonObject &run) {
        if (field == QLatin1String("history_date")) {
            const QDate sourceDay = sourceCalendarDay(run);
            if (sourceDay.isValid())
                return QJsonValue(isoUtc(sourceDay.startOfDay(zone)));
        }
        return fieldForSort(run, field);
    };
    const QJsonValue left = sortValue(a);
    const QJsonValue right = sortValue(b);

    if (left.isNull() != right.isNull())
        return right.isNull();
    if (!left.isNull()) {
        const bool numeric = left.isDouble() && right.isDouble();
        const bool less = numeric ? left.toDouble() < right.toDouble()
                                  : left.toString() < right.toString();
        const bool greater = numeric ? right.toDouble() < left.toDouble()
                                     : right.toString() < left.toString();
        if (less != greater)
            return ascending ? less : greater;
    }
    return a.value(QStringLiteral("run_id")).toString() < b.value(QStringLiteral("run_id")).toString();
}

/// docs/statistics-definitions.md 8 - only COMPLETED runs with a plausible,
/// non-negative duration and a correctly ordered pair of timestamps.
bool countsTowardsAverageDuration(const QJsonObject &run)
{
    if (run.value(QStringLiteral("result")).toString() != QLatin1String("COMPLETED"))
        return false;
    const QJsonValue duration = run.value(QStringLiteral("duration_ms"));
    if (duration.isNull() || duration.toDouble(-1.0) < 0.0)
        return false;
    const QDateTime entered = fromIso(run.value(QStringLiteral("entered_at_utc")));
    const QDateTime ended = fromIso(run.value(QStringLiteral("ended_at_utc")));
    if (!entered.isValid() || !ended.isValid())
        return false;
    return entered <= ended;
}

/// The jobs of data/jobs/jobs.json that carry approved Chinese aliases (aliases_zh): the only
/// ones JobCatalog.FindByChineseSearchText expands. The Desktop does not bundle that file, so
/// the mock keeps this copy of those rows.
struct AliasedJob
{
    int id;
    const char *nameZh;
    const char *nameEn;
    const char *abbreviation;
    const char *aliases[2];
};

const AliasedJob kAliasedJobs[] = {
    {.id = 22, .nameZh = "龙骑士", .nameEn = "dragoon", .abbreviation = "DRG", .aliases = {"龙骑", nullptr}},
    {.id = 23, .nameZh = "吟游诗人", .nameEn = "bard", .abbreviation = "BRD", .aliases = {"诗人", nullptr}},
    {.id = 24, .nameZh = "白魔法师", .nameEn = "white mage", .abbreviation = "WHM", .aliases = {"白魔", nullptr}},
    {.id = 25, .nameZh = "黑魔法师", .nameEn = "black mage", .abbreviation = "BLM", .aliases = {"黑魔", nullptr}},
    {.id = 27, .nameZh = "召唤师", .nameEn = "summoner", .abbreviation = "SMN", .aliases = {"召唤", nullptr}},
    {.id = 31, .nameZh = "机工士", .nameEn = "machinist", .abbreviation = "MCH", .aliases = {"机工", nullptr}},
    {.id = 32, .nameZh = "暗黑骑士", .nameEn = "dark knight", .abbreviation = "DRK", .aliases = {"暗骑", "黑骑"}},
    {.id = 33, .nameZh = "占星术士", .nameEn = "astrologian", .abbreviation = "AST", .aliases = {"占星", nullptr}},
    {.id = 35, .nameZh = "赤魔法师", .nameEn = "red mage", .abbreviation = "RDM", .aliases = {"赤魔", nullptr}},
    {.id = 36, .nameZh = "青魔法师", .nameEn = "blue mage", .abbreviation = "BLU", .aliases = {"青魔", nullptr}},
    {.id = 37, .nameZh = "绝枪战士", .nameEn = "gunbreaker", .abbreviation = "GNB", .aliases = {"绝枪", "枪刃"}},
    {.id = 39, .nameZh = "钐镰客", .nameEn = "reaper", .abbreviation = "RPR", .aliases = {"钐镰", "镰刀"}},
    {.id = 41, .nameZh = "蝰蛇剑士", .nameEn = "viper", .abbreviation = "VPR", .aliases = {"蝰蛇", nullptr}},
    {.id = 42, .nameZh = "绘灵法师", .nameEn = "pictomancer", .abbreviation = "PCT", .aliases = {"绘灵", "画家"}},
    {.id = 43, .nameZh = "驯兽师", .nameEn = "beastmaster", .abbreviation = "BST", .aliases = {"驯兽", nullptr}},
};

bool sameText(const QString &text, const char *name)
{
    return name && text.compare(QString::fromUtf8(name), Qt::CaseInsensitive) == 0;
}

/// RunFilterSql.AddChineseJobMatch: a search for one job's full Chinese name or Chinese alias
/// also finds that job's runs - by job_id, or by any of the job's names when job_id is null.
bool matchesChineseJob(const QJsonObject &run, const QString &text)
{
    const AliasedJob *found = nullptr;
    for (const AliasedJob &job : kAliasedJobs) {
        if (sameText(text, job.nameZh) || sameText(text, job.aliases[0]) || sameText(text, job.aliases[1])) {
            if (found)
                return false;
            found = &job;
        }
    }
    if (!found)
        return false;
    const QJsonValue jobId = run.value(QStringLiteral("job_id"));
    if (!jobId.isNull() && !jobId.isUndefined())
        return jobId.toInt() == found->id;
    const QString name = run.value(QStringLiteral("job_name")).toString();
    return sameText(name, found->nameZh) || sameText(name, found->nameEn) || sameText(name, found->abbreviation)
        || sameText(name, found->aliases[0]) || sameText(name, found->aliases[1]);
}

} // namespace

namespace mr {

// ---------------------------------------------------------------------------
// Candidate selection
// ---------------------------------------------------------------------------

QList<QJsonObject> MockBackend::selectRuns(const QJsonObject &filter,
                                           bool forStatistics) const
{
    const bool deletedOnly = !forStatistics && filter.value(QStringLiteral("deleted_only")).toBool(false);
    const bool includeDeleted =
        !forStatistics && (deletedOnly || filter.value(QStringLiteral("include_deleted")).toBool(false));
    const bool correctedOnly = filter.value(QStringLiteral("corrected_only")).toBool(false);
    const bool withReflection = filter.value(QStringLiteral("with_reflection")).toBool(false);
    const QString text = filter.value(QStringLiteral("text")).toString().trimmed();
    const QString nameText = filter.value(QStringLiteral("name_text")).toString().trimmed();
    // RunFilterSql: reflection_text is a substring of the reflection's body, OR with
    // the other text fields; a run without a reflection never matches it.
    const QString reflectionText = filter.value(QStringLiteral("reflection_text")).toString().trimmed();
    // RunFilterSql: name_exact matches duty_name or job_name by equality.
    QSet<QString> nameExact;
    const QJsonArray exactNames = filter.value(QStringLiteral("name_exact")).toArray();
    for (const auto &name : exactNames) {
        if (!name.toString().isEmpty())
            nameExact.insert(name.toString());
    }

    const QString dateField = filter.value(QStringLiteral("date_field"))
                                  .toString(QStringLiteral("entered_at_utc"));
    const QDateTime from = fromIso(filter.value(QStringLiteral("from_utc")));
    const QDateTime to = fromIso(filter.value(QStringLiteral("to_utc")));
    const QDate fromDay = QDate::fromString(filter.value(QStringLiteral("history_from_day")).toString(), Qt::ISODate);
    const QDate toDay = QDate::fromString(filter.value(QStringLiteral("history_to_day")).toString(), Qt::ISODate);
    const QString region = filter.value(QStringLiteral("region")).toString();
    QHash<QString, QSet<qint64>> contentZones;
    // RunFilterSql: pending_review true is the actionable review list, and imported
    // history - source IMPORT, import metadata, or an IMPORT creation revision - is never
    // on it (RunFilterSql.ImportedHistoryPredicate).
    const bool reviewList = filter.value(QStringLiteral("pending_review")).toBool(false);
    QSet<QString> importedByRevision;
    if (reviewList) {
        for (const auto &value : m_revisions) {
            const QJsonObject revision = value.toObject();
            if (revision.value(QStringLiteral("revision")).toInt() == 1
                && revision.value(QStringLiteral("change_kind")).toString() == QLatin1String("IMPORT"))
                importedByRevision.insert(revision.value(QStringLiteral("run_id")).toString());
        }
    }

    QList<QJsonObject> selected;
    selected.reserve(m_runs.size());

    for (const auto &value : m_runs) {
        const QJsonObject run = value.toObject();

        const QString owner = runRegion(run);
        if (!region.isEmpty() && owner != region)
            continue;
        if (!runMatchesProfileFilter(run, filter))
            continue;
        if (!contentZones.contains(owner))
            contentZones.insert(owner, zonesOfOnly(filter.value(QStringLiteral("content_id")).toArray(), owner));
        // Soft-deleted runs never take part in a statistic, whatever the
        // filter says (docs/statistics-definitions.md 0).
        if ((isSoftDeleted(run) && !includeDeleted) || (deletedOnly && !isSoftDeleted(run)))
            continue;
        if (!matchesStringArray(filter, QStringLiteral("run_id"), run.value(QStringLiteral("run_id"))))
            continue;
        if (forStatistics && !isConfirmedMentor(run))
            continue;
        // RunFilterSql: an automatic run still in flight - UNKNOWN, no end, no review
        // flag - has no outcome yet and counts in no statistic. One crash recovery
        // handed to the player (pending_review) is over and does (review DT4-X4).
        if (forStatistics && run.value(QStringLiteral("source")).toString() == QLatin1String("AUTO_NETWORK")
            && run.value(QStringLiteral("result")).toString() == QLatin1String("UNKNOWN")
            && !run.value(QStringLiteral("ended_at_utc")).isString()
            && !run.value(QStringLiteral("pending_review")).toBool(false)) {
            continue;
        }
        if (correctedOnly && !run.value(QStringLiteral("manually_corrected")).toBool(false))
            continue;
        // 待复核: $defs/RunFilter.pending_review has no default. true keeps the
        // flagged runs, false keeps the others, and only an omitted key is no
        // constraint (RunFilterSql; review OJ-6).
        const QJsonValue pendingReview = filter.value(QStringLiteral("pending_review"));
        if (pendingReview.isBool()
            && run.value(QStringLiteral("pending_review")).toBool(false) != pendingReview.toBool()) {
            continue;
        }
        if (reviewList
            && (run.value(QStringLiteral("source")).toString() == QLatin1String("IMPORT")
                || run.value(QStringLiteral("import_metadata")).isObject()
                || importedByRevision.contains(run.value(QStringLiteral("run_id")).toString()))) {
            continue;
        }
        // 有心得: the chip narrows the list to runs carrying a reflection; it
        // never widens it, so a false value is simply no filter at all.
        if (withReflection && !run.value(QStringLiteral("reflection")).isObject())
            continue;
        // 中途加入: true lists the runs recorded as joined in progress, false the ones
        // recorded as entered at the start; a run that says nothing matches neither.
        const QJsonValue joinedFilter = filter.value(QStringLiteral("joined_in_progress"));
        if (joinedFilter.isBool()) {
            const QJsonValue joined = run.value(QStringLiteral("joined_in_progress"));
            if (!joined.isBool() || joined.toBool() != joinedFilter.toBool())
                continue;
        }

        if (from.isValid() || to.isValid()) {
            const QDateTime moment = fromIso(fieldForSort(run, dateField));
            const QDate calendar = dateField == QLatin1String("history_date") ? sourceCalendarDay(run) : QDate();
            if (!moment.isValid())
                continue;
            if (from.isValid() && (calendar.isValid() && fromDay.isValid() ? calendar < fromDay : moment < from))
                continue;
            if (to.isValid() && (calendar.isValid() && toDay.isValid() ? calendar > toDay : moment > to))
                continue;
        }

        if (!matchesContentIds(filter, contentZones.value(owner), run))
            continue;
        if (!matchesIntArray(filter, QStringLiteral("job_id"),
                             run.value(QStringLiteral("job_id"))))
            continue;
        if (!matchesStringArray(filter, QStringLiteral("duty_category"),
                                mr::DutyCatalog::shared()->displayedCategory(run.toVariantMap())))
            continue;
        if (!matchesStringArray(filter, QStringLiteral("result"),
                                run.value(QStringLiteral("result"))))
            continue;
        if (!matchesStringArray(filter, QStringLiteral("source"),
                                run.value(QStringLiteral("source"))))
            continue;

        if (!text.isEmpty() || !nameText.isEmpty() || !nameExact.isEmpty() || !reflectionText.isEmpty()) {
            const QString dutyName = run.value(QStringLiteral("duty_name")).toString();
            const QString jobName = run.value(QStringLiteral("job_name")).toString();
            // RunFilterSql.Build: each column on its own, never across their boundary.
            const bool originalMatch = !text.isEmpty()
                && (dutyName.contains(text, Qt::CaseInsensitive) || jobName.contains(text, Qt::CaseInsensitive)
                    || run.value(QStringLiteral("note")).toString().contains(text, Qt::CaseInsensitive)
                    || matchesChineseJob(run, text));
            const bool nameMatch = !nameText.isEmpty()
                && (dutyName.contains(nameText, Qt::CaseInsensitive)
                    || jobName.contains(nameText, Qt::CaseInsensitive));
            const bool exactMatch = nameExact.contains(dutyName) || nameExact.contains(jobName);
            const QJsonValue reflection = run.value(QStringLiteral("reflection"));
            const bool reflectionMatch = !reflectionText.isEmpty() && reflection.isObject()
                && reflection.toObject().value(QStringLiteral("text")).toString()
                       .contains(reflectionText, Qt::CaseInsensitive);
            if (!originalMatch && !nameMatch && !exactMatch && !reflectionMatch)
                continue;
        }

        selected.append(run);
    }

    return selected;
}

QJsonObject MockBackend::queryRunCalendarDaysPayload(const QJsonObject &payload) const
{
    QJsonObject filter = payload.value(QStringLiteral("filter")).toObject();
    for (const QString &key : {QStringLiteral("from_utc"), QStringLiteral("to_utc"),
                               QStringLiteral("history_from_day"), QStringLiteral("history_to_day")})
        filter.remove(key);
    const QString month = payload.value(QStringLiteral("month")).toString();
    QSet<QString> unique;
    // selectRuns leaves historical imports out of the actionable review filter.
    const QList<QJsonObject> runs = selectRuns(filter, false);
    for (const QJsonObject &run : runs) {
        QDate day = sourceCalendarDay(run);
        if (!day.isValid())
            day = fromIso(fieldForSort(run, QStringLiteral("history_date"))).toTimeZone(m_displayZone).date();
        if (day.isValid() && day.toString(QStringLiteral("yyyy-MM")) == month)
            unique.insert(day.toString(Qt::ISODate));
    }
    QStringList sorted = unique.values();
    sorted.sort();
    QJsonArray days;
    for (const QString &day : std::as_const(sorted)) days.append(day);
    return {{QStringLiteral("month"), month}, {QStringLiteral("days"), days}};
}

QList<QJsonObject> MockBackend::sortedRuns(const QJsonObject &filter, const QJsonObject &sort) const
{
    QList<QJsonObject> rows = selectRuns(filter, false);
    const QString field =
        sort.value(QStringLiteral("field")).toString(QStringLiteral("entered_at_utc"));
    const bool ascending =
        sort.value(QStringLiteral("direction")).toString(QStringLiteral("desc"))
        == QLatin1String("asc");

    std::ranges::stable_sort(rows,
                     [&](const QJsonObject &a, const QJsonObject &b) {
                         return sortsBefore(a, b, field, ascending, m_displayZone);
                     });
    return rows;
}

bool MockBackend::refusedSort(const QJsonObject &payload, QString *errorCode, QString *errorMessage)
{
    const QJsonValue value = payload.value(QStringLiteral("sort"));
    if (value.isUndefined() || value.isNull())
        return false;
    if (!value.isObject()) {
        refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.not_object",
                   {{QStringLiteral("field"), QStringLiteral("sort")}});
        return true;
    }
    const QJsonObject sort = value.toObject();
    for (auto it = sort.constBegin(); it != sort.constEnd(); ++it) {
        if (it.key() != QLatin1String("field") && it.key() != QLatin1String("direction")) {
            refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.unknown",
                       {{QStringLiteral("field"), it.key()}});
            return true;
        }
    }
    static const QStringList kFields{
        QStringLiteral("history_date"), QStringLiteral("matched_at_utc"), QStringLiteral("entered_at_utc"),
        QStringLiteral("ended_at_utc"), QStringLiteral("duration_ms"), QStringLiteral("duty_name")};
    const QJsonValue field = sort.value(QStringLiteral("field"));
    if (!field.isUndefined() && !field.isNull() && (!field.isString() || !kFields.contains(field.toString()))) {
        refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.undeclared_value",
                   {{QStringLiteral("field"), QStringLiteral("sort.field")}});
        return true;
    }
    const QJsonValue direction = sort.value(QStringLiteral("direction"));
    if (!direction.isUndefined() && !direction.isNull()
        && (!direction.isString()
            || (direction.toString() != QLatin1String("asc") && direction.toString() != QLatin1String("desc")))) {
        refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.either",
                   {{QStringLiteral("field"), QStringLiteral("sort.direction")},
                    {QStringLiteral("first"), QStringLiteral("asc")},
                    {QStringLiteral("second"), QStringLiteral("desc")}});
        return true;
    }
    return false;
}

void MockBackend::touchHistorySelection(const QString &id)
{
    m_historySelectionTouched.insert(id, ++m_historySelectionClock);
}

QString MockBackend::historySelectionToEvict(const QList<QString> &ids) const
{
    // HistorySelectionStore.MaxRetainedHandlesPerKind: a fifth handle of a kind pushes out the
    // one used least recently. (The Collector's 15-minute idle lifetime is not imitated.)
    if (ids.size() < kRetainedHistorySelections)
        return {};
    QString oldest;
    quint64 oldestTouch = std::numeric_limits<quint64>::max();
    for (const QString &id : ids) {
        const quint64 touched = m_historySelectionTouched.value(id);
        if (touched < oldestTouch) {
            oldestTouch = touched;
            oldest = id;
        }
    }
    return oldest;
}

QJsonObject MockBackend::queryHistorySelection(const QJsonObject &payload, QString *errorCode,
                                               QString *errorMessage)
{
    // HistorySelectionHandlers.Query / HistorySelectionStore, with the Collector's sentences
    // (audit 2026-11-26 J-3).
    const QString badRequestCode = QStringLiteral("ERR_BAD_REQUEST");
    QString id = payload.value(QStringLiteral("selection_id")).toString();
    if (payload.value(QStringLiteral("release")).toBool()) {
        m_historySelectionSnapshots.remove(id);
        m_stagedHistorySelections.remove(id);
        m_historySelectionTouched.remove(id);
        return {{QStringLiteral("released"), true}};
    }
    const int page = payload.value(QStringLiteral("page")).toInt(1);
    if (page < 1)
        return refuseWith(errorCode, errorMessage, badRequestCode, "ipc.field.at_least",
                          {{QStringLiteral("field"), QStringLiteral("page")}, {QStringLiteral("min"), 1}});
    if (id.isEmpty() && page != 1)
        return refuseWith(errorCode, errorMessage, badRequestCode, "history.selection.first_page_required");
    if (id.isEmpty()) {
        const QString evicted = historySelectionToEvict(m_historySelectionSnapshots.keys());
        m_historySelectionSnapshots.remove(evicted);
        m_historySelectionTouched.remove(evicted);
        id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QList<QJsonObject> snapshot;
        const QList<QJsonObject> runs = selectRuns(payload.value(QStringLiteral("filter")).toObject(), false);
        for (const auto &run : runs) {
            QJsonObject selected;
            for (const auto &name : {"run_id", "revision", "soft_deleted", "source", "region", "capture_session_id"}) {
                const QLatin1String field(name);
                const auto value = run.value(field);
                selected.insert(field, value.isUndefined() ? QJsonValue(QJsonValue::Null) : value);
            }
            snapshot.append(selected);
        }
        m_historySelectionSnapshots.insert(id, std::move(snapshot));
    }
    const auto snapshot = m_historySelectionSnapshots.constFind(id);
    if (snapshot == m_historySelectionSnapshots.cend())
        return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_NOT_FOUND"), "history.selection.unavailable");
    touchHistorySelection(id);
    const auto offset = static_cast<qint64>(page - 1) * kHistorySelectionPageSize;
    QJsonArray items;
    for (auto i = offset; i < qMin(offset + kHistorySelectionPageSize, static_cast<qint64>(snapshot->size())); ++i)
        items.append(snapshot->at(static_cast<qsizetype>(i)));
    return {{QStringLiteral("selection_id"), id}, {QStringLiteral("items"), items},
            {QStringLiteral("page_info"), QJsonObject{{QStringLiteral("page"), page},
                {QStringLiteral("page_size"), kHistorySelectionPageSize}, {QStringLiteral("total"), snapshot->size()}}}};
}

QJsonObject MockBackend::stageHistorySelection(const QJsonObject &payload, QString *errorCode,
                                               QString *errorMessage)
{
    // HistorySelectionHandlers.Stage / HistorySelectionStore.Stage, with the Collector's
    // sentences (audit 2026-11-26 J-3).
    const QString badRequestCode = QStringLiteral("ERR_BAD_REQUEST");
    const QString id = payload.value(QStringLiteral("selection_id")).toString();
    const int index = payload.value(QStringLiteral("chunk_index")).toInt(-1);
    const QJsonArray targets = payload.value(QStringLiteral("runs")).toArray();
    const auto final = payload.value(QStringLiteral("last"));
    if (id.isEmpty())
        return refuseWith(errorCode, errorMessage, badRequestCode, "ipc.field.missing",
                          {{QStringLiteral("field"), QStringLiteral("selection_id")}});
    const bool digest = id.size() == 64 && std::ranges::all_of(id, [](QChar c) {
        return (c >= QLatin1Char('0') && c <= QLatin1Char('9')) || (c >= QLatin1Char('a') && c <= QLatin1Char('f'));
    });
    if (!digest)
        return refuseWith(errorCode, errorMessage, badRequestCode, "history.selection.digest_invalid");
    if (index < 0)
        return refuseWith(errorCode, errorMessage, badRequestCode, "ipc.field.at_least",
                          {{QStringLiteral("field"), QStringLiteral("chunk_index")}, {QStringLiteral("min"), 0}});
    if (!final.isBool())
        return refuseWith(errorCode, errorMessage, badRequestCode, "ipc.field.missing",
                          {{QStringLiteral("field"), QStringLiteral("last")}});
    if (targets.isEmpty() || targets.size() > kHistorySelectionPageSize)
        return refuseWith(errorCode, errorMessage, badRequestCode, "history.selection.chunk_mismatch");

    const auto found = m_stagedHistorySelections.find(id);
    if (found == m_stagedHistorySelections.end() && index != 0)
        return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_NOT_FOUND"), "history.selection.unavailable");
    StagedHistorySelection stage = found == m_stagedHistorySelections.end() ? StagedHistorySelection{} : found.value();
    if (index < stage.chunks.size()) {
        // An identical retry of an accepted chunk is acknowledged; anything else is refused.
        if (stage.chunks.at(index) != targets || final.toBool() != (stage.sealed && index == stage.chunks.size() - 1))
            return refuseWith(errorCode, errorMessage, badRequestCode, "history.selection.chunk_mismatch");
        touchHistorySelection(id);
        return {{QStringLiteral("selection_id"), id}, {QStringLiteral("next_chunk_index"), stage.chunks.size()},
                {QStringLiteral("sealed"), stage.sealed}};
    }
    if (index != stage.chunks.size() || stage.sealed)
        return refuseWith(errorCode, errorMessage, badRequestCode, "history.selection.chunk_mismatch");
    // Run ids strictly ascending across the whole set, as the Desktop's staging sends them.
    QString previousId = stage.targets.isEmpty()
        ? QString() : stage.targets.last().toObject().value(QStringLiteral("run_id")).toString().toLower();
    for (const auto &target : targets) {
        const QString runId = target.toObject().value(QStringLiteral("run_id")).toString().toLower();
        if (!previousId.isEmpty() && QString::compare(previousId, runId, Qt::CaseSensitive) >= 0)
            return refuseWith(errorCode, errorMessage, badRequestCode, "history.selection.chunk_mismatch");
        previousId = runId;
    }
    QJsonArray staged = stage.targets;
    for (const auto &target : targets)
        staged.append(target);
    if (final.toBool() && historySelectionKey(staged) != id)
        return refuseWith(errorCode, errorMessage, badRequestCode, "history.selection.chunk_mismatch");

    if (index == 0) {
        QList<QString> held = m_stagedHistorySelections.keys();
        held.removeAll(id);
        const QString evicted = historySelectionToEvict(held);
        m_stagedHistorySelections.remove(evicted);
        m_historySelectionTouched.remove(evicted);
    }
    stage.chunks.append(targets);
    stage.targets = std::move(staged);
    stage.sealed = final.toBool();
    m_stagedHistorySelections.insert(id, stage);
    touchHistorySelection(id);
    return {{QStringLiteral("selection_id"), id}, {QStringLiteral("next_chunk_index"), stage.chunks.size()},
            {QStringLiteral("sealed"), stage.sealed}};
}

bool MockBackend::resolveHistorySelection(const QString &messageType, QJsonObject &payload, QString *errorCode,
                                          QString *errorMessage)
{
    const bool exporting = messageType == QLatin1String("ExportCsv") || messageType == QLatin1String("ExportJson");
    if (!payload.contains(QStringLiteral("selection_id")) || (!exporting
        && messageType != QLatin1String("BatchMutateRuns") && messageType != QLatin1String("PreviewRunRegionMigration")))
        return true;
    // HistorySelectionHandlers.ReadTargetId, then HistorySelectionStore.RequireStaged.
    if (payload.contains(QStringLiteral("runs"))) {
        refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "history.selection.exclusive_target");
        return false;
    }
    // MessageDispatcher.InvokeExport: beside a selection the filter may only say include_deleted,
    // and never false - the checked deleted records are part of the selection.
    const QJsonObject exportFilter = payload.value(QStringLiteral("filter")).toObject();
    for (auto it = exportFilter.constBegin(); exporting && it != exportFilter.constEnd(); ++it) {
        if (it.key() != QLatin1String("include_deleted")) {
            refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.unknown",
                       {{QStringLiteral("field"), it.key()}});
            return false;
        }
    }
    if (exporting && exportFilter.value(QStringLiteral("include_deleted")) == QJsonValue(false)) {
        refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "export.selection_requires_deleted");
        return false;
    }
    const QString id = payload.value(QStringLiteral("selection_id")).toString();
    const auto stage = m_stagedHistorySelections.constFind(id);
    if (stage == m_stagedHistorySelections.cend() || !stage->sealed) {
        refuseWith(errorCode, errorMessage, QStringLiteral("ERR_NOT_FOUND"), "history.selection.unavailable");
        return false;
    }
    touchHistorySelection(id);
    if (!exporting) {
        payload.insert(QStringLiteral("runs"), stage->targets);
    } else {
        QJsonArray ids;
        for (const auto &target : stage->targets)
            ids.append(target.toObject().value(QStringLiteral("run_id")));
        payload.insert(QStringLiteral("filter"), QJsonObject{{QStringLiteral("run_id"), ids},
                                                             {QStringLiteral("include_deleted"), true}});
    }
    return true;
}

QJsonObject MockBackend::queryRunsPayload(const QJsonObject &payload) const
{
    const QJsonObject filter = payload.value(QStringLiteral("filter")).toObject();
    const QList<QJsonObject> rows =
        sortedRuns(filter, payload.value(QStringLiteral("sort")).toObject());

    // RunRepository.Query: the page asked for, even past the end (then empty). The request
    // path has already refused a page or page_size out of range (RequestParsers.Paging).
    const int total = static_cast<int>(rows.size());
    const int pageSize = payload.value(QStringLiteral("page_size")).toInt(50);
    const int page = payload.value(QStringLiteral("page")).toInt(1);

    QJsonArray items;
    const qint64 first = static_cast<qint64>(page - 1) * pageSize;
    for (qint64 i = first; i < qMin(static_cast<qint64>(total), first + pageSize); ++i) {
        auto run = rows.at(static_cast<int>(i));
        // Older fixtures omit the region. Return the same owner used when
        // filtering and grouping these runs without changing the stored fixture.
        if (!run.contains(QStringLiteral("region")))
            run.insert(QStringLiteral("region"), runRegion(run));
        items.append(run);
    }

    QJsonObject pageInfo;
    pageInfo.insert(QStringLiteral("page"), page);
    pageInfo.insert(QStringLiteral("page_size"), pageSize);
    pageInfo.insert(QStringLiteral("total"), total);

    QJsonObject result;
    result.insert(QStringLiteral("items"), items);
    result.insert(QStringLiteral("page_info"), pageInfo);
    return result;
}

// ---------------------------------------------------------------------------
// Statistics
// ---------------------------------------------------------------------------

QJsonObject MockBackend::resultStats(const QJsonObject &filter) const
{
    const QList<QJsonObject> rows = selectRuns(filter, true);

    struct BucketCount {
        int total = 0;
        int attempts = 0;
    };
    QMap<QString, BucketCount> counts;
    int attempts = 0;
    for (const QJsonObject &run : rows) {
        auto &count = counts[run.value(QStringLiteral("result")).toString()];
        ++count.total;
        if (hasEntered(run)) {
            ++count.attempts;
            ++attempts;
        }
    }

    // All six buckets are emitted even when empty, and are never merged
    // (docs/statistics-definitions.md 9).
    static const char *kOrder[] = {
        "COMPLETED", "LEFT_OR_ABANDONED", "CANCELLED_BEFORE_ENTRY",
        "DISCONNECTED", "INTERRUPTED", "UNKNOWN",
    };

    QJsonArray buckets;
    for (const char *code : kOrder) {
        const QString key = QString::fromLatin1(code);
        const auto count = counts.value(key);

        // CANCELLED_BEFORE_ENTRY never entered a duty, so it has no share of
        // attempt_count; its share is always null.
        const bool shareDefined =
            attempts > 0 && key != QLatin1String("CANCELLED_BEFORE_ENTRY");

        QJsonObject bucket;
        bucket.insert(QStringLiteral("result"), key);
        bucket.insert(QStringLiteral("count"), count.total);
        bucket.insert(QStringLiteral("share"),
                      nullableNumber(shareDefined, static_cast<double>(count.attempts) / static_cast<double>(attempts)));
        buckets.append(bucket);
    }

    QJsonObject stats;
    stats.insert(QStringLiteral("attempt_count"), attempts);
    stats.insert(QStringLiteral("buckets"), buckets);
    return stats;
}

QJsonObject MockBackend::trendSeries(const QJsonObject &filter,
                                    const QString &granularity, const QTimeZone &trendZone) const
{
    const QString mode = granularity.isEmpty() ? QStringLiteral("day") : granularity;
    const QTimeZone zone = trendZone.isValid() ? trendZone : QTimeZone::utc();
    const QDate today = m_now.toTimeZone(zone).date();

    QList<QDate> starts;
    QDate end;
    if (mode == QLatin1String("week")) {
        const QDate thisWeek = today.addDays(-(today.dayOfWeek() - 1));
        for (int i = 11; i >= 0; --i)
            starts.append(thisWeek.addDays(-7LL * i));
        end = thisWeek.addDays(7);
    } else if (mode == QLatin1String("month")) {
        const QDate thisMonth(today.year(), today.month(), 1);
        for (int i = 5; i >= 0; --i)
            starts.append(thisMonth.addMonths(-i));
        end = thisMonth.addMonths(1);
    } else {
        for (int i = 29; i >= 0; --i)
            starts.append(today.addDays(-i));
        end = today.addDays(1);
    }

    QList<int> counts;
    counts.fill(0, starts.size());

    const QList<QJsonObject> runs = selectRuns(filter, true);
    for (const QJsonObject &run : runs) {
        if (run.value(QStringLiteral("result")).toString() != QLatin1String("COMPLETED"))
            continue;
        QDate day = sourceCalendarDay(run);
        if (!day.isValid())
            day = fromIso(fieldForSort(run, QStringLiteral("history_date"))).toTimeZone(zone).date();
        if (!day.isValid() || day >= end)
            continue;

        for (qsizetype i = starts.size() - 1; i >= 0; --i) {
            if (day >= starts.at(i)) {
                ++counts[i];
                break;
            }
        }
    }

    QJsonArray buckets;
    for (int i = 0; i < starts.size(); ++i) {
        QJsonObject bucket;
        const QDate day = starts.at(i);
        const QDateTime boundary = day.startOfDay(zone);
        // A skipped local date has an empty bucket with the next valid boundary.
        const auto start = boundary.isValid() ? boundary : day.addDays(1).startOfDay(zone);
        bucket.insert(QStringLiteral("start_utc"), start.toUTC().toString(Qt::ISODateWithMs));
        if (trendZone.isValid())
            bucket.insert(QStringLiteral("start_day"), day.toString(Qt::ISODate));
        bucket.insert(QStringLiteral("completed_count"), counts.at(i));
        buckets.append(bucket);
    }

    QJsonObject trend;
    trend.insert(QStringLiteral("granularity"), mode);
    trend.insert(QStringLiteral("buckets"), buckets);
    return trend;
}

QJsonObject MockBackend::dashboardStats(const QJsonObject &filter,
                                        const QString &granularity, const QTimeZone &trendZone) const
{
    const QList<QJsonObject> rows = selectRuns(filter, true);

    int attempts = 0;
    int completed = 0;
    int left = 0;
    int pendingReview = 0;
    int joinedInProgress = 0;
    int entryKnown = 0;
    double durationSum = 0.0;
    int durationCount = 0;

    for (const QJsonObject &run : rows) {
        const QString result = run.value(QStringLiteral("result")).toString();
        if (hasEntered(run)) {
            ++attempts;
            // Joined in progress over the attempts, and its share over the attempts whose
            // entry was seen at all (docs/statistics-definitions.md 12.2).
            const QJsonValue joined = run.value(QStringLiteral("joined_in_progress"));
            if (joined.isBool()) {
                ++entryKnown;
                if (joined.toBool())
                    ++joinedInProgress;
            }
        }
        if (result == QLatin1String("COMPLETED"))
            ++completed;
        // Among the attempts only, like StatisticsRepository.BuildDashboard
        // (review OJ-6): a run that never entered has no share of attempt_count.
        if (result == QLatin1String("LEFT_OR_ABANDONED") && hasEntered(run))
            ++left;
        // The flag the Collector writes, not a heuristic re-derived from the
        // result: pending_review is what CrashRecoveryService sets and what
        // the 确认 action clears.
        if (run.value(QStringLiteral("pending_review")).toBool(false))
            ++pendingReview;
        if (countsTowardsAverageDuration(run)) {
            durationSum += run.value(QStringLiteral("duration_ms")).toDouble();
            ++durationCount;
        }
    }

    // Lifetime achievements use only the region scope. Date, duty, job and review
    // listing filters cannot remove an older contributing completion from its owner.
    // Each region's entry carries its current character profile's numbers
    // (StatisticsRepository.GetAchievements): its baseline plus the completions filed
    // under it. A run assigned to no profile counts for none.
    QSet<QString> regions{QStringLiteral("CN"), QStringLiteral("TC"), QStringLiteral("GLOBAL")};
    for (const CharacterProfileEntry &profile : m_profiles)
        regions.insert(profile.region);
    for (const auto &value : m_runs)
        regions.insert(runRegion(value.toObject()));
    const QJsonArray profiles = characterProfiles();
    const auto profileById = [&profiles](int id) {
        for (const auto &value : profiles) {
            if (value.toObject().value(QStringLiteral("profile_id")).toInt() == id)
                return value.toObject();
        }
        return QJsonObject();
    };
    const QString selected = filter.value(QStringLiteral("region")).toString();
    QStringList owners = selected.isEmpty() ? regions.values() : QStringList{selected};
    std::ranges::sort(owners, [](const QString &left, const QString &right) {
        const auto rank = [](const QString &owner) {
            if (owner == QLatin1String("CN"))
                return 0;
            if (owner == QLatin1String("TC"))
                return 1;
            return 2;
        };
        return rank(left) != rank(right) ? rank(left) < rank(right) : left < right;
    });
    QJsonArray achievements;
    QJsonObject legacyAchievement;
    for (const QString &owner : std::as_const(owners)) {
        const CharacterProfileEntry *current = currentProfile(owner);
        QJsonObject achievement{{QStringLiteral("region"), owner}};
        if (current) {
            const QJsonObject numbers = profileById(current->id);
            for (const char *key : {"goal_count", "baseline_completed_count", "achievement_progress",
                                    "remaining", "completed_count"})
                achievement.insert(QLatin1String(key), numbers.value(QLatin1String(key)));
            achievement.insert(QStringLiteral("profile_id"), current->id);
        } else {
            // A region nobody recorded or set anything for: the defaults.
            const AchievementSettings settings = achievementSettings(owner);
            achievement.insert(QStringLiteral("goal_count"), settings.goalCount);
            achievement.insert(QStringLiteral("baseline_completed_count"), settings.baselineCompletedCount);
            achievement.insert(QStringLiteral("achievement_progress"), settings.baselineCompletedCount);
            achievement.insert(QStringLiteral("remaining"),
                               qMax(settings.goalCount - settings.baselineCompletedCount, 0));
            achievement.insert(QStringLiteral("completed_count"), 0);
            achievement.insert(QStringLiteral("profile_id"), QJsonValue(QJsonValue::Null));
        }
        achievement.insert(QStringLiteral("profile_count"), static_cast<int>(profilesOf(owner).size()));
        achievement.insert(QStringLiteral("unassigned_run_count"), unassignedRunCount(owner));
        achievement.insert(QStringLiteral("identification"), identificationOf(owner));
        achievements.append(achievement);
        if (owner == (selected.isEmpty() ? QStringLiteral("CN") : selected))
            legacyAchievement = achievement;
    }
    // A listing narrowed to one character projects that character's numbers.
    const QJsonValue selectedProfile = filter.value(QStringLiteral("profile_id"));
    if (selectedProfile.isDouble()) {
        const QJsonObject numbers = profileById(selectedProfile.toInt());
        if (!numbers.isEmpty())
            legacyAchievement = numbers;
    }

    QJsonObject stats;
    stats.insert(QStringLiteral("attempt_count"), attempts);
    stats.insert(QStringLiteral("completed_count"), completed);
    for (const auto *field : {"baseline_completed_count", "achievement_progress", "goal_count", "remaining"})
        stats.insert(QString::fromLatin1(field), legacyAchievement.value(QString::fromLatin1(field)));
    stats.insert(QStringLiteral("achievements"), achievements);
    stats.insert(QStringLiteral("profiles"), profiles);
    stats.insert(QStringLiteral("identities"), identitiesJson());
    stats.insert(QStringLiteral("completion_rate"),
                 nullableNumber(attempts > 0, static_cast<double>(completed) / static_cast<double>(attempts)));
    // leave_rate counts LEFT_OR_ABANDONED only. DISCONNECTED, INTERRUPTED and
    // UNKNOWN stay in their own buckets (docs/statistics-definitions.md 7).
    stats.insert(QStringLiteral("leave_rate"),
                 nullableNumber(attempts > 0, static_cast<double>(left) / static_cast<double>(attempts)));
    stats.insert(QStringLiteral("avg_duration_ms"),
                 nullableNumber(durationCount > 0, durationSum / static_cast<double>(durationCount)));
    stats.insert(QStringLiteral("result_breakdown"), resultStats(filter));
    stats.insert(QStringLiteral("unfinished_pending_review"), pendingReview);
    stats.insert(QStringLiteral("joined_in_progress_count"), joinedInProgress);
    stats.insert(QStringLiteral("joined_in_progress_rate"),
                 nullableNumber(entryKnown > 0, static_cast<double>(joinedInProgress) / static_cast<double>(entryKnown)));
    stats.insert(QStringLiteral("trend"), trendSeries(filter, granularity, trendZone));
    return stats;
}

namespace {

struct Aggregate {
    int attempts = 0;
    int completed = 0;
    int joinedInProgress = 0;
    double durationSum = 0.0;
    int durationCount = 0;
};

/// StatisticsRepository's per-group counts. Every run of the group is in it, an attempt or
/// not: attempt_count counts the attempts (IsAttempt), completed_count every COMPLETED
/// run, and a group whose runs never entered is still a row, with zero attempts.
void accumulate(Aggregate &aggregate, const QJsonObject &run)
{
    if (hasEntered(run)) {
        ++aggregate.attempts;
        const QJsonValue joined = run.value(QStringLiteral("joined_in_progress"));
        if (joined.isBool() && joined.toBool())
            ++aggregate.joinedInProgress;
    }
    if (run.value(QStringLiteral("result")).toString() == QLatin1String("COMPLETED"))
        ++aggregate.completed;
    if (countsTowardsAverageDuration(run)) {
        aggregate.durationSum += run.value(QStringLiteral("duration_ms")).toDouble();
        ++aggregate.durationCount;
    }
}

QJsonObject aggregateToRow(const Aggregate &aggregate)
{
    QJsonObject row;
    row.insert(QStringLiteral("attempt_count"), aggregate.attempts);
    row.insert(QStringLiteral("completed_count"), aggregate.completed);
    row.insert(QStringLiteral("joined_in_progress_count"), aggregate.joinedInProgress);
    row.insert(QStringLiteral("completion_rate"),
               nullableNumber(aggregate.attempts > 0,
                              static_cast<double>(aggregate.completed) / static_cast<double>(aggregate.attempts)));
    row.insert(QStringLiteral("avg_duration_ms"),
               nullableNumber(aggregate.durationCount > 0,
                              aggregate.durationSum / static_cast<double>(aggregate.durationCount)));
    return row;
}

/// A JSON number as an id, or -1 for null / absent: no real id is negative.
qint64 idOf(const QJsonValue &value)
{
    return value.isDouble() ? static_cast<qint64>(value.toDouble()) : static_cast<qint64>(-1);
}

/// The catalogue's duties by zone, lowest content id first. DutyCatalog.FindByTerritory
/// names a zone by its first duty; FindUniqueByTerritory takes it as the duty's identity
/// only when it is the zone's one duty.
QHash<qint64, QList<qint64>> dutiesByZone(const QString &region)
{
    QHash<qint64, QList<qint64>> zones;
    const QVariantList duties = mr::DutyCatalog::shared()->allDuties(region);
    for (const QVariant &row : duties) {
        const QVariantMap duty = row.toMap();
        const QVariant zone = duty.value(QStringLiteral("territory_id"));
        if (!zone.isValid() || zone.isNull())
            continue;
        QList<qint64> &ids = zones[zone.toLongLong()];
        const qint64 id = duty.value(QStringLiteral("content_id")).toLongLong();
        if (!ids.contains(id))
            ids.append(id);
    }
    for (QList<qint64> &ids : zones)
        std::ranges::sort(ids);
    return zones;
}

} // namespace

QJsonArray MockBackend::dungeonStats(const QJsonObject &filter) const
{
    // StatisticsRepository.GetDungeonStats (docs/statistics-definitions.md 10): grouped by
    // duty identity, DutyKey - the content_id when the run observed one, else the one duty
    // the observed zone hosts, else the zone itself with a null content_id when several
    // duties share it, and (null, null) for a run with no duty identity at all - including a
    // zone the duty table does not know, which names no duty either. A zone several duties
    // share never stands for one of them. The (null, null) row is always 未知副本.
    struct Group {
        QString region;
        qint64 contentId = -1;
        qint64 zone = -1;
        Aggregate aggregate;
        QString name;
        QJsonValue category;
        QString nameUpdatedAt;
        QJsonValue latestCategory;
        QSet<QString> completedCategories;
        QString latestUpdatedAt;
        bool hasLatestRow = false;
        QString lastSeen;
    };
    QHash<QString, QHash<qint64, QList<qint64>>> regionalZones;
    QList<Group> groups; // in order of first appearance, like LINQ's GroupBy
    QHash<QString, int> indexOf;

    const QList<QJsonObject> runs = selectRuns(filter, true);
    for (const QJsonObject &run : runs) {
        const QString owner = runRegion(run);
        if (!regionalZones.contains(owner))
            regionalZones.insert(owner, dutiesByZone(owner));
        const auto &zones = regionalZones[owner];
        qint64 contentId = idOf(run.value(QStringLiteral("content_id")));
        qint64 zone = -1;
        if (contentId < 0) {
            const qint64 observed = idOf(run.value(QStringLiteral("territory_id")));
            const QList<qint64> hosted = zones.value(observed);
            if (hosted.size() == 1)
                contentId = hosted.first();
            else if (!hosted.isEmpty())
                zone = observed;
        }
        const QString key = owner + QLatin1Char('/') + QString::number(contentId)
            + QLatin1Char('/') + QString::number(zone);
        if (!indexOf.contains(key)) {
            indexOf.insert(key, static_cast<int>(groups.size()));
            groups.append(Group{.region = owner, .contentId = contentId, .zone = zone});
        }
        Group &group = groups[indexOf.value(key)];
        accumulate(group.aggregate, run);

        // Only duties with no completions use the most recent named run's category.
        // If every name is missing, retain the latest identified row's category fact.
        // A row without a duty identity is 未知副本 regardless of its free text.
        const QString name = run.value(QStringLiteral("duty_name")).toString();
        const QString updated = run.value(QStringLiteral("updated_at_utc")).toString();
        const bool identified = contentId >= 0 || zone >= 0;
        if (identified && run.value(QStringLiteral("result")).toString() == QLatin1String("COMPLETED"))
            group.completedCategories.insert(mr::DutyCatalog::shared()->displayedCategory(run.toVariantMap()));
        if (identified && (!group.hasLatestRow || updated > group.latestUpdatedAt)) {
            group.latestCategory = mr::DutyCatalog::shared()->displayedCategory(run.toVariantMap());
            group.latestUpdatedAt = updated;
            group.hasLatestRow = true;
        }
        if (identified && !name.trimmed().isEmpty() && (group.name.isEmpty() || updated > group.nameUpdatedAt)) {
            group.name = name;
            group.category = mr::DutyCatalog::shared()->displayedCategory(run.toVariantMap());
            group.nameUpdatedAt = updated;
        }
        // MAX(matched_at_utc): when this duty was last matched into, attempt or not.
        const QString matched = run.value(QStringLiteral("matched_at_utc")).toString();
        if (matched > group.lastSeen)
            group.lastSeen = matched;
    }

    QList<QJsonObject> out;
    for (const Group &group : std::as_const(groups)) {
        // What the catalogue says: the duty itself, or the lowest content id of the zone.
        const QList<qint64> hosted = regionalZones.value(group.region).value(group.zone);
        QVariantMap mapped;
        if (group.contentId >= 0)
            mapped = mr::DutyCatalog::shared()->lookup(group.contentId, group.region);
        else if (!hosted.isEmpty())
            mapped = mr::DutyCatalog::shared()->lookup(hosted.first(), group.region);
        const QString mappedName = mapped.value(QStringLiteral("duty_name")).toString();
        const QString mappedCategory = mapped.value(QStringLiteral("duty_category")).toString();

        QJsonObject row = aggregateToRow(group.aggregate);
        row.insert(QStringLiteral("region"), group.region);
        row.insert(QStringLiteral("content_id"),
                   group.contentId < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(group.contentId));
        if (!group.name.isEmpty())
            row.insert(QStringLiteral("duty_name"), group.name);
        else
            row.insert(QStringLiteral("duty_name"),
                       !mappedName.isEmpty() ? mappedName : QStringLiteral("未知副本"));
        auto categories = group.completedCategories;
        if (categories.remove(QString()))
            categories.insert(mappedCategory);
        QJsonValue category = group.name.isEmpty() ? group.latestCategory : group.category;
        if (!categories.isEmpty())
            category = QJsonValue(*categories.cbegin());
        if (categories.size() > 1)
            row.insert(QStringLiteral("duty_category"), QJsonValue::Null);
        else if (category.isString() && !category.toString().isEmpty())
            row.insert(QStringLiteral("duty_category"), category);
        else
            row.insert(QStringLiteral("duty_category"),
                       !mappedCategory.isEmpty() ? QJsonValue(mappedCategory) : QJsonValue(QJsonValue::Null));
        // No duty_meta: $defs/DungeonStatsRow cannot carry it. DungeonStatsModel
        // derives it from the duty catalogue, in the interface language.
        row.insert(QStringLiteral("last_seen_utc"),
                   group.lastSeen.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(group.lastSeen));
        out.append(row);
    }

    // Attempts first, then content_id with null first, then the name, ordinal
    // (StatisticsRepository.GetDungeonStats; never the region, so equal rows keep their order).
    std::ranges::stable_sort(out, [](const QJsonObject &a, const QJsonObject &b) {
        const int attemptsA = a.value(QStringLiteral("attempt_count")).toInt();
        const int attemptsB = b.value(QStringLiteral("attempt_count")).toInt();
        if (attemptsA != attemptsB)
            return attemptsA > attemptsB;
        const qint64 contentA = idOf(a.value(QStringLiteral("content_id")));
        const qint64 contentB = idOf(b.value(QStringLiteral("content_id")));
        if (contentA != contentB)
            return contentA < contentB;
        return a.value(QStringLiteral("duty_name")).toString() < b.value(QStringLiteral("duty_name")).toString();
    });

    QJsonArray array;
    for (const QJsonObject &row : std::as_const(out))
        array.append(row);
    return array;
}

QJsonArray MockBackend::jobStats(const QJsonObject &filter) const
{
    // StatisticsRepository.GetJobStats (docs/statistics-definitions.md 11): grouped by
    // job_id, null its own "未知" row and never folded into a real job; the name and the
    // role are the job catalogue's, not whatever a run carries.
    QList<qint64> order; // in order of first appearance, like LINQ's GroupBy
    QHash<qint64, Aggregate> byJob;
    const QList<QJsonObject> runs = selectRuns(filter, true);
    for (const QJsonObject &run : runs) {
        const qint64 jobId = idOf(run.value(QStringLiteral("job_id")));
        if (!byJob.contains(jobId))
            order.append(jobId);
        accumulate(byJob[jobId], run);
    }

    const JobCatalog jobs;
    QList<QJsonObject> out;
    for (const qint64 jobId : std::as_const(order)) {
        const QVariant id = jobId < 0 ? QVariant() : QVariant(jobId);
        QJsonObject row = aggregateToRow(byJob.value(jobId));
        row.insert(QStringLiteral("job_id"), jobId < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(jobId));
        row.insert(QStringLiteral("job_name"), jobs.jobName(id));
        row.insert(QStringLiteral("role"), jobs.role(id));
        out.append(row);
    }

    // Attempts first, then job_id with null first.
    std::ranges::stable_sort(out, [](const QJsonObject &a, const QJsonObject &b) {
        const int attemptsA = a.value(QStringLiteral("attempt_count")).toInt();
        const int attemptsB = b.value(QStringLiteral("attempt_count")).toInt();
        if (attemptsA != attemptsB)
            return attemptsA > attemptsB;
        return idOf(a.value(QStringLiteral("job_id"))) < idOf(b.value(QStringLiteral("job_id")));
    });

    QJsonArray array;
    for (const QJsonObject &row : std::as_const(out))
        array.append(row);
    return array;
}

bool MockBackend::refusedStatsSort(const QJsonObject &payload, QString *errorCode, QString *errorMessage)
{
    // StatsSorting.Read: the columns of the two tables; desc unless asc.
    const QJsonValue sort = payload.value(QStringLiteral("sort"));
    if (sort.isUndefined() || sort.isNull())
        return false;
    const QJsonObject object = sort.toObject();
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        if (it.key() != QLatin1String("field") && it.key() != QLatin1String("direction")) {
            refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.unknown",
                       {{QStringLiteral("field"), it.key()}});
            return true;
        }
    }
    static const QStringList fields{QStringLiteral("attempt_count"), QStringLiteral("completed_count"),
                                    QStringLiteral("completion_rate"), QStringLiteral("avg_duration_ms"),
                                    QStringLiteral("name")};
    if (!fields.contains(object.value(QStringLiteral("field")).toString(QStringLiteral("attempt_count")))) {
        refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.undeclared_value",
                   {{QStringLiteral("field"), QStringLiteral("sort.field")}});
        return true;
    }
    const QString direction = object.value(QStringLiteral("direction")).toString(QStringLiteral("desc"));
    if (direction != QLatin1String("asc") && direction != QLatin1String("desc")) {
        refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.either",
                   {{QStringLiteral("field"), QStringLiteral("sort.direction")},
                    {QStringLiteral("first"), QStringLiteral("asc")}, {QStringLiteral("second"), QStringLiteral("desc")}});
        return true;
    }
    return false;
}

QJsonArray MockBackend::orderedStats(const QJsonArray &rows, const QJsonObject &sort, const QString &nameField)
{
    // StatsSorting.Order: a stable reorder of the repository's own order. A rate or a duration
    // without a sample (null) sorts last in both directions; the name is compared ordinally.
    const QString field = sort.value(QStringLiteral("field")).toString(QStringLiteral("attempt_count"));
    const bool ascending = sort.value(QStringLiteral("direction")).toString() == QLatin1String("asc");
    QList<QJsonObject> ordered;
    for (const auto &row : rows)
        ordered.append(row.toObject());
    const QString key = field == QLatin1String("name") ? nameField : field;
    const bool nullable = field == QLatin1String("completion_rate") || field == QLatin1String("avg_duration_ms");
    std::ranges::stable_sort(ordered, [&](const QJsonObject &a, const QJsonObject &b) {
        const QJsonValue left = a.value(key);
        const QJsonValue right = b.value(key);
        if (nullable && left.isNull() != right.isNull())
            return right.isNull();
        if (field == QLatin1String("name")) {
            const int order = QString::compare(left.toString(), right.toString(), Qt::CaseSensitive);
            return ascending ? order < 0 : order > 0;
        }
        return ascending ? left.toDouble() < right.toDouble() : left.toDouble() > right.toDouble();
    });
    QJsonArray array;
    for (const QJsonObject &row : std::as_const(ordered))
        array.append(row);
    return array;
}

QJsonObject MockBackend::pagedStats(const QString &messageType, const QJsonObject &payload) const
{
    const QJsonObject filter = payload.value(QStringLiteral("filter")).toObject();
    const bool dungeons = messageType == QLatin1String("GetDungeonStats");
    const QJsonArray allItems = orderedStats(dungeons ? dungeonStats(filter) : jobStats(filter),
                                             payload.value(QStringLiteral("sort")).toObject(),
                                             dungeons ? QStringLiteral("duty_name") : QStringLiteral("job_name"));
    const int page = payload.value(QStringLiteral("page")).toInt(1);
    const int pageSize = payload.value(QStringLiteral("page_size")).toInt(50);
    QJsonArray items;
    for (qint64 i = static_cast<qint64>(page - 1) * pageSize;
         i < qMin(static_cast<qint64>(allItems.size()), static_cast<qint64>(page) * pageSize); ++i)
        items.append(allItems.at(i));
    QJsonObject pageInfo;
    pageInfo.insert(QStringLiteral("page"), page);
    pageInfo.insert(QStringLiteral("page_size"), pageSize);
    pageInfo.insert(QStringLiteral("total"), static_cast<int>(allItems.size()));
    QJsonObject result;
    result.insert(QStringLiteral("items"), items);
    result.insert(QStringLiteral("page_info"), pageInfo);
    if (allItems.size() > pageSize)
        result.insert(QStringLiteral("snapshot_id"), QString::fromLatin1(QCryptographicHash::hash(
            QJsonDocument(allItems).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex()));
    // How many distinct duties match the filter, not how many rows this page carries.
    if (dungeons)
        result.insert(QStringLiteral("distinct_count"), static_cast<int>(allItems.size()));
    return result;
}

} // namespace mr
