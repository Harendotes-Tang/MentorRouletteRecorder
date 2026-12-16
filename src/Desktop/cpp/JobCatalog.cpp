#include <QFile>
#include "JobCatalog.h"
#include "GameNames.h"
#include "IconSource.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QSet>
#include <QVariantList>
#include <QVariantMap>
#include <algorithm>

namespace {

Q_LOGGING_CATEGORY(lcIcons, "mr.icons")

QJsonDocument readJson(const QString &resourcePath)
{
    QFile file(resourcePath);
    if (!file.open(QIODevice::ReadOnly)) {
        qCWarning(lcIcons) << "cannot open" << resourcePath;
        return {};
    }
    QJsonParseError error{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError)
        qCWarning(lcIcons) << resourcePath << "parse error" << error.errorString();
    return doc;
}

QString roleFromRaw(const QString &raw)
{
    if (raw == QLatin1String("tank"))
        return QStringLiteral("TANK");
    if (raw == QLatin1String("healer"))
        return QStringLiteral("HEALER");
    if (raw.contains(QLatin1String("dps")))
        return QStringLiteral("DPS");
    return QStringLiteral("UNKNOWN");
}

} // namespace

namespace mr {

JobCatalog::JobCatalog(QObject *parent) : QObject(parent)
{
    loadJobs();
    loadCategories();
}

void JobCatalog::loadJobs()
{
    const QJsonDocument doc = readJson(QStringLiteral(":/resources/icons/manifest.json"));
    const QJsonArray jobs = doc.object().value(QStringLiteral("jobs")).toArray();

    for (const auto &value : jobs) {
        const QJsonObject object = value.toObject();
        Job job;
        job.id = object.value(QStringLiteral("id")).toInt();
        job.name = object.value(QStringLiteral("zh_name")).toString();
        if (job.name.isEmpty())
            job.name = object.value(QStringLiteral("en_name")).toString();
        job.abbreviation = object.value(QStringLiteral("abbreviation")).toString();
        job.roleGroup = object.value(QStringLiteral("role")).toString();
        job.role = roleFromRaw(object.value(QStringLiteral("role_raw")).toString());

        const QString framed = object.value(QStringLiteral("icon_framed"))
                                   .toObject()
                                   .value(QStringLiteral("file"))
                                   .toString();
        const QString plain = object.value(QStringLiteral("icon"))
                                  .toObject()
                                  .value(QStringLiteral("file"))
                                  .toString();
        job.framedIcon = icon_source::sourceUrl(framed);
        job.plainIcon = icon_source::sourceUrl(plain);

        if (job.id > 0)
            m_jobs.insert(job.id, job);
    }

    if (m_jobs.isEmpty())
        qCWarning(lcIcons) << "job catalogue is empty - icons will fall back to text";
}

void JobCatalog::loadCategories()
{
    const QJsonDocument doc = readJson(QStringLiteral(":/resources/icons/content_types.json"));
    const QJsonArray rows = doc.object().value(QStringLiteral("rows")).toArray();

    for (const auto &value : rows) {
        const QJsonObject object = value.toObject();
        const QString zh = object.value(QStringLiteral("zh_name")).toString();
        const QString file = object.value(QStringLiteral("file")).toString();
        if (zh.isEmpty() || file.isEmpty())
            continue;
        m_categoryIcons.insert(zh, icon_source::sourceUrl(file));
    }

    // 团队任务 (alliance raids) has no ContentType row of its own; the game
    // shares the Raids icon. See content_types.json "note".
    const auto raids = m_categoryIcons.constFind(QStringLiteral("大型任务"));
    if (raids != m_categoryIcons.constEnd())
        m_categoryIcons.insert(QStringLiteral("团队任务"), *raids);
}

const JobCatalog::Job *JobCatalog::find(const QVariant &jobId) const
{
    if (!jobId.isValid() || jobId.isNull())
        return nullptr;
    bool ok = false;
    const int id = jobId.toInt(&ok);
    if (!ok)
        return nullptr;
    const auto it = m_jobs.constFind(id);
    return it == m_jobs.constEnd() ? nullptr : &(*it);
}

QString JobCatalog::framedIcon(const QVariant &jobId) const
{
    const Job *job = find(jobId);
    return job ? job->framedIcon : QString();
}

QString JobCatalog::plainIcon(const QVariant &jobId) const
{
    const Job *job = find(jobId);
    return job ? job->plainIcon : QString();
}

QString JobCatalog::jobName(const QVariant &jobId) const
{
    const Job *job = find(jobId);
    return job ? job->name : QStringLiteral("未知");
}

QString JobCatalog::abbreviation(const QVariant &jobId) const
{
    const Job *job = find(jobId);
    return job ? job->abbreviation : QStringLiteral("?");
}

QString JobCatalog::role(const QVariant &jobId) const
{
    const Job *job = find(jobId);
    return job ? job->role : QStringLiteral("UNKNOWN");
}

QString JobCatalog::roleGroup(const QVariant &jobId, const QString &recordedName) const
{
    if (const Job *job = find(jobId))
        return job->roleGroup;
    const QString name = recordedName.trimmed();
    const Job *matched = nullptr;
    if (!name.isEmpty()) {
        for (const Job &job : m_jobs) {
            bool same = name.compare(job.name, Qt::CaseInsensitive) == 0;
            for (const char *code : {"zh-TW", "en", "ja"}) {
                if (same)
                    break;
                same = name.compare(GameNames::shared()->jobIn(QString::fromLatin1(code), job.id, job.name),
                                    Qt::CaseInsensitive) == 0;
            }
            if (same) {
                if (matched)
                    return QStringLiteral("未知");
                matched = &job;
            }
        }
    }
    return matched ? matched->roleGroup : QStringLiteral("未知");
}

QString JobCatalog::tokenForRoleGroup(const QString &group)
{
    // "blue", not "accent": the accent is blue only in the classic style - it is gold in 艾欧泽亚
    // and flame orange in Harendotes, and a tank is blue in every style, as it is in the game.
    if (group == QStringLiteral("坦克"))     return QStringLiteral("blue");
    if (group == QStringLiteral("治疗"))     return QStringLiteral("green");
    if (group == QStringLiteral("近战"))     return QStringLiteral("red");
    if (group == QStringLiteral("远程物理")) return QStringLiteral("orange");
    if (group == QStringLiteral("魔法"))     return QStringLiteral("purple");
    return QStringLiteral("neutral400");
}

QString JobCatalog::categoryIcon(const QVariant &dutyCategory) const
{
    if (!dutyCategory.isValid() || dutyCategory.isNull())
        return {};
    return m_categoryIcons.value(dutyCategory.toString());
}

QVariantList JobCatalog::allJobs() const
{
    QList<int> ids = m_jobs.keys();
    std::ranges::sort(ids);

    QVariantList out;
    out.reserve(ids.size());
    for (int id : std::as_const(ids)) {
        const Job &job = m_jobs[id];
        QVariantMap entry;
        entry.insert(QStringLiteral("job_id"), job.id);
        entry.insert(QStringLiteral("job_name"), job.name);
        entry.insert(QStringLiteral("abbreviation"), job.abbreviation);
        entry.insert(QStringLiteral("role"), job.role);
        entry.insert(QStringLiteral("role_group"), job.roleGroup);
        entry.insert(QStringLiteral("icon"), job.framedIcon);
        out.append(entry);
    }
    return out;
}

QVariantList JobCatalog::battleJobs() const
{
    // 保持导随已有可选范围：role_group 区分战斗和生产职业；基础职业与限定
    // 职业仍可用于显示旧记录，但不能成为导随表单或截图识别的职业候选。
    static const QSet<int> baseClasses = {1, 2, 3, 4, 5, 6, 7, 26, 29};
    static const QSet<int> limitedJobs = {36, 43};
    QVariantList battle;
    const QVariantList all = allJobs();
    battle.reserve(all.size());
    for (const QVariant &value : all) {
        const QVariantMap job = value.toMap();
        if (job.value(QStringLiteral("role_group")).toString() == QStringLiteral("其他"))
            continue;
        const int jobId = job.value(QStringLiteral("job_id")).toInt();
        if (baseClasses.contains(jobId) || limitedJobs.contains(jobId))
            continue;
        battle.append(value);
    }
    return battle;
}

} // namespace mr
