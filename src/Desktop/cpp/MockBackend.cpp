#include "MockBackend.h"

#include "CollectorText.h"
#include "IpcFraming.h"
#include "JobCatalog.h"
#include "DutyCatalog.h"
#include "MockData.h"
#include "RunFormValidator.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

using namespace mr::mock;

namespace {

// The Global client the shipped protocol-profiles/global/global.2026.11.03.json records.
constexpr const char *kRecordedGlobalBuild = "2026.11.03.0000.0000";
constexpr const char *kRecordedGlobalProfile = "global.2026.11.03";
// DisplayTimeZone.MaxIdLength: the longest time-zone id a request may carry.
constexpr int kMaxTimeZoneIdLength = 100;

// ---------------------------------------------------------------------------
// The prototype's linear congruential generator, reproduced bit for bit so the
// dataset matches DOC/mentor-recorder-v2.dc.html.
// ---------------------------------------------------------------------------
class Lcg
{
public:
    explicit Lcg(quint32 seed) : m_state(seed) {}
    double next()
    {
        m_state = static_cast<quint32>((m_state * 1664525u) + 1013904223u);
        return static_cast<double>(m_state) / 4294967296.0;
    }

private:
    quint32 m_state;
};

struct Duty {
    int contentId;
    int territoryId;
    const char *name;
    const char *category;
    int level;
};

// Names and levels are the design prototype's; the level only sizes a drawn
// duration. No run carries either the level or the version: $defs/Run has neither,
// and the Desktop joins both in from the bundled catalogue (DutyCatalog::enrich),
// as it does against the Collector (audit 2026-12-06, J-2). Where the bundled
// catalogue (data/duties/cn.2026-09-04.json) has the same duty, the content_id
// is that duty's real id, so the record wizard's catalogue list and its 最近打过
// chips name the same duty the mock history shows. The others keep the
// prototype's ids, none of which is one of the real ids used here.
const Duty kDuties[] = {
    {  .contentId = 4, .territoryId = 1036, .name = "沙斯塔夏溶洞",         .category = "四人迷宫",   .level = 15},
    {  .contentId = 2, .territoryId = 1037, .name = "塔姆·塔拉墓园",        .category = "四人迷宫",   .level = 16},
    {  .contentId = 3, .territoryId = 1038, .name = "铜铃铜山",             .category = "四人迷宫",   .level = 17},
    { .contentId = 17, .territoryId = 160, .name = "天狼星灯塔",           .category = "四人迷宫",   .level = 32},
    { .contentId = 11, .territoryId = 1043, .name = "石卫塔",               .category = "四人迷宫",   .level = 28},
    { .contentId = 12, .territoryId = 1041, .name = "巴尔达姆霸国",         .category = "四人迷宫",   .level = 47},
    { .contentId = 20, .territoryId = 1045, .name = "魔大陆阿济兹拉",       .category = "四人迷宫",   .level = 59},
    { .contentId = 15, .territoryId = 1052, .name = "帝国南方堡",           .category = "四人迷宫",   .level = 67},
    { .contentId = 44, .territoryId = 1064, .name = "红玉海",               .category = "四人迷宫",   .level = 70},
    {.contentId = 659, .territoryId = 1070, .name = "格鲁格火山",           .category = "四人迷宫",   .level = 73},
    {.contentId = 649, .territoryId = 1073, .name = "水妖幻园",             .category = "四人迷宫",   .level = 80},
    {.contentId = 692, .territoryId = 1078, .name = "魔法宫殿",             .category = "四人迷宫",   .level = 85},
    {.contentId = 844, .territoryId = 1083, .name = "阿尔扎达尔海底遗迹群", .category = "四人迷宫",   .level = 90},
    { .contentId = 70, .territoryId = 1180, .name = "伊库拉尔堡垒",         .category = "四人迷宫",   .level = 93},
    { .contentId = 72, .territoryId = 1189, .name = "起源之矛",             .category = "四人迷宫",  .level = 100},
    { .contentId = 75, .territoryId = 1194, .name = "绯红蜂巢",             .category = "四人迷宫",  .level = 100},
    { .contentId = 56, .territoryId = 1060, .name = "伊弗利特讨伐战",       .category = "讨伐歼灭战", .level = 20},
    { .contentId = 57, .territoryId = 1062, .name = "泰坦讨伐战",           .category = "讨伐歼灭战", .level = 34},
    {.contentId = 239, .territoryId = 1090, .name = "神龙歼灭战",           .category = "讨伐歼灭战", .level = 70},
    {.contentId = 687, .territoryId = 1094, .name = "哈迪斯歼灭战",         .category = "讨伐歼灭战", .level = 80},
    {.contentId = 995, .territoryId = 1196, .name = "佐拉加歼灭战",         .category = "讨伐歼灭战",.level = 100},
    {.contentId = 120, .territoryId = 1200, .name = "魔航船虚无方舟",       .category = "大型任务",   .level = 50},
    {.contentId = 201, .territoryId = 1201, .name = "魔科学研究所",         .category = "大型任务",   .level = 60},
    {.contentId = 700, .territoryId = 1202, .name = "复制工厂废墟",         .category = "大型任务",   .level = 80},
    {.contentId = 300, .territoryId = 1300, .name = "行会令：新兵训练",     .category = "行会令",     .level = 10},
    {.contentId = 301, .territoryId = 1301, .name = "行会令：基础战术",     .category = "行会令",     .level = 15},
};
constexpr int kDutyCount = static_cast<int>(sizeof(kDuties) / sizeof(kDuties[0]));

// Extreme, savage and alliance-raid duties, real catalogue rows, so every 人数 /
// 难度 filter of the record wizard has something of the player's own. They are
// placed on a few recent runs after the random draw (generateRuns), which keeps
// the prototype's random stream - and every other run - unchanged.
const Duty kHighEndDuties[] = {
    {.contentId = 1015, .territoryId = 1248, .name = "朱诺：第一巡行",                  .category = "大型任务",   .level = 100},
    { .contentId = 278,  .territoryId = 730, .name = "神龙梦幻歼灭战",                  .category = "讨伐歼灭战",  .level = 70},
    { .contentId = 986, .territoryId = 1226, .name = "阿卡狄亚零式登天斗技场 轻量级1",   .category = "大型任务",   .level = 100},
    { .contentId = 866, .territoryId = 1054, .name = "灿烂神域阿格莱亚",                .category = "大型任务",    .level = 90},
    { .contentId = 996, .territoryId = 1201, .name = "佐拉加歼殛战",                    .category = "讨伐歼灭战", .level = 100},
};
constexpr int kHighEndOffsets[] = {1, 4, 8, 12, 16};

struct JobEntry {
    int id;
    const char *name;
    const char *roleGroup;
    const char *role;
};

// Real ClassJob row ids, so the extracted job icons resolve.
const JobEntry kJobs[] = {
    {.id = 19, .name = "骑士",     .roleGroup = "坦克",     .role = "TANK"},
    {.id = 21, .name = "战士",     .roleGroup = "坦克",     .role = "TANK"},
    {.id = 37, .name = "绝枪战士", .roleGroup = "坦克",     .role = "TANK"},
    {.id = 24, .name = "白魔法师", .roleGroup = "治疗",     .role = "HEALER"},
    {.id = 33, .name = "占星术士", .roleGroup = "治疗",     .role = "HEALER"},
    {.id = 40, .name = "贤者",     .roleGroup = "治疗",     .role = "HEALER"},
    {.id = 22, .name = "龙骑士",   .roleGroup = "近战",     .role = "DPS"},
    {.id = 30, .name = "忍者",     .roleGroup = "近战",     .role = "DPS"},
    {.id = 34, .name = "武士",     .roleGroup = "近战",     .role = "DPS"},
    {.id = 23, .name = "吟游诗人", .roleGroup = "远程物理", .role = "DPS"},
    {.id = 31, .name = "机工士",   .roleGroup = "远程物理", .role = "DPS"},
    {.id = 25, .name = "黑魔法师", .roleGroup = "魔法",     .role = "DPS"},
    {.id = 27, .name = "召唤师",   .roleGroup = "魔法",     .role = "DPS"},
    {.id = 35, .name = "赤魔法师", .roleGroup = "魔法",     .role = "DPS"},
};
constexpr int kJobCount = static_cast<int>(sizeof(kJobs) / sizeof(kJobs[0]));

QJsonObject changeEntry(const QString &field, const QJsonValue &oldValue,
                        const QJsonValue &newValue)
{
    QJsonObject object;
    object.insert(QStringLiteral("field"), field);
    object.insert(QStringLiteral("old_value"), oldValue);
    object.insert(QStringLiteral("new_value"), newValue);
    return object;
}

/// SemanticEventProcessor.CreateRun + DescribeCreation: the SYSTEM CREATE_AUTO revision
/// a run capture recorded opens its chain with (review DT4-X4). The Collector writes it
/// in the transaction that creates the row at the match, so it describes the run as it
/// stood then - the duty the match named, no job, no entry or end, result UNKNOWN - and
/// nothing that was learned or corrected afterwards.
QJsonObject creationRevision(const QJsonObject &run)
{
    const QJsonValue null(QJsonValue::Null);
    const QJsonValue matched = run.value(QStringLiteral("matched_at_utc"));
    const std::pair<const char *, QJsonValue> created[] = {
        {"run_id", run.value(QStringLiteral("run_id"))},
        {"revision", 1},
        {"capture_session_id", run.value(QStringLiteral("capture_session_id"))},
        {"region", run.value(QStringLiteral("region"))},
        {"protocol_profile_id", run.value(QStringLiteral("protocol_profile_id"))},
        {"mentor_roulette_id", run.value(QStringLiteral("mentor_roulette_id"))},
        {"content_id", run.value(QStringLiteral("content_id"))},
        {"territory_id", run.value(QStringLiteral("territory_id"))},
        {"duty_name", run.value(QStringLiteral("duty_name"))},
        {"duty_category", run.value(QStringLiteral("duty_category"))},
        {"job_id", null},
        {"job_name", null},
        {"role", QStringLiteral("UNKNOWN")},
        {"matched_at_utc", matched},
        {"entered_at_utc", null},
        {"ended_at_utc", null},
        {"duration_ms", null},
        {"result", QStringLiteral("UNKNOWN")},
        {"detection_confidence", QStringLiteral("MEDIUM")},
        {"source", QStringLiteral("AUTO_NETWORK")},
        {"contributes_to_goal", true},
        {"joined_in_progress", null},
        {"manually_created", false},
        {"manually_corrected", false},
        {"soft_deleted", false},
        {"created_at_utc", matched},
        {"updated_at_utc", matched},
    };
    QJsonArray changes;
    for (const auto &[field, value] : created)
        changes.append(changeEntry(QString::fromLatin1(field), null, value));

    QJsonObject revision;
    revision.insert(QStringLiteral("revision_id"),
                    mockUuid(run.value(QStringLiteral("run_id")).toString() + QStringLiteral(":revision:1")));
    revision.insert(QStringLiteral("run_id"), run.value(QStringLiteral("run_id")));
    revision.insert(QStringLiteral("revision"), 1);
    revision.insert(QStringLiteral("changed_at_utc"), matched);
    revision.insert(QStringLiteral("change_kind"), QStringLiteral("CREATE_AUTO"));
    revision.insert(QStringLiteral("reason"), null);
    revision.insert(QStringLiteral("actor"), QStringLiteral("SYSTEM"));
    revision.insert(QStringLiteral("changes"), changes);
    return revision;
}

/// RunMutationService.InitialChanges: a CREATE_MANUAL revision records the whole initial
/// value set, every old value null (docs/manual-correction.md section 2), so what the
/// player first entered stays readable in 修正历史 (review S33-1).
QJsonArray manualCreationChanges(const QJsonObject &run)
{
    const QJsonValue null(QJsonValue::Null);
    const auto value = [&run, &null](const char *field) {
        const QJsonValue stored = run.value(QLatin1String(field));
        return stored.isUndefined() ? null : stored;
    };
    const auto flag = [&run](const char *field, bool fallback) {
        return QJsonValue(run.value(QLatin1String(field)).toBool(fallback));
    };
    const std::pair<const char *, QJsonValue> created[] = {
        {"content_id", value("content_id")},
        {"duty_name", value("duty_name")},
        {"duty_category", value("duty_category")},
        {"job_id", value("job_id")},
        {"job_name", value("job_name")},
        {"role", value("role")},
        {"matched_at_utc", value("matched_at_utc")},
        {"entered_at_utc", value("entered_at_utc")},
        {"ended_at_utc", value("ended_at_utc")},
        {"duration_ms", value("duration_ms")},
        {"result", value("result")},
        {"contributes_to_goal", flag("contributes_to_goal", true)},
        {"note", value("note")},
        {"joined_in_progress", value("joined_in_progress")},
        {"soft_deleted", flag("soft_deleted", false)},
        {"pending_review", flag("pending_review", false)},
        {"manually_corrected", flag("manually_corrected", false)},
    };
    QJsonArray changes;
    for (const auto &[field, initial] : created)
        changes.append(changeEntry(QString::fromLatin1(field), null, initial));
    return changes;
}

/// One revision of a sample run, written the way the Collector writes it.
QJsonObject sampleRevision(const QJsonObject &run, const QString &changedAt, const char *kind,
                           const char *actor, const QString &reason, const QJsonArray &changes)
{
    const int number = run.value(QStringLiteral("revision")).toInt();
    QJsonObject revision;
    revision.insert(QStringLiteral("revision_id"),
                    mockUuid(run.value(QStringLiteral("run_id")).toString()
                             + QStringLiteral(":revision:%1").arg(number)));
    revision.insert(QStringLiteral("run_id"), run.value(QStringLiteral("run_id")));
    revision.insert(QStringLiteral("revision"), number);
    revision.insert(QStringLiteral("changed_at_utc"), changedAt);
    revision.insert(QStringLiteral("change_kind"), QString::fromLatin1(kind));
    revision.insert(QStringLiteral("reason"), reason);
    revision.insert(QStringLiteral("actor"), QString::fromLatin1(actor));
    revision.insert(QStringLiteral("changes"), changes);
    return revision;
}

/// The mutations RunMutationService makes idempotent by request_id, all of which answer a
/// replay with idempotent_replay: true.
bool isReplayableMutation(const QString &messageType)
{
    static const QSet<QString> types{
        QStringLiteral("CreateManualRun"), QStringLiteral("CorrectRun"),
        QStringLiteral("SoftDeleteRun"),   QStringLiteral("RestoreRun"),
        QStringLiteral("UndoRevision"),    QStringLiteral("UpdateAchievementBaseline"),
        QStringLiteral("BatchMutateRuns"), QStringLiteral("CreateCharacterProfile"),
        QStringLiteral("UpdateCharacterProfile"), QStringLiteral("DeleteCharacterProfile"),
        QStringLiteral("ResolveCharacterIdentity")};
    return types.contains(messageType);
}

/// A value the software left blank: null, absent, empty, or the 未知 / UNKNOWN placeholder.
bool blankRecordedValue(const QJsonValue &value)
{
    return value.isUndefined() || value.isNull() || value.toString() == QStringLiteral("未知")
           || value.toString() == QLatin1String("UNKNOWN")
           || (value.isString() && value.toString().isEmpty());
}

/// RunMutationRules.RecognisedTheRegion: capture recognised the region of an automatic run
/// that is not imported history; anyone else's region was the player's choice.
bool recognisedTheRegion(const QJsonObject &run)
{
    return run.value(QStringLiteral("source")).toString() == QLatin1String("AUTO_NETWORK")
           && !run.value(QStringLiteral("import_metadata")).isObject();
}

/// RunMutationRules.OverrulesTheRecord: whether a correction overrules what the software
/// recorded, and so marks the run 已修正. Saying how a run pending review went, filling a
/// duty or job the software left blank (null, or the 未知 / UNKNOWN placeholder), and the
/// note correct nothing; the zone moves with the duty, like the Collector's duty-identity
/// audit field, and whose character the run is filed under was never recorded about the
/// duty. A region capture recognised (\a regionRecognised) and moved away from a known one
/// does (lead decision L1-1, audit 2026-12-06). Everything else - a recorded duty, job or
/// time, a settled outcome - does.
bool overrulesTheRecord(bool wasPendingReview, bool regionRecognised, const QJsonArray &changes)
{
    static const QSet<QString> outcome{QStringLiteral("result"), QStringLiteral("pending_review"),
                                       QStringLiteral("contributes_to_goal")};
    static const QSet<QString> fillable{
        QStringLiteral("job_id"),      QStringLiteral("job_name"),     QStringLiteral("role"),
        QStringLiteral("role_group"),  QStringLiteral("content_id"),   QStringLiteral("duty_name"),
        QStringLiteral("duty_category"), QStringLiteral("joined_in_progress")};
    static const QSet<QString> neverACorrection{QStringLiteral("manually_corrected"),
                                                QStringLiteral("note"),
                                                QStringLiteral("territory_id"),
                                                QStringLiteral("profile_id")};
    return std::ranges::any_of(changes, [&](const auto &value) {
        const QJsonObject change = value.toObject();
        const QString field = change.value(QStringLiteral("field")).toString();
        if (neverACorrection.contains(field))
            return false;
        if (field == QLatin1String("region"))
            return regionRecognised
                   && change.value(QStringLiteral("old_value")).toString() != QLatin1String("UNKNOWN");
        if (outcome.contains(field))
            return !wasPendingReview;
        return !fillable.contains(field) || !blankRecordedValue(change.value(QStringLiteral("old_value")));
    });
}

/// RunRevisionRepository.IsConfirmingChange: 待复核 answered (true -> false), an UNKNOWN
/// result settled, or a job, duty or 中途加入 the software left blank filled in.
bool confirmingChange(const QJsonObject &change)
{
    const QString field = change.value(QStringLiteral("field")).toString();
    const QJsonValue oldValue = change.value(QStringLiteral("old_value"));
    const QJsonValue newValue = change.value(QStringLiteral("new_value"));
    if (field == QLatin1String("pending_review"))
        return oldValue == QJsonValue(true) && newValue == QJsonValue(false);
    if (field == QLatin1String("result"))
        return oldValue.toString() == QLatin1String("UNKNOWN") && newValue.isString()
               && newValue.toString() != QLatin1String("UNKNOWN");
    static const QSet<QString> fillable{QStringLiteral("job_id"), QStringLiteral("content_id"),
                                        QStringLiteral("duty_name"), QStringLiteral("joined_in_progress")};
    return fillable.contains(field) && blankRecordedValue(oldValue) && !blankRecordedValue(newValue);
}

/// RunRevisionRepository.IsConfirming: a confirming change, and nothing the software
/// recorded overruled. A revision does not say whose region it moved, so every move away
/// from a known region counts as overruling here: a hand-entered or imported run's region
/// moves only in a move revision, which confirms nothing anyway.
bool confirmingRevision(const QJsonArray &changes)
{
    const bool wasPending = std::ranges::any_of(changes, [](const auto &value) {
        const QJsonObject change = value.toObject();
        return change.value(QStringLiteral("field")).toString() == QLatin1String("pending_review")
               && change.value(QStringLiteral("old_value")) == QJsonValue(true);
    });
    return std::ranges::any_of(changes, [](const auto &value) { return confirmingChange(value.toObject()); })
           && !overrulesTheRecord(wasPending, true, changes);
}

/// RunRevisionRepository.IsUndoOf: \a undo puts back every change of \a target and changes
/// nothing else, apart from what an undo itself adds or leaves out - manually_corrected is
/// history and never reverted, and a character profile removed since goes to nobody.
bool undoesRevision(const QJsonArray &undo, const QJsonArray &target)
{
    const auto fieldOf = [](const QJsonObject &change) { return change.value(QStringLiteral("field")).toString(); };
    const auto profileReset = [&fieldOf](const QJsonObject &change) {
        const QJsonValue value = change.value(QStringLiteral("new_value"));
        return fieldOf(change) == QLatin1String("profile_id") && (value.isNull() || value.isUndefined());
    };
    QList<QJsonObject> reversible;
    for (const auto &value : target) {
        const QJsonObject change = value.toObject();
        if (fieldOf(change) != QLatin1String("manually_corrected"))
            reversible.append(change);
    }
    if (reversible.isEmpty())
        return false;
    const bool everyChangeBack = std::ranges::all_of(reversible, [&](const QJsonObject &change) {
        return std::ranges::any_of(undo, [&](const auto &value) {
            const QJsonObject back = value.toObject();
            return fieldOf(back) == fieldOf(change)
                   && back.value(QStringLiteral("old_value")) == change.value(QStringLiteral("new_value"))
                   && (back.value(QStringLiteral("new_value")) == change.value(QStringLiteral("old_value"))
                       || profileReset(back));
        });
    });
    const bool nothingElse = std::ranges::all_of(undo, [&](const auto &value) {
        const QJsonObject back = value.toObject();
        return fieldOf(back) == QLatin1String("manually_corrected") || profileReset(back)
               || std::ranges::any_of(reversible, [&](const QJsonObject &change) {
                      return fieldOf(change) == fieldOf(back);
                  });
    });
    return everyChangeBack && nothingElse;
}

/// RunRevisionRepository.IsReviewConfirmed over one run's revisions (audit 2026-11-26 K3-1,
/// re-review RB-1). An undo is recognised by structure - a user correction that exactly
/// reverses the revision right before it - and never confirms anything itself: it switches
/// the revision it ultimately takes back off, and an undo of that undo switches it on again.
/// So undoing a confirmation clears the mark, undoing that undo restores it (the
/// confirmation counts again), and undoing a system revision or a user's blanking of a
/// field never sets it. The latest confirming revision decides, while it is in force.
/// 改角色 and 迁移区服 change nothing a confirmation looks at; deletion and restore have
/// kinds of their own and system revisions another actor.
bool reviewConfirmedBy(QList<QJsonObject> &&revisions)
{
    std::ranges::sort(revisions, {}, [](const QJsonObject &revision) {
        return revision.value(QStringLiteral("revision")).toInt();
    });
    QList<qsizetype> takesBack(revisions.size(), 0);
    QList<bool> inForce(revisions.size(), false);
    qsizetype latestConfirming = -1;
    for (qsizetype i = 0; i < revisions.size(); ++i) {
        const QJsonObject &revision = revisions.at(i);
        const bool userCorrection = revision.value(QStringLiteral("actor")).toString() == QLatin1String("USER")
                                    && revision.value(QStringLiteral("change_kind")).toString() == QLatin1String("CORRECT");
        const QJsonArray changes = revision.value(QStringLiteral("changes")).toArray();
        if (i > 0 && userCorrection
            && revisions.at(i - 1).value(QStringLiteral("revision")).toInt()
                   == revision.value(QStringLiteral("revision")).toInt() - 1
            && undoesRevision(changes, revisions.at(i - 1).value(QStringLiteral("changes")).toArray())) {
            takesBack[i] = takesBack.at(i - 1);
            inForce[takesBack.at(i)] = !inForce.at(takesBack.at(i));
            continue;
        }
        takesBack[i] = i;
        inForce[i] = true;
        if (userCorrection && confirmingRevision(changes))
            latestConfirming = i;
    }
    return latestConfirming >= 0 && inForce.at(latestConfirming);
}

/// RunMutationService.IsUnsettledShape: the two shapes a closed run must never be put back
/// into - one that reads as still in flight, and one with no entry time whose result is
/// not 进本前取消, which the correction rules refuse to touch.
bool isUnsettledShape(const QJsonObject &run)
{
    return readsAsInFlight(run)
           || (run.value(QStringLiteral("result")).toString() != QLatin1String("CANCELLED_BEFORE_ENTRY")
               && !run.value(QStringLiteral("entered_at_utc")).isString());
}

/// RunMutationRules.ValidateFinalValue (Application/Mutations/RunMutationValidation.cs): the
/// catalogue key of the Collector's refusal, its code in `code`; nullptr when the run may exist.
const char *finalValueRefusal(const QJsonObject &run, QString *code)
{
    const QDateTime matched = fromIso(run.value(QStringLiteral("matched_at_utc")));
    const QDateTime entered = fromIso(run.value(QStringLiteral("entered_at_utc")));
    const QDateTime ended = fromIso(run.value(QStringLiteral("ended_at_utc")));
    const auto refuse = [code](const char *errorCode, const char *key) {
        *code = QString::fromLatin1(errorCode);
        return key;
    };
    if (matched.isValid() && entered.isValid() && matched > entered)
        return refuse("ERR_TIME_ORDER", "mutation.matched_after_entered");
    if (entered.isValid() && ended.isValid() && entered > ended)
        return refuse("ERR_TIME_ORDER", "mutation.entered_after_ended");
    // Without an entry time the two rules above never meet (D1-3, audit 2026-11-03).
    if (matched.isValid() && ended.isValid() && matched > ended)
        return refuse("ERR_TIME_ORDER", "mutation.matched_after_ended");
    if (run.value(QStringLiteral("result")).toString() == QLatin1String("CANCELLED_BEFORE_ENTRY")
        && (entered.isValid() || run.value(QStringLiteral("joined_in_progress")).isBool()))
        return refuse("ERR_BAD_REQUEST", "mutation.cancellation_with_entry");
    // A run may have no recalled endpoints, whatever its result and source (76095f0,
    // docs/manual-correction.md §7): the duration then stays unknown.
    const QJsonValue duration = run.value(QStringLiteral("duration_ms"));
    if (duration.isDouble() && duration.toDouble() < 0.0)
        return refuse("ERR_NEGATIVE_DURATION", "mutation.duration_negative");
    return nullptr;
}

} // namespace

namespace mr {

MockBackend::MockBackend(QObject *parent)
    : IBackend(parent), m_now(QDate(2026, 9, 4), QTime(21, 40, 12), QTimeZone::LocalTime)
{
    // SettingsRepository.EnsureDefaults: CN and TC each hold their own unnamed profile.
    // The sample player entered the baseline before the 60 days the dataset spans.
    CharacterProfileEntry *cn = findProfile(ensureCurrentProfile(QStringLiteral("CN")));
    cn->settings.baselineCompletedCount = 1374;
    cn->settings.baselineEffectiveAt = m_now.addDays(-60).toUTC();
    cn->settings.updatedAt = cn->settings.baselineEffectiveAt;
    cn->settings.auditEventId = mockUuid(QStringLiteral("baseline-audit-1"));
    ensureCurrentProfile(QStringLiteral("TC"));
    generateRuns();
    // Every sample run belongs to its region's own profile, as the schema-14 migration
    // files the records made before profiles existed.
    for (auto &&entry : m_runs) {
        QJsonObject run = entry.toObject();
        if (!run.contains(QStringLiteral("profile_id")))
            run.insert(QStringLiteral("profile_id"), ensureCurrentProfile(runRegion(run)));
        entry = run;
    }
    stampAllReviewConfirmed();
}

QString MockBackend::connectionDetail() const
{
    return QStringLiteral("模拟数据 · 未连接 Collector");
}

void MockBackend::setNpcapMissing(bool missing)
{
    if (m_npcapMissing == missing)
        return;
    m_npcapMissing = missing;
    if (missing)
        m_capturing = false;
    Q_EMIT connectionChanged();
}

void MockBackend::setAdapterUndetermined(bool undetermined)
{
    if (m_adapterUndetermined == undetermined)
        return;
    m_adapterUndetermined = undetermined;
    // A start the Collector refused never ran.
    if (undetermined)
        m_capturing = false;
    Q_EMIT connectionChanged();
}

void MockBackend::setLiveMode(LiveMode mode)
{
    if (m_liveMode == mode)
        return;
    m_liveMode = mode;
    emitStateChanged(currentRun().value(QStringLiteral("state")).toString());
}

void MockBackend::setRecordingFixture(const QString &state)
{
    // Each transition to healthy listening delivers one fresh game IPC message.
    // Re-reading the same fixture must not invent any additional traffic.
    if (state == QLatin1String("listening") && state != m_recordingFixture)
        ++m_fixtureListeningPackets;
    m_recordingFixture = state;
}

QJsonValue MockBackend::validationIdentitySteps() const
{
    if (!m_validationIdentityProbe)
        return {QJsonValue::Null};
    QJsonArray steps;
    for (const QString &marker : {QStringLiteral("character_a"), QStringLiteral("character_b"),
                                  QStringLiteral("character_a_again"), QStringLiteral("after_teleport"),
                                  QStringLiteral("after_duty")}) {
        if (m_validationIdentitySteps.contains(marker))
            steps.append(QJsonObject{{QStringLiteral("marker"), marker}, {QStringLiteral("named"), true}});
    }
    return steps;
}

void MockBackend::setValidationIdentityFixture(bool complete)
{
    m_validationIdentityProbe = true;
    m_validationIdentitySteps.clear();
    if (complete)
        m_validationIdentitySteps = {QStringLiteral("character_a"), QStringLiteral("character_b"),
                                     QStringLiteral("character_a_again")};
}

void MockBackend::setValidationFixture(const QString &state)
{
    m_validationState = state;
    m_capturing = false;
    m_validationMarkerCount = state == QLatin1String("RECORDING")
                                  || state == QLatin1String("STOPPING")
                                  || state == QLatin1String("COMPLETED")
                              ? 2
                              : 0;
    Q_EMIT connectionChanged();
}

void MockBackend::setFormalCaptureRunning(bool running)
{
    m_capturing = running;
    Q_EMIT connectionChanged();
}

void MockBackend::setUpdateAvailable(bool available)
{
    m_updateAvailable = available;
}

void MockBackend::setReplyDelay(int milliseconds, const QString &messageType)
{
    if (milliseconds > 0)
        m_replyDelays.insert(messageType, milliseconds);
    else
        m_replyDelays.remove(messageType);
}

void MockBackend::setMidstreamSuspected(bool suspected)
{
    if (m_midstreamSuspected == suspected)
        return;
    m_midstreamSuspected = suspected;
    // A midstream session is by definition one that is running and decoding
    // nothing, so the fixture turns capture on with it.
    if (suspected)
        m_capturing = true;
    Q_EMIT connectionChanged();
}

/// The $defs/LiveEvent fields every event carries, whatever its kind.
///
/// event_id is required by the contract and is what the shell de-duplicates a
/// reconnect replay by; sequence is monotonic per subscription.
///
/// emitted_at_utc is the real clock, not the dataset's fixed m_now: the shell
/// ignores state events emitted before it started (review OH-1) and capture
/// events older than its last answer, so a stamp from the fixture date made
/// every mock announcement silent (review DT2-X4).
QVariantMap MockBackend::liveEventEnvelope(const QString &eventType, const QString &kind)
{
    QVariantMap event;
    event.insert(QStringLiteral("event_id"), ipc::newRequestId());
    event.insert(QStringLiteral("event_type"), eventType);
    event.insert(QStringLiteral("kind"), kind);
    event.insert(QStringLiteral("emitted_at_utc"), isoUtc(QDateTime::currentDateTimeUtc()));
    event.insert(QStringLiteral("sequence"), ++m_liveSequence);
    return event;
}

void MockBackend::emitStateChanged(const QString &state)
{
    if (state.isEmpty() || unsupportedCaptureRegion())
        return;
    QVariantMap event = liveEventEnvelope(QStringLiteral("StateChanged"),
                                          QStringLiteral("run_state_changed"));
    event.insert(QStringLiteral("state"), state);
    event.insert(QStringLiteral("match_from_queue"), false);
    // The run rides along, exactly as it does on run_finished. Without it the
    // 进本 announcement has no duty name to speak at the moment it is spoken:
    // the current-run card is fetched asynchronously and still holds the
    // previous state's snapshot (review finding H-3). LiveEventBus.PublishState
    // sends the run as it stands at that state: at the match nothing is entered
    // and no duty is known yet; a terminal state carries the finished run.
    const QString liveState = currentRun().value(QStringLiteral("state")).toString();
    const bool inFlight = liveState != QLatin1String("IDLE");
    QJsonObject run;
    if (state == QLatin1String("MENTOR_MATCHED"))
        run = inFlight ? liveRun(liveState == QLatin1String("ENTERED_DUTY"), true) : QJsonObject();
    else if (state == QLatin1String("ENTERED_DUTY"))
        run = inFlight ? liveRun(true) : QJsonObject();
    else if (state != QLatin1String("IDLE"))
        run = finishLiveRun(state);
    if (!run.isEmpty())
        event.insert(QStringLiteral("run"), run.toVariantMap());
    Q_EMIT liveEvent(event);
}

void MockBackend::emitRunFinished(const QString &state)
{
    if (state.isEmpty() || unsupportedCaptureRegion())
        return;
    QVariantMap event = liveEventEnvelope(QStringLiteral("RunFinished"),
                                          QStringLiteral("run_finished"));
    event.insert(QStringLiteral("state"), state);
    const QJsonObject run = finishLiveRun(state);
    if (!run.isEmpty())
        event.insert(QStringLiteral("run"), run.toVariantMap());
    Q_EMIT liveEvent(event);
}

QJsonObject MockBackend::finishLiveRun(const QString &state)
{
    const QString liveState = currentRun().value(QStringLiteral("state")).toString();
    if (liveState != QLatin1String("MENTOR_MATCHED") && liveState != QLatin1String("ENTERED_DUTY"))
        return m_finishedRun;
    // RunStateProjection.TerminalFromResult read backwards. UNKNOWN_FINAL_STATE asks for
    // review; INTERRUPTED_PENDING_REVIEW is crash recovery's interrupted run, also to review.
    static const QHash<QString, QString> results{
        {QStringLiteral("COMPLETED"), QStringLiteral("COMPLETED")},
        {QStringLiteral("LEFT_OR_ABANDONED"), QStringLiteral("LEFT_OR_ABANDONED")},
        {QStringLiteral("CANCELLED_BEFORE_ENTRY"), QStringLiteral("CANCELLED_BEFORE_ENTRY")},
        {QStringLiteral("DISCONNECTED"), QStringLiteral("DISCONNECTED")},
        {QStringLiteral("INTERRUPTED"), QStringLiteral("INTERRUPTED")},
        {QStringLiteral("INTERRUPTED_PENDING_REVIEW"), QStringLiteral("INTERRUPTED")}};
    // A run cancelled before its entry is recorded as it stood at the match.
    QJsonObject run = liveRun(liveState == QLatin1String("ENTERED_DUTY"),
                              state == QLatin1String("CANCELLED_BEFORE_ENTRY"));
    // The live card is anchored to the dataset's fixed clock; the finished run ends now on the
    // real one, as the live events are stamped, and keeps the time the card showed it running.
    const QDateTime ended = QDateTime::currentDateTimeUtc();
    const qint64 shift = m_now.secsTo(ended);
    for (const char *field : {"matched_at_utc", "entered_at_utc", "created_at_utc"}) {
        const QString key = QString::fromLatin1(field);
        const QDateTime at = fromIso(run.value(key));
        if (at.isValid())
            run.insert(key, isoUtc(at.addSecs(shift)));
    }
    const QDateTime enteredAt = fromIso(run.value(QStringLiteral("entered_at_utc")));
    run.insert(QStringLiteral("result"), results.value(state, QStringLiteral("UNKNOWN")));
    run.insert(QStringLiteral("ended_at_utc"), isoUtc(ended));
    run.insert(QStringLiteral("duration_ms"), enteredAt.isValid()
                                                  ? QJsonValue(static_cast<double>(enteredAt.msecsTo(ended)))
                                                  : QJsonValue(QJsonValue::Null));
    run.insert(QStringLiteral("pending_review"), state == QLatin1String("UNKNOWN_FINAL_STATE")
                                                     || state == QLatin1String("INTERRUPTED_PENDING_REVIEW"));
    run.insert(QStringLiteral("updated_at_utc"), isoUtc(ended));
    run.insert(QStringLiteral("review_confirmed"), false);
    m_runs.append(run);
    m_revisions.append(creationRevision(run));
    m_finishedRun = std::move(run);
    // Between runs again: the next one the mock simulates is another run.
    m_liveMode = LiveMode::None;
    ++m_liveRunSerial;
    return m_finishedRun;
}

void MockBackend::simulateRunTransitions(const QString &finalState)
{
    // A fresh run is matched, whatever finished before.
    if (m_liveMode == LiveMode::None)
        m_liveMode = LiveMode::Entered;
    emitStateChanged(QStringLiteral("MENTOR_MATCHED"));
    emitStateChanged(QStringLiteral("ENTERED_DUTY"));
    if (finalState.isEmpty())
        return;
    emitStateChanged(finalState);
    // The real bus always publishes RunFinished for a terminal state, even
    // when StateChanged skipped it because the next duty popped immediately.
    // The terminal announcement and the 本次导随结果 question hang off it.
    if (finalState != QLatin1String("IDLE") && finalState != QLatin1String("MENTOR_MATCHED")
        && finalState != QLatin1String("ENTERED_DUTY")) {
        emitRunFinished(finalState);
    }
}

void MockBackend::resetRuns(const QJsonArray &runs)
{
    m_runs = runs;
    m_revisions = QJsonArray();
    // A run without profile_id belongs to its region's first profile (runProfileId), so
    // every region with runs has one, as after the schema-14 migration.
    for (const auto &run : runs)
        ensureCurrentProfile(runRegion(run.toObject()));
    // No revision confirms anything yet: review_confirmed false on every run, as sent.
    stampAllReviewConfirmed();
}

void MockBackend::resetRuns(const QJsonArray &runs, const QHash<QString, QString> &importFingerprints)
{
    resetRuns(runs);
    m_importFingerprints = importFingerprints;
}

void MockBackend::setAchievement(int goalCount, int baselineCompletedCount)
{
    setAchievement(QStringLiteral("CN"), goalCount, baselineCompletedCount);
}

void MockBackend::setAchievement(const QString &region, int goalCount, int baselineCompletedCount)
{
    Q_ASSERT(isRegion(region));
    CharacterProfileEntry *profile = findProfile(ensureCurrentProfile(region));
    profile->settings.goalCount = goalCount;
    profile->settings.baselineCompletedCount = baselineCompletedCount;
    // Set behind the history's back: no entry stored these values.
    profile->settings.auditEventId.clear();
}

MockBackend::AchievementSettings MockBackend::achievementSettings(const QString &region) const
{
    if (const CharacterProfileEntry *profile = currentProfile(region))
        return profile->settings;
    AchievementSettings defaults;
    defaults.baselineEffectiveAt = m_now.toUTC();
    defaults.updatedAt = defaults.baselineEffectiveAt;
    return defaults;
}

QString MockBackend::captureRegion() const
{
    return captureSettings().value(QStringLiteral("region_override")).toString(QStringLiteral("CN"));
}

bool MockBackend::unsupportedCaptureRegion() const
{
    // ProfileSelector: only TC has no profile that records (protocol-profiles/tc holds just
    // tc-unsupported.json). GLOBAL 2026.11.03 records with a verified profile and Global is
    // offered self-calibration like CN, so the mock's GLOBAL records too (audit 2026-11-26 J-1).
    return captureRegion() == QLatin1String("TC");
}

// ---------------------------------------------------------------------------
// Dataset generation
// ---------------------------------------------------------------------------

void MockBackend::generateRuns()
{
    Lcg rng(20260904u);

    struct Draft {
        QDateTime matched;
        QDateTime entered;
        QDateTime ended;
        const Duty *duty = nullptr;
        const JobEntry *job = nullptr;
        QString result;
        bool hasDuration = false;
        qint64 durationMs = 0;
    };

    static const struct { const char *code; double weight; } kWeights[] = {
        {.code = "COMPLETED", .weight = 0.78},
        {.code = "LEFT_OR_ABANDONED", .weight = 0.09},
        {.code = "CANCELLED_BEFORE_ENTRY", .weight = 0.06},
        {.code = "DISCONNECTED", .weight = 0.03},
        {.code = "INTERRUPTED", .weight = 0.02},
        {.code = "UNKNOWN", .weight = 0.02},
    };

    QList<Draft> drafts;
    drafts.reserve(96);

    for (int i = 0; i < 96; ++i) {
        Draft draft;

        const int daysAgo = static_cast<int>(std::floor(std::pow(rng.next(), 1.3) * 60.0));
        QDateTime moment = m_now.addDays(-daysAgo);
        const int hour = 18 + static_cast<int>(std::floor(rng.next() * 5.0));
        const int minute = static_cast<int>(std::floor(rng.next() * 60.0));
        const int second = static_cast<int>(std::floor(rng.next() * 60.0));
        moment.setTime(QTime(hour, minute, second));
        if (moment > m_now)
            moment = m_now.addMSecs(-static_cast<qint64>(3600000.0 * (1.0 + (rng.next() * 4.0))));

        // These conditionals must short-circuit exactly like the prototype's
        // ternaries, otherwise the random stream drifts.
        if (rng.next() >= 0.02)
            draft.duty = &kDuties[static_cast<int>(std::pow(rng.next(), 1.6) * kDutyCount)];
        if (rng.next() >= 0.06)
            draft.job = &kJobs[static_cast<int>(std::pow(rng.next(), 1.4) * kJobCount)];

        const double roll = rng.next();
        double acc = 0.0;
        draft.result = QStringLiteral("UNKNOWN");
        for (const auto &weight : kWeights) {
            acc += weight.weight;
            if (roll < acc) {
                draft.result = QString::fromLatin1(weight.code);
                break;
            }
        }

        draft.matched = moment;
        if (draft.result != QLatin1String("CANCELLED_BEFORE_ENTRY")) {
            draft.entered =
                draft.matched.addMSecs(static_cast<qint64>((40.0 + (rng.next() * 80.0)) * 1000.0));

            double base = 18.0;
            if (draft.duty) {
                const QString category = QString::fromUtf8(draft.duty->category);
                if (category == QStringLiteral("讨伐歼灭战"))
                    base = 8.0;
                else if (category == QStringLiteral("大型任务"))
                    base = 26.0;
                else if (category == QStringLiteral("行会令"))
                    base = 10.0;
                else if (draft.duty->level < 50)
                    base = 17.0;
                else if (draft.duty->level < 80)
                    base = 20.0;
                else
                    base = 22.0;
            }
            const double minutes = draft.result == QLatin1String("COMPLETED")
                                       ? base * (0.8 + (rng.next() * 0.5))
                                       : base * (0.15 + (rng.next() * 0.6));
            // An UNKNOWN run is one the state machine closed without a result
            // (UNKNOWN_FINAL_STATE), so it has an end like the others. Without one
            // it would read as still in flight for good (RunMutationRules
            // .ReadsAsInFlight): left out of every statistic and listed as 进行中.
            // No draw is spent here, so the random stream is unchanged.
            if (draft.result != QLatin1String("INTERRUPTED")) {
                draft.ended = draft.entered.addMSecs(static_cast<qint64>(minutes * 60000.0));
                draft.hasDuration = true;
                draft.durationMs = draft.entered.msecsTo(draft.ended);
            }
        } else {
            draft.ended =
                draft.matched.addMSecs(static_cast<qint64>((30.0 + (rng.next() * 60.0)) * 1000.0));
        }

        rng.next(); // the prototype spends one draw on the run id suffix
        drafts.append(draft);
    }

    std::ranges::stable_sort(drafts,
                     [](const Draft &a, const Draft &b) { return a.matched < b.matched; });

    m_runs = QJsonArray();
    m_revisions = QJsonArray();

    for (int i = 0; i < drafts.size(); ++i) {
        const Draft &draft = drafts.at(i);
        const Duty *duty = draft.duty;
        const JobEntry *job = draft.job;

        QJsonObject run;
        run.insert(QStringLiteral("run_id"), mockUuid(QStringLiteral("mentor-run-%1").arg(i)));
        run.insert(QStringLiteral("revision"), 1);
        run.insert(QStringLiteral("capture_session_id"),
                   mockUuid(QStringLiteral("capture-session-1")));
        run.insert(QStringLiteral("region"), QStringLiteral("CN"));
        run.insert(QStringLiteral("game_build"), QStringLiteral("2026.08.12.0000.0000"));
        run.insert(QStringLiteral("protocol_profile_id"), QStringLiteral("cn/2026.08.12"));
        run.insert(QStringLiteral("mentor_roulette_id"), 9);
        run.insert(QStringLiteral("content_id"),
                   duty ? QJsonValue(duty->contentId) : QJsonValue(QJsonValue::Null));
        run.insert(QStringLiteral("territory_id"),
                   duty ? QJsonValue(duty->territoryId) : QJsonValue(QJsonValue::Null));
        run.insert(QStringLiteral("duty_name"),
                   duty ? QJsonValue(QString::fromUtf8(duty->name))
                        : QJsonValue(QJsonValue::Null));
        run.insert(QStringLiteral("duty_category"),
                   duty ? QJsonValue(QString::fromUtf8(duty->category))
                        : QJsonValue(QJsonValue::Null));
        run.insert(QStringLiteral("job_id"),
                   job ? QJsonValue(job->id) : QJsonValue(QJsonValue::Null));
        run.insert(QStringLiteral("job_name"),
                   QString::fromUtf8(job ? job->name : "未知"));
        run.insert(QStringLiteral("role"),
                   QString::fromLatin1(job ? job->role : "UNKNOWN"));
        run.insert(QStringLiteral("matched_at_utc"), isoUtc(draft.matched));
        run.insert(QStringLiteral("entered_at_utc"),
                   draft.entered.isValid() ? QJsonValue(isoUtc(draft.entered))
                                           : QJsonValue(QJsonValue::Null));
        run.insert(QStringLiteral("ended_at_utc"),
                   draft.ended.isValid() ? QJsonValue(isoUtc(draft.ended))
                                         : QJsonValue(QJsonValue::Null));
        run.insert(QStringLiteral("duration_ms"),
                   draft.hasDuration ? QJsonValue(static_cast<double>(draft.durationMs))
                                     : QJsonValue(QJsonValue::Null));
        run.insert(QStringLiteral("result"), draft.result);
        run.insert(QStringLiteral("detection_confidence"),
                   (duty && job) ? QStringLiteral("HIGH") : QStringLiteral("MEDIUM"));
        run.insert(QStringLiteral("source"), QStringLiteral("AUTO_NETWORK"));
        run.insert(QStringLiteral("contributes_to_goal"), true);
        run.insert(QStringLiteral("manually_created"), false);
        run.insert(QStringLiteral("manually_corrected"), false);
        run.insert(QStringLiteral("soft_deleted"), false);
        run.insert(QStringLiteral("pending_review"), false);
        run.insert(QStringLiteral("note"), QString());
        // How the duty was entered ($defs/Run.joined_in_progress): most runs at the start, a
        // few joined in progress, and some recorded before the signal existed (null). Taken
        // from the index, so the prototype's random stream is untouched.
        run.insert(QStringLiteral("joined_in_progress"),
                   draft.result == QLatin1String("CANCELLED_BEFORE_ENTRY") || i % 3 == 1
                       ? QJsonValue(QJsonValue::Null)
                       : QJsonValue(i % 7 == 4));
        // Every serialised Run carries the field, null when there is no
        // reflection; seedReflections() fills the prototype's six in below.
        run.insert(QStringLiteral("reflection"), QJsonValue(QJsonValue::Null));
        run.insert(QStringLiteral("created_at_utc"), isoUtc(draft.matched));
        run.insert(QStringLiteral("updated_at_utc"),
                   isoUtc(draft.ended.isValid() ? draft.ended : draft.matched));
        m_runs.append(run);
    }

    for (int i = 0; std::cmp_less(i, sizeof(kHighEndOffsets) / sizeof(kHighEndOffsets[0])); ++i) {
        const int index = static_cast<int>(m_runs.size()) - kHighEndOffsets[i];
        if (index < 0)
            continue;
        const Duty &duty = kHighEndDuties[i];
        QJsonObject run = m_runs.at(index).toObject();
        run.insert(QStringLiteral("content_id"), duty.contentId);
        run.insert(QStringLiteral("territory_id"), duty.territoryId);
        run.insert(QStringLiteral("duty_name"), QString::fromUtf8(duty.name));
        run.insert(QStringLiteral("duty_category"), QString::fromUtf8(duty.category));
        m_runs.replace(index, run);
    }

    if (m_runs.size() <= 71)
        return;

    // -- the hand-placed edge cases from the prototype ----------------------

    // A DISCONNECTED verdict the user corrected to COMPLETED, with the
    // revision that records why.
    QJsonObject corrected = m_runs.at(10).toObject();
    const QDateTime entered = fromIso(corrected.value(QStringLiteral("entered_at_utc")));
    if (entered.isValid()) {
        const QDateTime ended = entered.addSecs(19LL * 60);
        corrected.insert(QStringLiteral("result"), QStringLiteral("COMPLETED"));
        corrected.insert(QStringLiteral("ended_at_utc"), isoUtc(ended));
        corrected.insert(QStringLiteral("duration_ms"), static_cast<double>(19 * 60 * 1000));
        corrected.insert(QStringLiteral("manually_corrected"), true);
        corrected.insert(QStringLiteral("revision"), 2);
        m_runs.replace(10, corrected);

        QJsonArray changes;
        changes.append(changeEntry(QStringLiteral("result"),
                                   QStringLiteral("DISCONNECTED"),
                                   QStringLiteral("COMPLETED")));
        changes.append(changeEntry(QStringLiteral("ended_at_utc"),
                                   QJsonValue(QJsonValue::Null), isoUtc(ended)));

        QJsonObject revision;
        revision.insert(QStringLiteral("revision_id"), mockUuid(QStringLiteral("rev-10-2")));
        revision.insert(QStringLiteral("run_id"), corrected.value(QStringLiteral("run_id")));
        revision.insert(QStringLiteral("revision"), 2);
        revision.insert(QStringLiteral("changed_at_utc"),
                        isoUtc(fromIso(corrected.value(QStringLiteral("matched_at_utc")))
                                   .addSecs(2LL * 3600)));
        revision.insert(QStringLiteral("change_kind"), QStringLiteral("CORRECT"));
        revision.insert(QStringLiteral("reason"),
                        QStringLiteral("网络中断，实际已通关（队友截图确认）"));
        revision.insert(QStringLiteral("actor"), QStringLiteral("USER"));
        revision.insert(QStringLiteral("changes"), changes);
        m_revisions.append(revision);
    }

    // A manually back-filled run.
    QJsonObject manual = m_runs.at(40).toObject();
    manual.insert(QStringLiteral("source"), QStringLiteral("MANUAL"));
    manual.insert(QStringLiteral("manually_created"), true);
    manual.insert(QStringLiteral("mentor_roulette_id"), QJsonValue(QJsonValue::Null));
    manual.insert(QStringLiteral("protocol_profile_id"), QJsonValue(QJsonValue::Null));
    manual.insert(QStringLiteral("capture_session_id"), QJsonValue(QJsonValue::Null));
    manual.insert(QStringLiteral("detection_confidence"), QStringLiteral("NONE"));
    manual.insert(QStringLiteral("job_id"), QJsonValue(QJsonValue::Null));
    manual.insert(QStringLiteral("job_name"), QStringLiteral("未知"));
    manual.insert(QStringLiteral("role"), QStringLiteral("UNKNOWN"));
    manual.insert(QStringLiteral("note"), QStringLiteral("程序未运行时手动补录"));
    m_runs.replace(40, manual);

    QJsonObject manualRevision;
    manualRevision.insert(QStringLiteral("revision_id"), mockUuid(QStringLiteral("rev-40-1")));
    manualRevision.insert(QStringLiteral("run_id"), manual.value(QStringLiteral("run_id")));
    manualRevision.insert(QStringLiteral("revision"), 1);
    manualRevision.insert(QStringLiteral("changed_at_utc"),
                          manual.value(QStringLiteral("created_at_utc")));
    manualRevision.insert(QStringLiteral("change_kind"), QStringLiteral("CREATE_MANUAL"));
    manualRevision.insert(QStringLiteral("reason"), QStringLiteral("程序未运行时手动补录"));
    manualRevision.insert(QStringLiteral("actor"), QStringLiteral("USER"));
    manualRevision.insert(QStringLiteral("changes"), manualCreationChanges(manual));
    m_revisions.append(manualRevision);

    // Two runs the crash-recovery service closed without evidence, exactly as
    // CrashRecoveryService closes a run left open: INTERRUPTED, or 进本前取消 when it
    // never entered, at LOW confidence and pending review, ended at the restart, through
    // a SYSTEM revision whose changes say what it was before - still in flight. It never
    // infers a clear and leaves the duration unknown. The dashboard banner, the history
    // marker and the 确认 action have something real-shaped to render.
    for (int index : {62, 63}) {
        QJsonObject review = m_runs.at(index).toObject();
        const bool hadEntered = review.value(QStringLiteral("entered_at_utc")).isString();
        const QJsonValue restartedAt = review.value(QStringLiteral("ended_at_utc"));
        const QString closedAs = hadEntered ? QStringLiteral("INTERRUPTED")
                                         : QStringLiteral("CANCELLED_BEFORE_ENTRY");
        const QJsonArray changes{
            changeEntry(QStringLiteral("ended_at_utc"), QJsonValue(QJsonValue::Null), restartedAt),
            changeEntry(QStringLiteral("result"), QStringLiteral("UNKNOWN"), closedAs),
            changeEntry(QStringLiteral("pending_review"), false, true),
            changeEntry(QStringLiteral("detection_confidence"),
                        review.value(QStringLiteral("detection_confidence")), QStringLiteral("LOW")),
        };
        review.insert(QStringLiteral("result"), closedAs);
        review.insert(QStringLiteral("duration_ms"), QJsonValue(QJsonValue::Null));
        review.insert(QStringLiteral("pending_review"), true);
        review.insert(QStringLiteral("detection_confidence"), QStringLiteral("LOW"));
        review.insert(QStringLiteral("revision"), 2);
        review.insert(QStringLiteral("updated_at_utc"), restartedAt);
        m_runs.replace(index, review);
        m_revisions.append(sampleRevision(
            review, restartedAt.toString(), "CORRECT", "SYSTEM",
            hadEntered ? QStringLiteral("程序重启时发现未完结记录，已记为中断并标记待复核。")
                    : QStringLiteral("程序重启时发现未完结记录，它尚未进入副本，已记为进本前取消并标记待复核。"),
            changes));
    }

    // A soft-deleted duplicate: listed only on request, never counted. The player
    // deleted it, and said why, through a revision like every other change
    // (RunMutationService.SoftDeleteRun).
    QJsonObject deleted = m_runs.at(55).toObject();
    const QString deletedAt =
        isoUtc(fromIso(deleted.value(QStringLiteral("matched_at_utc"))).addSecs(3LL * 3600));
    deleted.insert(QStringLiteral("soft_deleted"), true);
    deleted.insert(QStringLiteral("revision"), 2);
    deleted.insert(QStringLiteral("updated_at_utc"), deletedAt);
    m_runs.replace(55, deleted);
    m_revisions.append(sampleRevision(deleted, deletedAt, "SOFT_DELETE", "USER",
                                      QStringLiteral("重复记录"),
                                      QJsonArray{changeEntry(QStringLiteral("soft_deleted"), false, true)}));

    // Two runs with a missing field, so the "unknown" buckets are populated.
    QJsonObject noJob = m_runs.at(70).toObject();
    noJob.insert(QStringLiteral("job_id"), QJsonValue(QJsonValue::Null));
    noJob.insert(QStringLiteral("job_name"), QStringLiteral("未知"));
    noJob.insert(QStringLiteral("role"), QStringLiteral("UNKNOWN"));
    noJob.insert(QStringLiteral("detection_confidence"), QStringLiteral("MEDIUM"));
    m_runs.replace(70, noJob);

    QJsonObject noDuty = m_runs.at(71).toObject();
    for (const char *field : {"content_id", "territory_id", "duty_name", "duty_category"}) {
        noDuty.insert(QString::fromLatin1(field), QJsonValue(QJsonValue::Null));
    }
    noDuty.insert(QStringLiteral("detection_confidence"), QStringLiteral("MEDIUM"));
    m_runs.replace(71, noDuty);

    // Every run capture recorded opens its chain with its creation; the manual one
    // above opens with its CREATE_MANUAL.
    for (const auto &value : std::as_const(m_runs)) {
        const QJsonObject run = value.toObject();
        if (run.value(QStringLiteral("source")).toString() == QLatin1String("AUTO_NETWORK"))
            m_revisions.append(creationRevision(run));
    }

    seedReflections();
}

// ---------------------------------------------------------------------------
// 导随心得
//
// The prototype (DOC/表单提交后设计/mentor-recorder-ff14.dc.html, const RF=)
// takes the last nine COMPLETED, non-deleted runs and writes a reflection on
// six of them, five minutes after each run ended. Reproduced literally so the
// dashboard panel and the history flags look like the design.
// ---------------------------------------------------------------------------

void MockBackend::seedReflections()
{
    static const struct { const char *mood; const char *text; } kReflections[] = {
        {.mood = "good", .text = "新人坦克第一次打灯塔，全程语音提醒机制，最后一个 boss 一次过。他说以后想练奶妈。"},
        {.mood = "ok",   .text = "队里两个新人都不说话，机制靶子吃满，好在没灭。下次进本先打个招呼。"},
        {.mood = "bad",  .text = "第二个 boss 灭了三次，DPS 一直站在圈里。忍住没说重话，退本后还是有点烦躁。"},
        {.mood = "good", .text = "占星带三个新人打神龙，念了一遍机制顺序，居然全员存活。回城收到两张感谢卡。"},
        {.mood = "ok",   .text = "佐拉加，新人不会看地板，一直吃塔。打完顺手给了两条宏。"},
        {.mood = "good", .text = "老玩家练小号，节奏极快，十二分钟出本。轻松的一次。"},
    };
    static const int kSlots[] = {0, 2, 3, 5, 6, 8};

    QList<int> completed;
    for (int i = 0; i < m_runs.size(); ++i) {
        const QJsonObject run = m_runs.at(i).toObject();
        if (!isSoftDeleted(run)
            && run.value(QStringLiteral("result")).toString() == QLatin1String("COMPLETED")) {
            completed.append(i);
        }
    }
    if (completed.size() < 9)
        return;
    const QList<int> lastNine = completed.mid(completed.size() - 9);

    for (int i = 0; i < 6; ++i) {
        QJsonObject run = m_runs.at(lastNine.at(kSlots[i])).toObject();
        const QDateTime ended = fromIso(run.value(QStringLiteral("ended_at_utc")));
        if (!ended.isValid())
            continue;
        const QString at = isoUtc(ended.addSecs(5LL * 60));

        QJsonObject reflection;
        reflection.insert(QStringLiteral("mood"), QString::fromLatin1(kReflections[i].mood));
        reflection.insert(QStringLiteral("text"), QString::fromUtf8(kReflections[i].text));
        reflection.insert(QStringLiteral("created_at_utc"), at);
        reflection.insert(QStringLiteral("updated_at_utc"), at);
        run.insert(QStringLiteral("reflection"), reflection);
        m_runs.replace(lastNine.at(kSlots[i]), run);
    }
}

// ---------------------------------------------------------------------------
// Status payloads
// ---------------------------------------------------------------------------

namespace {

QJsonObject mockHypothesis(const char *name, const char *label, const char *opcode,
                           const char *direction, const char *group, int expectedLength,
                           bool researchEligible)
{
    return QJsonObject{
        {QStringLiteral("profile_id"), QStringLiteral("cn.2026.08.05.candidate")},
        {QStringLiteral("name"), QString::fromUtf8(name)},
        {QStringLiteral("label"), QString::fromUtf8(label)},
        {QStringLiteral("opcode"), QString::fromUtf8(opcode)},
        {QStringLiteral("direction"), QString::fromUtf8(direction)},
        {QStringLiteral("group"), QString::fromUtf8(group)},
        {QStringLiteral("expected_length"), expectedLength},
        {QStringLiteral("research_eligible"), researchEligible},
    };
}

// $defs/CandidateHypothesis, pinned to the fixed, non-obfuscated declarations in
// protocol-profiles/cn/cn.2026.08.05.candidate.json. Eligibility is the same closed
// catalogue used by mock settings validation; payloads above 512 bytes stay out.
QJsonArray mockCandidateHypotheses()
{
    return QJsonArray{
        mockHypothesis("QUEUE_REGISTRATION", "排本登记", "0x03bb", "C2S", "queue", 128, true),
        mockHypothesis("QUEUE_REGISTRATION_PRECURSOR", "请求报文（与排本无关）", "0x0104", "C2S", "queue", 8, true),
        mockHypothesis("QUEUE_ACK_B0", "周期性服务器报文（原以为是登记应答）", "0x00b0", "S2C", "queue", 8, true),
        mockHypothesis("QUEUE_ACK_20B", "请求回执（0x0104 的回复）", "0x020b", "S2C", "queue", 8, true),
        mockHypothesis("FINDER_ACTION", "副本查找器操作（第 0 字节 = 随机任务编号）", "0x034b", "C2S", "queue", 24, true),
        mockHypothesis("FINDER_STATE_NOTIFICATION", "副本查找器状态更新", "0x0323", "S2C", "finder", 40, true),
        mockHypothesis("ZONE_LOAD_C2S_0178", "进本／换区 请求 0178", "0x0178", "C2S", "zone_load", 72, true),
        mockHypothesis("ZONE_LOAD_C2S_008F", "进本／换区 请求 008f", "0x008f", "C2S", "zone_load", 8, true),
        mockHypothesis("ZONE_LOAD_C2S_00E8", "进本／换区 请求 00e8", "0x00e8", "C2S", "zone_load", 8, true),
        mockHypothesis("ZONE_LOAD_C2S_024D", "进本／换区 请求 024d", "0x024d", "C2S", "zone_load", 8, true),
        mockHypothesis("ZONE_LOAD_C2S_0187", "进本／换区 请求 0187", "0x0187", "C2S", "zone_load", 8, true),
        mockHypothesis("ZONE_LOAD_C2S_0281", "进本／换区 请求 0281", "0x0281", "C2S", "zone_load", 8, true),
        mockHypothesis("ZONE_LOAD_C2S_01A2", "进本／换区 请求 01a2", "0x01a2", "C2S", "zone_load", 24, true),
        mockHypothesis("ZONE_LOAD_S2C_01B8", "进本／换区 加载 01b8", "0x01b8", "S2C", "zone_load", 3672, false),
        mockHypothesis("ZONE_LOAD_S2C_0077", "进本／换区 加载 0077", "0x0077", "S2C", "zone_load", 640, false),
        mockHypothesis("ZONE_LOAD_S2C_0347", "进本／换区 加载 0347", "0x0347", "S2C", "zone_load", 808, false),
        mockHypothesis("ZONE_LOAD_S2C_014A", "进本／换区 加载 014a", "0x014a", "S2C", "zone_load", 456, true),
        mockHypothesis("ZONE_LOAD_S2C_0325", "进本／换区 加载 0325", "0x0325", "S2C", "zone_load", 144, true),
        mockHypothesis("ZONE_LOAD_S2C_031D", "进本／换区 加载 031d", "0x031d", "S2C", "zone_load", 448, true),
        mockHypothesis("ZONE_LOAD_S2C_0153", "进本／换区 加载 0153", "0x0153", "S2C", "zone_load", 360, true),
        mockHypothesis("ZONE_LOAD_S2C_0214", "进本／换区 加载 0214", "0x0214", "S2C", "zone_load", 424, true),
        mockHypothesis("ZONE_LOAD_S2C_0149", "进本／换区 加载 0149", "0x0149", "S2C", "zone_load", 104, true),
        mockHypothesis("ZONE_LOAD_S2C_025A", "进本／换区 加载 025a", "0x025a", "S2C", "zone_load", 104, true),
        mockHypothesis("ZONE_LOAD_S2C_02FC", "进本／换区 加载 02fc", "0x02fc", "S2C", "zone_load", 104, true),
        mockHypothesis("INIT_ZONE_S2C_028D", "区域初始化（含区域编号）", "0x028d", "S2C", "identity", 136, true),
        mockHypothesis("CLASS_INFO_S2C_0350", "职业信息更新", "0x0350", "S2C", "identity", 16, true),
    };
}

} // namespace

QJsonArray MockBackend::declaredCandidateHypotheses()
{
    return mockCandidateHypotheses();
}

QJsonObject MockBackend::captureStatus() const
{
    const bool running = m_capturing && !m_npcapMissing;
    const bool candidateEnabled = captureSettings()
                                      .value(QStringLiteral("candidate_validation_enabled"))
                                      .toBool();

    QJsonObject status;
    status.insert(QStringLiteral("state"),
                  running ? QStringLiteral("RUNNING") : QStringLiteral("STOPPED"));
    status.insert(QStringLiteral("capture_session_id"),
                  running ? QJsonValue(mockUuid(QStringLiteral("capture-session-1")))
                          : QJsonValue(QJsonValue::Null));
    status.insert(QStringLiteral("npcap_installed"), !m_npcapMissing);
    status.insert(QStringLiteral("npcap_version"),
                  m_npcapMissing ? QJsonValue(QJsonValue::Null)
                                 : QJsonValue(QStringLiteral("1.79")));
    status.insert(QStringLiteral("ffxiv_running"), true);
    status.insert(QStringLiteral("ffxiv_process_id"), 18244);
    status.insert(QStringLiteral("game_selection_required"), false);
    status.insert(QStringLiteral("game_selection_reason"), QStringLiteral("NONE"));
    status.insert(QStringLiteral("game_processes"), QJsonArray{QJsonObject{
        {QStringLiteral("process_id"), 18244},
        {QStringLiteral("started_at_utc"), QStringLiteral("2026-09-04T12:00:00.000Z")},
        {QStringLiteral("selection_token"), QStringLiteral("aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee")}}});
    status.insert(QStringLiteral("game_build"), candidateEnabled
                      ? QStringLiteral("2026.08.05.0000.0000")
                      : QStringLiteral("2026.08.12.0000.0000"));
    status.insert(QStringLiteral("region"), QStringLiteral("CN"));
    // Candidate mode keeps formal parsing fail-closed. Both mock projections
    // remain explicitly synthetic and never claim a verified event profile.
    status.insert(QStringLiteral("profile_status"), candidateEnabled
                      ? QStringLiteral("UNSUPPORTED_BUILD") : QStringLiteral("UNVERIFIED"));
    status.insert(QStringLiteral("candidate_validation_enabled"), candidateEnabled);
    status.insert(QStringLiteral("candidate_profile_id"),
                  candidateEnabled ? QJsonValue(QStringLiteral("cn.2026.08.05.candidate"))
                                   : QJsonValue(QJsonValue::Null));
    status.insert(QStringLiteral("candidate_observation_count"), static_cast<int>(m_candidateObservations.size()));
    status.insert(QStringLiteral("candidate_hypotheses"), mockCandidateHypotheses());
    status.insert(QStringLiteral("adapter_id"), m_adapterUndetermined
                      ? QJsonValue(QJsonValue::Null) : QJsonValue(QStringLiteral("Ethernet")));
    status.insert(QStringLiteral("connection_count"), running ? 1 : 0);
    status.insert(QStringLiteral("started_at_utc"),
                  running ? QJsonValue(isoUtc(m_now.addSecs(-((2 * 3600) + (14 * 60) + 9))))
                          : QJsonValue(QJsonValue::Null));
    status.insert(QStringLiteral("packets_observed"), 918432 + m_fixtureListeningPackets);
    status.insert(QStringLiteral("packets_dropped"), 0);
    status.insert(QStringLiteral("queue_depth"), running ? 3 : 0);
    status.insert(QStringLiteral("queue_capacity"), 4096);
    // The refusal's own sentence beside the code (contracts/CHANGELOG.md
    // 2026-11-04), as the Collector sends it: Npcap's guidance behind
    // ERR_NPCAP_MISSING, and behind ERR_BAD_REQUEST the card the 2026-11-03
    // report could not determine. The page words the first code itself and
    // reads the second from here.
    CollectorSentence refusal;
    QJsonValue refusalCode(QJsonValue::Null);
    if (m_npcapMissing) {
        refusal = collectorSentence("capture.npcap.not_installed");
        refusalCode = QStringLiteral("ERR_NPCAP_MISSING");
    } else if (m_adapterUndetermined) {
        refusal = collectorSentence("capture.start.adapter_undetermined");
        refusalCode = QStringLiteral("ERR_BAD_REQUEST");
    }
    status.insert(QStringLiteral("last_error_code"), refusalCode);
    status.insert(QStringLiteral("last_error_text"), refusal.chinese.isEmpty()
                      ? QJsonValue(QJsonValue::Null) : QJsonValue(refusal.chinese));
    status.insert(QStringLiteral("last_error_ref"), refusal.ref.isEmpty()
                      ? QJsonValue(QJsonValue::Null) : QJsonValue(refusal.ref));
    if (m_adapterUndetermined) {
        // The TCP-table reading behind the refusal: the game's connections map
        // to no card of Npcap's. Both are the game's own traffic (no web
        // connection to port 80/443), so game_traffic_connections counts them
        // as the Collector does since audit 2026-12-06 K4-1.
        status.insert(QStringLiteral("network_path"), QJsonObject{
            {QStringLiteral("query_ipv4"), QStringLiteral("OK")},
            {QStringLiteral("query_ipv6"), QStringLiteral("OK")},
            {QStringLiteral("query_adapters"), QStringLiteral("OK")},
            {QStringLiteral("kind"), QStringLiteral("UNMAPPED")},
            {QStringLiteral("ipv4_connections"), 2},
            {QStringLiteral("game_traffic_connections"), 2},
            {QStringLiteral("unmapped_ipv4_connections"), 2},
            {QStringLiteral("matching_interfaces"), 0},
            {QStringLiteral("candidate_limit_reached"), false},
            {QStringLiteral("ipv6_capture_supported"), false}});
    }
    // Constants the user can verify at runtime: the injected hook is never
    // used and the monitor is always the passive Npcap path.
    status.insert(QStringLiteral("monitor_type"), QStringLiteral("WinPCap"));
    status.insert(QStringLiteral("injected_hook_enabled"), false);

    status.insert(QStringLiteral("uptime_ms"),
                  running ? static_cast<double>(((2 * 3600) + (14 * 60) + 9) * 1000) : 0.0);

    // The contract's own counter names since contracts/CHANGELOG.md entry 14.
    // The mock reports the same fields the Collector does, so the diagnostics
    // page is exercised offline through exactly the path it uses live.
    status.insert(QStringLiteral("message_rate_per_second"),
                  running && !m_midstreamSuspected ? 38.2 : 0.0);
    status.insert(QStringLiteral("connection_count"), running ? 1 : 0);
    // A midstream session decodes nothing at all and only accumulates decode
    // errors; that is the whole point of the fixture.
    status.insert(QStringLiteral("messages_decoded"),
                  running && !m_midstreamSuspected ? 917994 + m_fixtureListeningPackets : 0);
    status.insert(QStringLiteral("ipc_decoded"), running && !m_midstreamSuspected ? 917900 + m_fixtureListeningPackets : 0);
    int decodeErrors = 0;
    if (running)
        decodeErrors = m_midstreamSuspected ? 24518 : 438;
    status.insert(QStringLiteral("decode_errors"), decodeErrors);
    status.insert(QStringLiteral("parse_ok_count"), running && !candidateEnabled ? 12879 : 0);
    status.insert(QStringLiteral("parse_fail_count"), running && !candidateEnabled ? 52 : 0);
    status.insert(QStringLiteral("duplicate_count"), running && !candidateEnabled ? 17 : 0);
    // Undeclared opcodes: the bulk of ordinary traffic, counted but not failed
    // (contracts/CHANGELOG.md entry 18).
    status.insert(QStringLiteral("ignored_count"), running && !candidateEnabled ? 904841 + m_fixtureListeningPackets : 0);
    // A run that is matched but not yet entered has the match announcement as its
    // most recent valid event (contracts/CHANGELOG.md 2026-09-19), so that fixture
    // is the one that exercises MATCH_ANNOUNCED offline; every other fixture keeps
    // the settled duty result. Before this the mock reported DUTY_RESULT always and
    // no screenshot or test ever reached the new token (2026-09-21 audit, finding 20).
    const bool announced = m_liveMode == LiveMode::Matched;
    status.insert(QStringLiteral("last_valid_event_at_utc"),
                  running && !candidateEnabled
                          ? QJsonValue(isoUtc(m_now.addSecs(announced ? -95 : -128)))
                          : QJsonValue(QJsonValue::Null));
    status.insert(QStringLiteral("last_valid_event_kind"),
                  running && !candidateEnabled
                          ? QJsonValue(announced ? QStringLiteral("MATCH_ANNOUNCED")
                                                 : QStringLiteral("DUTY_RESULT"))
                          : QJsonValue(QJsonValue::Null));
    // Oodle disclosure fields: which signature table the decoder is using. The decoder's
    // built-in table ("builtin", as the contract names it) belongs to no profile, so the
    // profile id and its status are null, as the Collector reports them.
    status.insert(QStringLiteral("oodle_signature_source"),
                  running ? QJsonValue(QStringLiteral("builtin"))
                          : QJsonValue(QJsonValue::Null));
    status.insert(QStringLiteral("oodle_profile_id"), QJsonValue(QJsonValue::Null));
    status.insert(QStringLiteral("oodle_profile_status"), QJsonValue(QJsonValue::Null));

    // docs/live-validation-guide.md section 6: the CN client keeps its zone
    // connection across teleports, so a capture started after login never
    // recovers on its own. The Collector says so; the desktop only repeats it.
    status.insert(QStringLiteral("midstream_suspected"),
                  running && m_midstreamSuspected);
    const CollectorSentence midstream = collectorSentence("capture.hint.midstream");
    status.insert(QStringLiteral("hint"), running && m_midstreamSuspected
                                              ? QJsonValue(midstream.chinese)
                                              : QJsonValue(QJsonValue::Null));
    status.insert(QStringLiteral("hint_ref"), running && m_midstreamSuspected
                                                  ? QJsonValue(midstream.ref)
                                                  : QJsonValue(QJsonValue::Null));

    status.insert(QStringLiteral("recent_parser_errors"),
                  candidateEnabled ? QJsonArray() : recentParserErrors());

    // 本机校准. While a draft is being observed or confirmed the build has no
    // profile at all (UNSUPPORTED_BUILD); once one is written on this machine
    // it is VERIFIED like any other, and says where it came from.
    const QJsonObject calibration = calibrationStatus();
    if (!calibration.isEmpty()) {
        // A verified shared profile records while calibration stays armed beside
        // it, so it is bound without being DONE.
        const bool sharedBound = sharedProfileBound();
        const bool bound = sharedBound || localProfileBound();
        status.insert(QStringLiteral("calibration"), calibration);
        status.insert(QStringLiteral("game_build"), QStringLiteral("2026.09.01.0000.0000"));
        status.insert(QStringLiteral("profile_status"),
                      bound ? QStringLiteral("VERIFIED") : QStringLiteral("UNSUPPORTED_BUILD"));
        status.insert(QStringLiteral("profile_origin"),
                      !bound ? QJsonValue(QJsonValue::Null)
                             : QJsonValue(sharedBound ? QStringLiteral("SHARED_CALIBRATION")
                                                      : QStringLiteral("LOCAL_CALIBRATION")));
        status.insert(QStringLiteral("calibration_bound_at_utc"),
                      calibration.value(QStringLiteral("bound_at_utc")));
    }
    if (!m_recordingFixture.isEmpty()) {
        // The three 游戏未运行 fixtures. Plain "waiting" is the first-ever run:
        // no install directory has been remembered, so the Collector cannot name
        // a version either. The two suffixed ones are the ordinary case after
        // that - the installed version was read off disk and the profile
        // question is already answered - with and without a usable profile.
        const bool waiting = m_recordingFixture.startsWith(QLatin1String("waiting"));
        const bool buildKnown = waiting && m_recordingFixture != QLatin1String("waiting");
        status.insert(QStringLiteral("ffxiv_running"), !waiting);
        status.insert(QStringLiteral("profile_status"),
                      m_recordingFixture == QLatin1String("listening")
                              || m_recordingFixture == QLatin1String("waiting-verified")
                          ? QStringLiteral("VERIFIED") : QStringLiteral("NONE"));
        if (m_recordingFixture == QLatin1String("checking")) status.remove(QStringLiteral("profile_status"));
        if (waiting) {
            status.insert(QStringLiteral("game_processes"), QJsonArray());
            status.insert(QStringLiteral("state"), QStringLiteral("STOPPED"));
            status.insert(QStringLiteral("ffxiv_process_id"), QJsonValue::Null);
        }
        if (waiting && !buildKnown) {
            status.insert(QStringLiteral("game_build"), QJsonValue::Null);
            status.insert(QStringLiteral("region"), QStringLiteral("UNKNOWN"));
        }
        if (buildKnown) {
            status.insert(QStringLiteral("game_build"), QStringLiteral("2026.09.01.0000.0000"));
            status.insert(QStringLiteral("region"), QStringLiteral("CN"));
            // A profile that ships with the software, so no 来源 to name.
            status.insert(QStringLiteral("profile_origin"), QJsonValue::Null);
        }
        if (m_recordingFixture == QLatin1String("waiting-calibrating")) {
            // 尚无可用档案：采集服务为这个版本备好校准，但游戏启动前什么也观察不到。
            status.insert(QStringLiteral("profile_status"), QStringLiteral("UNSUPPORTED_BUILD"));
            QJsonObject waitingCalibration{
                {QStringLiteral("state"), QStringLiteral("WAITING")},
                {QStringLiteral("game_build"), QStringLiteral("2026.09.01.0000.0000")},
                {QStringLiteral("template_profile_id"), QStringLiteral("cn.2026.08.05")},
                {QStringLiteral("local_profile_id"), QJsonValue::Null},
                {QStringLiteral("bound_at_utc"), QJsonValue::Null},
                {QStringLiteral("blockers"), QJsonArray()},
                {QStringLiteral("progress"),
                 QJsonObject{{QStringLiteral("finder_request_seen"), false},
                             {QStringLiteral("pop_seen"), false},
                             {QStringLiteral("pop_shape_seen"), false},
                             {QStringLiteral("zone_clusters"), 0},
                             {QStringLiteral("duty_entry_seen"), false},
                             {QStringLiteral("duty_exit_seen"), false}}},
                {QStringLiteral("events"), QJsonArray()}};
            // 共享校准 fixtures still apply, so the closed-game chain can be seen
            // deferring to a card that is fetching or awaiting consent.
            if (!m_sharedState.isEmpty())
                waitingCalibration.insert(QStringLiteral("shared"), sharedCalibrationStatus());
            status.insert(QStringLiteral("calibration"), waitingCalibration);
        }
    }
    if (m_recordingFixture.startsWith(QLatin1String("multiple"))) {
        auto choices = status.value(QStringLiteral("game_processes")).toArray();
        auto second = choices.first().toObject();
        second[QStringLiteral("process_id")] = 18245;
        second[QStringLiteral("started_at_utc")] = QStringLiteral("2026-09-04T12:30:00.000Z");
        second[QStringLiteral("selection_token")] = QStringLiteral("bbbbbbbb-cccc-4ddd-8eee-ffffffffffff");
        if (m_recordingFixture == QLatin1String("multiple-exited")) choices = QJsonArray{second};
        else choices.append(second);
        const bool chosen = m_selectedGameProcessId > 0;
        status[QStringLiteral("game_processes")] = choices;
        status[QStringLiteral("game_selection_required")] = !chosen;
        if (chosen)
            status[QStringLiteral("game_selection_reason")] = QStringLiteral("NONE");
        else
            status[QStringLiteral("game_selection_reason")] = m_recordingFixture == QLatin1String("multiple-exited")
                ? QStringLiteral("EXITED") : QStringLiteral("MULTIPLE");
        status[QStringLiteral("ffxiv_process_id")] = chosen ? QJsonValue(m_selectedGameProcessId) : QJsonValue(QJsonValue::Null);
        status[QStringLiteral("ffxiv_running")] = chosen;
        status[QStringLiteral("state")] = chosen ? QStringLiteral("RUNNING") : QStringLiteral("STOPPED");
        status[QStringLiteral("profile_status")] = chosen ? QStringLiteral("VERIFIED") : QStringLiteral("NONE");
        if (!chosen) {
            // Nothing is locked, so nothing runs and no client's build or region
            // is read: the Collector reports GameProcessDetection.NotRunning and
            // matches no profile (review OX-6).
            status[QStringLiteral("capture_session_id")] = QJsonValue::Null;
            status[QStringLiteral("started_at_utc")] = QJsonValue::Null;
            status[QStringLiteral("game_build")] = QJsonValue::Null;
            status[QStringLiteral("region")] = QStringLiteral("UNKNOWN");
            status[QStringLiteral("profile_origin")] = QJsonValue::Null;
        }
    }
    if (captureRegion() == QLatin1String("GLOBAL")
        && status.value(QStringLiteral("region")).toString() == QLatin1String("CN")) {
        // The same fixtures on a Global client: a client whose build was read is the one the
        // shipped profile global.2026.11.03 records. A calibration fixture keeps its own build,
        // one no profile covers, as the Collector offers self-calibration on Global too.
        status.insert(QStringLiteral("region"), QStringLiteral("GLOBAL"));
        // Candidate validation reads a build no profile records, and the candidate it
        // describes is Global's, not the CN one (re-review RD-6).
        if (candidateEnabled && calibration.isEmpty()) {
            applyGlobalCandidateValidation(status);
        } else if (calibration.isEmpty() && status.value(QStringLiteral("game_build")).isString()) {
            status.insert(QStringLiteral("game_build"), QString::fromLatin1(kRecordedGlobalBuild));
            if (status.value(QStringLiteral("oodle_profile_id")).isString())
                status.insert(QStringLiteral("oodle_profile_id"), QString::fromLatin1(kRecordedGlobalProfile));
        }
    }
    if (unsupportedCaptureRegion()) {
        // The client's build is still read from its install directory, so the profile
        // decides: LiveProtocolPipeline.ToCaptureStatus keeps it with UNSUPPORTED_BUILD.
        status.insert(QStringLiteral("region"), captureRegion());
        status.insert(QStringLiteral("profile_status"), QStringLiteral("UNSUPPORTED_BUILD"));
        status.insert(QStringLiteral("candidate_hypotheses"), QJsonArray());
        status.insert(QStringLiteral("recent_parser_errors"), QJsonArray());
        for (const auto *field : {"profile_origin", "candidate_profile_id",
                                 "oodle_signature_source", "oodle_profile_id", "oodle_profile_status",
                                 "last_valid_event_at_utc", "last_valid_event_kind", "calibration_bound_at_utc"})
            status.insert(QString::fromLatin1(field), QJsonValue(QJsonValue::Null));
        for (const auto *field : {"parse_ok_count", "parse_fail_count", "duplicate_count", "ignored_count",
                                 "messages_decoded", "ipc_decoded", "message_rate_per_second"})
            status.insert(QString::fromLatin1(field), 0);
        status.remove(QStringLiteral("calibration"));
    }
    if (m_candidateRound)
        applyCandidateRoundFixture(status);
    return status;
}

QJsonObject MockBackend::captureSettings() const
{
    QJsonObject settings = m_captureSettings;
    // Defaults a fresh Collector would report. They are merged rather than
    // replaced so a value written through UpdateCaptureSettings survives.
    // On by default, like the Collector: listening has to precede login.
    if (!settings.contains(QStringLiteral("follow_game")))
        settings.insert(QStringLiteral("follow_game"), true);
    if (!settings.contains(QStringLiteral("autostart")))
        settings.insert(QStringLiteral("autostart"), false);
    if (!settings.contains(QStringLiteral("adapter_id")))
        settings.insert(QStringLiteral("adapter_id"), QJsonValue(QJsonValue::Null));
    if (!settings.contains(QStringLiteral("log_retention_days")))
        settings.insert(QStringLiteral("log_retention_days"), 7);
    if (!settings.contains(QStringLiteral("allow_without_profile")))
        settings.insert(QStringLiteral("allow_without_profile"), false);
    if (!settings.contains(QStringLiteral("region_override")))
        settings.insert(QStringLiteral("region_override"), QJsonValue(QJsonValue::Null));
    if (!settings.contains(QStringLiteral("candidate_validation_enabled")))
        settings.insert(QStringLiteral("candidate_validation_enabled"), false);
    const bool maintainerRound = settings.value(QStringLiteral("candidate_validation_enabled")).toBool()
        && !m_candidatePlayerRoundActive;
    for (const auto *key : {"candidate_round_id", "candidate_round_profile_id"})
        if (maintainerRound || !settings.contains(QLatin1String(key)))
            settings.insert(QLatin1String(key), QJsonValue(QJsonValue::Null));
    // On by default, like the Collector: off means fail-closed silence on
    // every patch day.
    if (!settings.contains(QStringLiteral("auto_calibration_enabled")))
        settings.insert(QStringLiteral("auto_calibration_enabled"), true);
    // Default on, like the Collector (docs/privacy-boundary.md §8.2). The mock has no
    // network client either way.
    if (!settings.contains(QStringLiteral("shared_calibration_enabled")))
        settings.insert(QStringLiteral("shared_calibration_enabled"), true);
    // Default on, like the Collector (docs/privacy-boundary.md §8.4): notify
    // only, and this backend never reads anything from the network.
    if (!settings.contains(QStringLiteral("update_check_enabled")))
        settings.insert(QStringLiteral("update_check_enabled"), true);
    // Default on, like the Collector: CN and GLOBAL tell characters apart (identificationOf).
    if (!settings.contains(QStringLiteral("character_identification_enabled")))
        settings.insert(QStringLiteral("character_identification_enabled"), true);
    if (!settings.contains(QStringLiteral("research_payload_opcodes")))
        settings.insert(QStringLiteral("research_payload_opcodes"), QJsonArray());
    return settings;
}

QJsonArray MockBackend::runEvents(const QString &runId) const
{
    const int index = indexOfRun(runId);
    if (index < 0)
        return {};
    const QJsonObject run = m_runs.at(index).toObject();
    // A manually created run never had network events, and inventing some
    // would be the exact kind of lie the events tab exists to avoid.
    if (run.value(QStringLiteral("manually_created")).toBool(false))
        return {};

    // The Collector's own names (Domain/Events/SemanticEvent.cs) and the fields
    // SemanticEventProcessor.DetailJson keeps for them (review DT3-X2). The pop
    // opens the run, the zone load enters the duty, and the run ends with
    // whatever closed it - the result screen only for a clear. opcode null is
    // an event the Collector generates itself.
    struct Step {
        const char *type;
        const char *field;
        const char *opcode;
    };
    const QString result = run.value(QStringLiteral("result")).toString();
    const Step end = [&result] {
        if (result == QLatin1String("COMPLETED"))
            return Step{.type = "DUTY_RESULT", .field = "ended_at_utc", .opcode = "0x0271"};
        if (result == QLatin1String("CANCELLED_BEFORE_ENTRY"))
            return Step{.type = "MATCH_CANCELLED", .field = "ended_at_utc", .opcode = "0x0142"};
        if (result == QLatin1String("DISCONNECTED"))
            return Step{.type = "CONNECTION_LOST", .field = "ended_at_utc", .opcode = nullptr};
        return Step{.type = "INSTANCE_LEFT", .field = "ended_at_utc", .opcode = "0x02A4"};
    }();
    const Step steps[] = {
        {.type = "CONTENT_FINDER_POP", .field = "matched_at_utc", .opcode = "0x0142"},
        {.type = "ZONE_INITIALIZATION", .field = "entered_at_utc", .opcode = "0x01A3"},
        end,
    };

    QJsonArray events;
    int ordinal = 0;
    for (const Step &step : steps) {
        const QJsonValue at = run.value(QLatin1String(step.field));
        if (!at.isString())
            continue;
        ++ordinal;
        const QLatin1String type(step.type);
        const bool observed = step.opcode != nullptr;

        QJsonValue parsed(QJsonValue::Null);
        if (type == QLatin1String("CONTENT_FINDER_POP")) {
            parsed = QJsonObject{
                {QStringLiteral("roulette_id"), run.value(QStringLiteral("mentor_roulette_id"))},
                {QStringLiteral("content_id"), run.value(QStringLiteral("content_id"))}};
        } else if (type == QLatin1String("ZONE_INITIALIZATION")) {
            parsed = QJsonObject{
                {QStringLiteral("content_id"), run.value(QStringLiteral("content_id"))},
                {QStringLiteral("territory_id"), run.value(QStringLiteral("territory_id"))}};
        }

        QJsonObject entry;
        entry.insert(QStringLiteral("event_id"),
                     mockUuid(QStringLiteral("event-%1-%2").arg(index).arg(ordinal)));
        entry.insert(QStringLiteral("event_type"), QString(type));
        entry.insert(QStringLiteral("observed_at_utc"), at);
        entry.insert(QStringLiteral("direction"),
                     observed ? QJsonValue(QStringLiteral("S2C")) : QJsonValue(QJsonValue::Null));
        entry.insert(QStringLiteral("opcode"), observed ? QJsonValue(QString::fromLatin1(step.opcode))
                                                        : QJsonValue(QJsonValue::Null));
        // A 12-hex-digit prefix of a payload hash, exactly like the trace sink
        // writes: never the payload itself.
        entry.insert(QStringLiteral("payload_hash"),
                     observed ? QJsonValue(mockUuid(QStringLiteral("hash-%1-%2").arg(index).arg(ordinal))
                                               .remove(QLatin1Char('-'))
                                               .left(12))
                              : QJsonValue(QJsonValue::Null));
        // $defs/RunEventEntry.parser_status: PARSED / SYNTHETIC / UNKNOWN.
        entry.insert(QStringLiteral("parser_status"),
                     observed ? QStringLiteral("PARSED") : QStringLiteral("SYNTHETIC"));
        entry.insert(QStringLiteral("protocol_profile_id"),
                     run.value(QStringLiteral("protocol_profile_id")));
        entry.insert(QStringLiteral("parsed"), parsed);
        events.append(entry);
    }
    return events;
}

QJsonObject MockBackend::captureValidationStatus() const
{
    // A wait that is given up (取消等待, or the time limit) passes through STOPPING
    // and ends COMPLETED with reason CANCELLED; recording never started, so the
    // counts, the start time and the trace stay null (CaptureValidationController).
    const bool cancelling = m_validationState == QLatin1String("CANCELLING");
    const bool cancelled = m_validationState == QLatin1String("CANCELLED");
    QString state = m_validationState;
    if (cancelling)
        state = QStringLiteral("STOPPING");
    else if (cancelled)
        state = QStringLiteral("COMPLETED");
    const bool active = state == QLatin1String("WAITING")
                        || state == QLatin1String("RECORDING")
                        || state == QLatin1String("STOPPING");
    const bool measured = !cancelling && !cancelled
                          && (state == QLatin1String("RECORDING")
                              || state == QLatin1String("STOPPING")
                              || state == QLatin1String("COMPLETED"));
    const bool completed = !cancelled && state == QLatin1String("COMPLETED");
    const bool failed = state == QLatin1String("FAILED");
    // The Collector's sentence for each state (CaptureValidationService), with its
    // catalogue reference beside it.
    QString reason = state;
    const char *messageKey = "capture.validation.idle";
    if (cancelled) {
        reason = QStringLiteral("CANCELLED");
        messageKey = "capture.validation.cancelled";
    } else if (state == QLatin1String("WAITING")) {
        reason = QStringLiteral("WAITING_RESTART");
        messageKey = "capture.validation.waiting_restart_connected";
    } else if (state == QLatin1String("RECORDING")) {
        reason = QStringLiteral("RECORDING");
        messageKey = "capture.validation.recording";
    } else if (state == QLatin1String("STOPPING")) {
        reason = QStringLiteral("STOPPING");
        messageKey = "capture.validation.stopping";
    } else if (completed) {
        reason = QStringLiteral("COMPLETED");
        messageKey = "capture.validation.completed";
    } else if (failed) {
        reason = QStringLiteral("FAILED");
        messageKey = "capture.validation.failed";
    }
    const CollectorSentence message = collectorSentence(messageKey);

    const QJsonValue nullValue(QJsonValue::Null);
    return QJsonObject{
        {QStringLiteral("state"), state},
        {QStringLiteral("active"), active},
        {QStringLiteral("reason"), reason},
        {QStringLiteral("message"), message.chinese},
        {QStringLiteral("message_ref"), message.ref},
        {QStringLiteral("session_id"), state == QLatin1String("IDLE")
                                               ? nullValue
                                               : QJsonValue(QStringLiteral("mock-validation-session"))},
        {QStringLiteral("started_at_utc"), measured
                                                  ? QJsonValue(isoUtc(m_now.addSecs(-312)))
                                                  : nullValue},
        {QStringLiteral("ended_at_utc"), completed || failed || cancelled
                                                ? QJsonValue(isoUtc(m_now))
                                                : nullValue},
        {QStringLiteral("message_count"), measured ? QJsonValue(1842) : nullValue},
        {QStringLiteral("marker_count"), measured ? QJsonValue(m_validationMarkerCount)
                                                   : nullValue},
        {QStringLiteral("decode_error_count"), measured ? QJsonValue(3) : nullValue},
        {QStringLiteral("queue_dropped"), measured ? QJsonValue(0) : nullValue},
        {QStringLiteral("truncated"), false},
        // Three confirmed logins read as told apart; anything less is still incomplete.
        {QStringLiteral("identity_probe"), m_validationIdentityProbe},
        {QStringLiteral("identity_result"), !m_validationIdentityProbe
                                                   ? nullValue
                                                   : QJsonValue(m_validationIdentitySteps.contains(QStringLiteral("character_a"))
                                                                        && m_validationIdentitySteps.contains(QStringLiteral("character_b"))
                                                                        && m_validationIdentitySteps.contains(QStringLiteral("character_a_again"))
                                                                    ? QStringLiteral("DISTINGUISHED")
                                                                    : QStringLiteral("INCOMPLETE"))},
        {QStringLiteral("identity_steps"), validationIdentitySteps()},
        {QStringLiteral("trace_path"), completed
                                             ? QJsonValue(QStringLiteral("C:/mock-only/trace.jsonl"))
                                             : nullValue},
        {QStringLiteral("sha256_path"), completed
                                              ? QJsonValue(QStringLiteral("C:/mock-only/trace.jsonl.sha256"))
                                              : nullValue},
        {QStringLiteral("sha256"), completed
                                         ? QJsonValue(QString(64, QLatin1Char('a')))
                                         : nullValue},
        {QStringLiteral("error_code"), failed
                                             ? QJsonValue(QStringLiteral("ERR_TRACE_WRITE"))
                                             : nullValue},
    };
}

QJsonArray MockBackend::recentParserErrors() const
{
    // Sample rows from the prototype. They are flagged as mock data here and
    // nowhere else: the IPC backend forwards whatever the Collector reports.
    if (m_npcapMissing)
        return {};

    const auto row = [this](int minutesAgo, const char *code, const char *opcode,
                            const char *message) {
        QJsonObject entry;
        entry.insert(QStringLiteral("at_utc"),
                     m_now.addSecs(-60LL * minutesAgo)
                         .toUTC()
                         .toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss.zzzZ")));
        entry.insert(QStringLiteral("code"), QString::fromLatin1(code));
        entry.insert(QStringLiteral("opcode"), QString::fromLatin1(opcode));
        entry.insert(QStringLiteral("direction"), QStringLiteral("S2C"));
        entry.insert(QStringLiteral("message"), QString::fromUtf8(message));
        return entry;
    };
    return QJsonArray{
        row(71, "E_LEN_MISMATCH", "0x01A3",
            "opcode 0x01A3 \u671f\u671b 0x3C0 \u5b57\u8282\uff0c\u5b9e\u9645 0x3B8\uff1b"
            "\u5df2\u5ffd\u7565\uff0c\u72b6\u6001\u672a\u66f4\u65b0"),
        // An undeclared opcode is never listed here (it is ignored_count); a field read past
        // the end of its message is.
        row(2, "E_OFFSET_OOB", "0x0271",
            "opcode 0x0271 字段偏移 0x48 超出消息长度 0x40；"
            "已忽略，状态未更新"),
        row(1, "E_FIELD_CONSTRAINT", "0x0142",
            "roulette_id=0 \u4e0d\u6ee1\u8db3\u7ea6\u675f [1,64]"),
    };
}

QJsonObject MockBackend::collectorStatus() const
{
    QJsonObject status;
    status.insert(QStringLiteral("collector_version"), QStringLiteral("0.2.2-mock"));
    status.insert(QStringLiteral("protocol_version"), ipc::kProtocolVersion);
    status.insert(QStringLiteral("schema_version"), 1);
    status.insert(QStringLiteral("database_ready"), true);
    // A real directory: TtsService plays online speech only from the
    // tts-cache folder next to this file (docs/privacy-boundary.md §8.3).
    status.insert(QStringLiteral("database_path"),
                  QDir::toNativeSeparators(dataDirectory()
                                           + QStringLiteral("/mentor_recorder.db")));
    status.insert(QStringLiteral("uptime_ms"), static_cast<double>((2 * 3600 * 1000) + (14 * 60 * 1000)));
    const QJsonObject capture = captureStatus();
    status.insert(QStringLiteral("capture"), capture);
    // GetStatus.game and the two Oodle disclosures exactly as CaptureWire.StatusExtras
    // reports them: the game facts are the capture snapshot's, the install path is known
    // whenever a client is followed, and the default Oodle mode reads a copy of the game
    // executable (DEC-OODLE-01). Without install_path_readable the status projection waits
    // for it whenever the build is unknown (AutomaticRecordingController::project).
    const bool gameRunning = capture.value(QStringLiteral("ffxiv_running")).toBool();
    status.insert(QStringLiteral("game"), QJsonObject{
        {QStringLiteral("running"), gameRunning},
        {QStringLiteral("process_id"), capture.value(QStringLiteral("ffxiv_process_id"))},
        {QStringLiteral("region"), capture.value(QStringLiteral("region"))},
        {QStringLiteral("game_build"), capture.value(QStringLiteral("game_build"))},
        {QStringLiteral("instance_count"),
         static_cast<int>(capture.value(QStringLiteral("game_processes")).toArray().size())},
        {QStringLiteral("install_path_readable"), gameRunning}});
    status.insert(QStringLiteral("oodle_mode"), QStringLiteral("FfxivTcp"));
    status.insert(QStringLiteral("reads_game_executable"), true);
    // GetStatus.npcap exactly as CaptureWire.StatusExtras reports it, so the
    // 链路 panel's Npcap column reads the same fields offline as live.
    const CollectorSentence npcapGuidance = collectorSentence("capture.npcap.not_installed");
    status.insert(QStringLiteral("npcap"), QJsonObject{
        {QStringLiteral("status"), m_npcapMissing ? QStringLiteral("NOT_INSTALLED")
                                                  : QStringLiteral("READY")},
        {QStringLiteral("installed"), !m_npcapMissing},
        {QStringLiteral("version"), m_npcapMissing ? QJsonValue(QJsonValue::Null)
                                                   : QJsonValue(QStringLiteral("1.79"))},
        {QStringLiteral("winpcap_compatible"), !m_npcapMissing},
        {QStringLiteral("admin_only"), false},
        {QStringLiteral("process_elevated"), false},
        {QStringLiteral("install_hint"),
         m_npcapMissing ? QJsonValue(npcapGuidance.chinese) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("install_hint_ref"),
         m_npcapMissing ? QJsonValue(npcapGuidance.ref) : QJsonValue(QJsonValue::Null)}});

    // GetStatus.update as the Collector reports it. The check itself is the
    // Collector's; this backend never fetches anything, so the verdict is
    // whatever setUpdateAvailable() was told and the version is synthetic.
    // Both links name that synthetic version's own pages, which do not exist: the
    // Desktop accepts only this project's release paths, and a mock run must not
    // open the real latest release as if it were the 99.9.9 it announces.
    status.insert(QStringLiteral("update"), QJsonObject{
        {QStringLiteral("enabled"),
         captureSettings().value(QStringLiteral("update_check_enabled")).toBool(true)},
        {QStringLiteral("update_available"), m_updateAvailable},
        {QStringLiteral("latest_version"), m_updateAvailable
             ? QJsonValue(QStringLiteral("99.9.9")) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("release_url"), m_updateAvailable
             ? QJsonValue(QStringLiteral(
                   "https://github.com/Harendotes-Tang/MentorRouletteRecorder/releases/tag/v99.9.9"))
             : QJsonValue(QJsonValue::Null)},
        // Present exactly when latest_version is, named the way the Collector names it.
        {QStringLiteral("installer_url"), m_updateAvailable
             ? QJsonValue(QStringLiteral(
                   "https://github.com/Harendotes-Tang/MentorRouletteRecorder/releases/download/"
                   "v99.9.9/MentorRecorder-99.9.9-setup.exe"))
             : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("last_checked_at_utc"), isoUtc(m_now.addSecs(-3600))},
        {QStringLiteral("last_outcome"), QStringLiteral("OK")}});
    // update.download, always present from a Collector that knows 下载并安装
    // (MockBackendUpdate.cpp); an older one sends none.
    if (m_updateDownloadSupported) {
        QJsonObject update = status.value(QStringLiteral("update")).toObject();
        update.insert(QStringLiteral("download"), updateDownload());
        status.insert(QStringLiteral("update"), update);
    }

    // warning_refs parallels warnings; the mock's own line has no catalogue entry.
    QJsonArray warnings;
    QJsonArray warningRefs;
    warnings.append(QStringLiteral("这是 Phase 1 的模拟后端，数据不是真实记录。"));
    warningRefs.append(QJsonValue(QJsonValue::Null));
    if (m_npcapMissing) {
        // What the Collector warns with while Npcap is not ready (npcap.Guidance).
        warnings.append(npcapGuidance.chinese);
        warningRefs.append(npcapGuidance.ref);
    }
    status.insert(QStringLiteral("warnings"), warnings);
    status.insert(QStringLiteral("warning_refs"), warningRefs);
    return status;
}

QJsonObject MockBackend::currentRun() const
{
    QJsonObject payload;
    if (m_liveMode == LiveMode::None || !m_capturing || m_npcapMissing
        || unsupportedCaptureRegion()
        || captureSettings().value(QStringLiteral("candidate_validation_enabled")).toBool()) {
        payload.insert(QStringLiteral("state"), QStringLiteral("IDLE"));
        payload.insert(QStringLiteral("run"), QJsonValue(QJsonValue::Null));
        payload.insert(QStringLiteral("elapsed_ms"), QJsonValue(QJsonValue::Null));
        return payload;
    }

    const bool entered = m_liveMode == LiveMode::Entered;
    const QJsonObject run = liveRun(entered);
    payload.insert(QStringLiteral("state"),
                   entered ? QStringLiteral("ENTERED_DUTY")
                           : QStringLiteral("MENTOR_MATCHED"));
    payload.insert(QStringLiteral("run"), run);
    payload.insert(QStringLiteral("elapsed_ms"),
                   entered ? QJsonValue(static_cast<double>(
                                 fromIso(run.value(QStringLiteral("entered_at_utc"))).msecsTo(m_now)))
                           : QJsonValue(QJsonValue::Null));
    return payload;
}

QJsonObject MockBackend::liveRun(bool timelineEntered, bool atMatch) const
{
    const QDateTime matched =
        m_now.addSecs(timelineEntered ? -(14 * 60) : -95);
    const QDateTime enteredAt = matched.addSecs(71);
    const bool entered = timelineEntered && !atMatch;

    QJsonObject run;
    // Every run the mock finishes is stored, so the next one in flight is another run.
    run.insert(QStringLiteral("run_id"), mockUuid(m_liveRunSerial == 0
                                                      ? QStringLiteral("live-run")
                                                      : QStringLiteral("live-run-%1").arg(m_liveRunSerial)));
    run.insert(QStringLiteral("revision"), 1);
    run.insert(QStringLiteral("result"), QStringLiteral("UNKNOWN"));
    run.insert(QStringLiteral("source"), QStringLiteral("AUTO_NETWORK"));
    run.insert(QStringLiteral("region"), captureRegion());
    // Filed under the region's current character profile at match time.
    if (const CharacterProfileEntry *owner = currentProfile(captureRegion()))
        run.insert(QStringLiteral("profile_id"), owner->id);
    run.insert(QStringLiteral("mentor_roulette_id"), 9);
    run.insert(QStringLiteral("matched_at_utc"), isoUtc(matched));
    run.insert(QStringLiteral("entered_at_utc"),
               entered ? QJsonValue(isoUtc(enteredAt)) : QJsonValue(QJsonValue::Null));
    run.insert(QStringLiteral("ended_at_utc"), QJsonValue(QJsonValue::Null));
    run.insert(QStringLiteral("duration_ms"), QJsonValue(QJsonValue::Null));
    run.insert(QStringLiteral("content_id"), entered ? QJsonValue(17) : QJsonValue(QJsonValue::Null));
    const auto duty = entered ? DutyCatalog::shared()->lookup(17, captureRegion()) : QVariantMap{};
    run.insert(QStringLiteral("territory_id"), QJsonValue::fromVariant(duty.value(QStringLiteral("territory_id"))));
    // A Global client records the name its own (English) catalogue gives the duty.
    const QString globalName = captureRegion() == QLatin1String("GLOBAL")
        ? duty.value(QStringLiteral("duty_name")).toString() : QString();
    run.insert(QStringLiteral("duty_name"),
               entered ? QJsonValue(globalName.isEmpty() ? QStringLiteral("天狼星灯塔") : globalName)
                       : QJsonValue(QJsonValue::Null));
    run.insert(QStringLiteral("duty_category"),
               entered ? QJsonValue(QStringLiteral("四人迷宫"))
                       : QJsonValue(QJsonValue::Null));
    run.insert(QStringLiteral("job_id"), entered ? QJsonValue(24) : QJsonValue(QJsonValue::Null));
    run.insert(QStringLiteral("job_name"),
               entered ? QStringLiteral("白魔法师") : QStringLiteral("未知"));
    run.insert(QStringLiteral("role"),
               entered ? QStringLiteral("HEALER") : QStringLiteral("UNKNOWN"));
    run.insert(QStringLiteral("detection_confidence"), QStringLiteral("HIGH"));
    run.insert(QStringLiteral("contributes_to_goal"), true);
    run.insert(QStringLiteral("manually_created"), false);
    run.insert(QStringLiteral("manually_corrected"), false);
    run.insert(QStringLiteral("soft_deleted"), false);
    // $defs/Run requires it on every run, the one in flight included.
    run.insert(QStringLiteral("pending_review"), false);
    run.insert(QStringLiteral("reflection"), QJsonValue(QJsonValue::Null));
    run.insert(QStringLiteral("created_at_utc"), isoUtc(matched));
    run.insert(QStringLiteral("updated_at_utc"), isoUtc(m_now));
    return run;
}

// ---------------------------------------------------------------------------
// Mutations
// ---------------------------------------------------------------------------

int MockBackend::indexOfRun(const QString &runId) const
{
    for (int i = 0; i < m_runs.size(); ++i) {
        if (m_runs.at(i).toObject().value(QStringLiteral("run_id")).toString() == runId)
            return i;
    }
    return -1;
}

void MockBackend::stampReviewConfirmed(QJsonObject &run) const
{
    const QString runId = run.value(QStringLiteral("run_id")).toString();
    QList<QJsonObject> revisions;
    for (const auto &value : std::as_const(m_revisions)) {
        const QJsonObject revision = value.toObject();
        if (revision.value(QStringLiteral("run_id")).toString() == runId)
            revisions.append(revision);
    }
    // Wire.cs: sent on every Run, never true while the run is pending review.
    run.insert(QStringLiteral("review_confirmed"),
               !run.value(QStringLiteral("pending_review")).toBool(false) && reviewConfirmedBy(std::move(revisions)));
}

void MockBackend::stampAllReviewConfirmed()
{
    QHash<QString, QList<QJsonObject>> byRun;
    for (const auto &value : std::as_const(m_revisions)) {
        const QJsonObject revision = value.toObject();
        byRun[revision.value(QStringLiteral("run_id")).toString()].append(revision);
    }
    for (auto &&entry : m_runs) {
        QJsonObject run = entry.toObject();
        run.insert(QStringLiteral("review_confirmed"),
                   !run.value(QStringLiteral("pending_review")).toBool(false)
                       && reviewConfirmedBy(byRun.value(run.value(QStringLiteral("run_id")).toString())));
        entry = run;
    }
}

void MockBackend::touchRun(QJsonObject &run, const QString &changeKind,
                           const QString &reason, const QJsonArray &changes)
{
    const int revision = run.value(QStringLiteral("revision")).toInt() + 1;
    run.insert(QStringLiteral("revision"), revision);
    run.insert(QStringLiteral("updated_at_utc"), isoUtc(QDateTime::currentDateTimeUtc()));

    QJsonObject entry;
    entry.insert(QStringLiteral("revision_id"), ipc::newRequestId());
    entry.insert(QStringLiteral("run_id"), run.value(QStringLiteral("run_id")));
    entry.insert(QStringLiteral("revision"), revision);
    entry.insert(QStringLiteral("changed_at_utc"), isoUtc(QDateTime::currentDateTimeUtc()));
    entry.insert(QStringLiteral("change_kind"), changeKind);
    entry.insert(QStringLiteral("reason"), reason);
    entry.insert(QStringLiteral("actor"), QStringLiteral("USER"));
    entry.insert(QStringLiteral("changes"), changes);
    m_revisions.append(entry);
}

QJsonObject MockBackend::applyMutation(const QString &messageType,
                                       const QJsonObject &payload,
                                       QString *errorCode, QString *errorMessage,
                                       QJsonObject *errorDetails)
{
    const QString reason = payload.value(QStringLiteral("reason")).toString().trimmed();
    if (reason.isEmpty()) {
        refuseWith(errorCode, errorMessage, QStringLiteral("ERR_REASON_REQUIRED"), "mutation.reason_required");
        return {};
    }

    if (messageType == QLatin1String("UpdateAchievementBaseline")) {
        const QJsonValue requestedRegion = payload.value(QStringLiteral("region"));
        QString region = requestedRegion.toString(QStringLiteral("CN"));
        if ((!requestedRegion.isUndefined() && !requestedRegion.isString()) || !isRegion(region)) {
            *errorCode = QStringLiteral("ERR_BAD_REQUEST");
            *errorMessage = QStringLiteral("区服必须是 CN、TC、GLOBAL 或 UNKNOWN。");
            return {};
        }
        // A named profile wins over the region (the contract ignores region then); without
        // one the region's current profile is edited, created when the region has none.
        const QJsonValue requestedProfile = payload.value(QStringLiteral("profile_id"));
        int profileId = 0;
        if (!requestedProfile.isUndefined()) {
            const CharacterProfileEntry *named =
                requestedProfile.isDouble() ? findProfile(requestedProfile.toInt()) : nullptr;
            if (!named)
                return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_NOT_FOUND"), "profile.not_found");
            profileId = named->id;
            region = named->region;
        } else {
            profileId = ensureCurrentProfile(region);
        }
        AchievementSettings settings = findProfile(profileId)->settings;
        const int baseline = payload.value(QStringLiteral("baseline_completed_count"))
                                 .toInt(settings.baselineCompletedCount);
        const int goal = payload.value(QStringLiteral("goal_count")).toInt(settings.goalCount);
        // RunMutationService.UpdateAchievementBaseline refuses these, with its own
        // sentences, rather than storing something else than was asked.
        if (goal < 1) {
            refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "baseline.goal_at_least_one");
            return {};
        }
        if (baseline < 0) {
            refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "baseline.completed_negative");
            return {};
        }
        // RunMutationService.UpdateAchievementBaseline (audit 2026-10-03, S33-3): the same
        // goal and the same baseline change nothing, so nothing is written. The answer is
        // what is stored, under the history entry that stored it - a fresh id only when no
        // entry did - and, like the Collector, this backend announces nothing for it. A
        // change is announced as stale statistics (MessageDispatcher.UpdateBaseline).
        const bool changed = goal != settings.goalCount || baseline != settings.baselineCompletedCount;
        QString auditEventId = settings.auditEventId;
        if (changed) {
            // CS-7: only a changed baseline moves its effective time. The same count - a
            // goal-only edit - keeps the stored time, whatever the request says.
            if (baseline != settings.baselineCompletedCount) {
                const QDateTime requested =
                    fromIso(payload.value(QStringLiteral("baseline_effective_at")));
                settings.baselineEffectiveAt =
                    requested.isValid() ? requested.toUTC() : QDateTime::currentDateTimeUtc();
            }
            settings.goalCount = goal;
            settings.baselineCompletedCount = baseline;
            settings.updatedAt = QDateTime::currentDateTimeUtc();
            settings.auditEventId = ipc::newRequestId();
            auditEventId = settings.auditEventId;
        } else if (auditEventId.isEmpty()) {
            auditEventId = ipc::newRequestId();
        }
        if (changed) {
            findProfile(profileId)->settings = settings;
            emitStatsInvalidatedLater(QStringLiteral("成就基线已更新，统计需要重新查询。"));
        }
        QJsonObject result;
        result.insert(QStringLiteral("region"), region);
        result.insert(QStringLiteral("profile_id"), profileId);
        result.insert(QStringLiteral("goal_count"), settings.goalCount);
        result.insert(QStringLiteral("baseline_completed_count"), settings.baselineCompletedCount);
        result.insert(QStringLiteral("baseline_effective_at"), isoUtc(settings.baselineEffectiveAt));
        result.insert(QStringLiteral("updated_at_utc"), isoUtc(settings.updatedAt));
        result.insert(QStringLiteral("audit_event_id"), auditEventId);
        result.insert(QStringLiteral("idempotent_replay"), false);
        return result;
    }

    if (messageType == QLatin1String("CreateManualRun")) {
        // RequestParsers.CreateManualRun: the stored run is built from the request, so a key
        // the contract does not declare is refused rather than kept and echoed.
        static const QSet<QString> declared{
            QStringLiteral("content_id"), QStringLiteral("duty_name"), QStringLiteral("duty_category"),
            QStringLiteral("job_id"), QStringLiteral("matched_at_utc"), QStringLiteral("entered_at_utc"),
            QStringLiteral("ended_at_utc"), QStringLiteral("duration_ms"), QStringLiteral("result"),
            QStringLiteral("contributes_to_goal"), QStringLiteral("reason"), QStringLiteral("note"),
            QStringLiteral("joined_in_progress"), QStringLiteral("region"), QStringLiteral("profile_id")};
        for (auto it = payload.constBegin(); it != payload.constEnd(); ++it) {
            if (!declared.contains(it.key()))
                return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.unknown",
                                  {{QStringLiteral("field"), it.key()}});
        }
        const QJsonValue requestedRegion = payload.value(QStringLiteral("region"));
        const QString region = requestedRegion.toString(QStringLiteral("UNKNOWN"));
        if ((!requestedRegion.isUndefined() && !requestedRegion.isString()) || !isRegion(region)) {
            *errorCode = QStringLiteral("ERR_BAD_REQUEST");
            *errorMessage = QStringLiteral("区服必须是 CN、TC、GLOBAL 或 UNKNOWN。");
            return {};
        }
        const int owner = resolveProfileForNewRun(region, payload.value(QStringLiteral("profile_id")),
                                                  errorCode, errorMessage);
        if (owner == 0)
            return {};
        QJsonObject run = payload;
        run.insert(QStringLiteral("region"), region);
        run.insert(QStringLiteral("profile_id"), owner);
        run.remove(QStringLiteral("reason"));
        run.insert(QStringLiteral("run_id"), ipc::newRequestId());
        run.insert(QStringLiteral("revision"), 1);
        run.insert(QStringLiteral("source"), QStringLiteral("MANUAL"));
        run.insert(QStringLiteral("manually_created"), true);
        run.insert(QStringLiteral("manually_corrected"), false);
        run.insert(QStringLiteral("soft_deleted"), false);
        run.insert(QStringLiteral("detection_confidence"), QStringLiteral("NONE"));
        run.insert(QStringLiteral("reflection"), QJsonValue(QJsonValue::Null));
        run.insert(QStringLiteral("created_at_utc"), isoUtc(QDateTime::currentDateTimeUtc()));
        run.insert(QStringLiteral("updated_at_utc"), isoUtc(QDateTime::currentDateTimeUtc()));
        if (!run.contains(QStringLiteral("contributes_to_goal")))
            run.insert(QStringLiteral("contributes_to_goal"), true);
        if (!run.contains(QStringLiteral("joined_in_progress")))
            run.insert(QStringLiteral("joined_in_progress"), QJsonValue(QJsonValue::Null));
        // RunMutationService.CreateManualRun (review DT4-X4): the duty catalogue
        // supplies the zone, and the duty's name and category the request left out;
        // the job catalogue the job's name and role. An omitted duration is derived
        // from the two times - an explicit null stays unknown - and
        // RunMutationRules.ValidateFinalValue refuses a record that cannot exist
        // before anything is stored.
        const QVariantMap duty =
            DutyCatalog::shared()->lookup(run.value(QStringLiteral("content_id")).toVariant(), region);
        const QVariant territory = duty.value(QStringLiteral("territory_id"));
        run.insert(QStringLiteral("territory_id"), territory.isValid()
                                                       ? QJsonValue(territory.toLongLong())
                                                       : QJsonValue(QJsonValue::Null));
        for (const auto *field : {"duty_name", "duty_category"}) {
            const QString key = QString::fromLatin1(field);
            if (!run.value(key).isString())
                run.insert(key, QJsonValue::fromVariant(duty.value(key)));
        }
        const JobCatalog jobs;
        const QVariant jobId = run.value(QStringLiteral("job_id")).toVariant();
        run.insert(QStringLiteral("job_name"), jobs.jobName(jobId));
        run.insert(QStringLiteral("role"), jobs.role(jobId));
        if (!run.contains(QStringLiteral("duration_ms"))) {
            const QDateTime enteredAt = fromIso(run.value(QStringLiteral("entered_at_utc")));
            const QDateTime endedAt = fromIso(run.value(QStringLiteral("ended_at_utc")));
            run.insert(QStringLiteral("duration_ms"),
                       enteredAt.isValid() && endedAt.isValid()
                           ? QJsonValue(static_cast<double>(enteredAt.msecsTo(endedAt)))
                           : QJsonValue(QJsonValue::Null));
        }
        if (QString code; const char *key = finalValueRefusal(run, &code))
            return refuseWith(errorCode, errorMessage, code, key);
        run.insert(QStringLiteral("review_confirmed"), false); // a creation confirms nothing
        m_runs.append(run);

        QJsonObject revision;
        revision.insert(QStringLiteral("revision_id"), ipc::newRequestId());
        revision.insert(QStringLiteral("run_id"), run.value(QStringLiteral("run_id")));
        revision.insert(QStringLiteral("revision"), 1);
        revision.insert(QStringLiteral("changed_at_utc"),
                        run.value(QStringLiteral("created_at_utc")));
        revision.insert(QStringLiteral("change_kind"), QStringLiteral("CREATE_MANUAL"));
        revision.insert(QStringLiteral("reason"), reason);
        revision.insert(QStringLiteral("actor"), QStringLiteral("USER"));
        revision.insert(QStringLiteral("changes"), manualCreationChanges(run));
        m_revisions.append(revision);

        QJsonObject result;
        result.insert(QStringLiteral("run_id"), run.value(QStringLiteral("run_id")));
        result.insert(QStringLiteral("revision"), 1);
        result.insert(QStringLiteral("audit_event_id"), ipc::newRequestId());
        result.insert(QStringLiteral("idempotent_replay"), false);
        result.insert(QStringLiteral("run"), run);
        return result;
    }

    const QString runId = payload.value(QStringLiteral("run_id")).toString();
    const int index = indexOfRun(runId);
    if (index < 0) {
        refuseWith(errorCode, errorMessage, QStringLiteral("ERR_NOT_FOUND"), "history.run_not_found");
        return {};
    }

    QJsonObject run = m_runs.at(index).toObject();
    const int expected = payload.value(QStringLiteral("expected_revision")).toInt(-1);
    if (expected >= 0 && expected != run.value(QStringLiteral("revision")).toInt()) {
        refuseWith(errorCode, errorMessage, QStringLiteral("ERR_REVISION_CONFLICT"), "mutation.revision_conflict");
        return {};
    }

    if (messageType == QLatin1String("SoftDeleteRun")) {
        if (isSoftDeleted(run)) {
            refuseWith(errorCode, errorMessage, QStringLiteral("ERR_ALREADY_DELETED"), "mutation.already_deleted");
            return {};
        }
        run.insert(QStringLiteral("soft_deleted"), true);
        run.insert(QStringLiteral("deleted_at_utc"), isoUtc(QDateTime::currentDateTimeUtc()));
        QJsonArray changes{changeEntry(QStringLiteral("soft_deleted"), false, true)};
        // RunMutationService.SoftDeleteRun commits with clearPendingReview: a deleted
        // run leaves the review list, and its revision records that as well.
        if (run.value(QStringLiteral("pending_review")).toBool(false)) {
            run.insert(QStringLiteral("pending_review"), false);
            changes.append(changeEntry(QStringLiteral("pending_review"), true, false));
        }
        touchRun(run, QStringLiteral("SOFT_DELETE"), reason, changes);
    } else if (messageType == QLatin1String("RestoreRun")) {
        if (!isSoftDeleted(run)) {
            refuseWith(errorCode, errorMessage, QStringLiteral("ERR_NOT_DELETED"), "mutation.not_deleted");
            return {};
        }
        run.insert(QStringLiteral("soft_deleted"), false);
        run.insert(QStringLiteral("deleted_at_utc"), QJsonValue(QJsonValue::Null));
        QJsonArray changes{changeEntry(QStringLiteral("soft_deleted"), true, false)};
        // A restore puts back the 待复核 the deletion cleared, taken from the deletion's own
        // revision: nobody answered it (audit 2026-11-26 K3-1).
        QJsonArray deletionChanges;
        for (const auto &value : std::as_const(m_revisions)) {
            const QJsonObject entry = value.toObject();
            if (entry.value(QStringLiteral("run_id")).toString() == runId
                && entry.value(QStringLiteral("change_kind")).toString() == QLatin1String("SOFT_DELETE"))
                deletionChanges = entry.value(QStringLiteral("changes")).toArray();
        }
        const bool deletionClearedReview = std::ranges::any_of(deletionChanges, [](const auto &value) {
            const QJsonObject change = value.toObject();
            return change.value(QStringLiteral("field")).toString() == QLatin1String("pending_review")
                   && change.value(QStringLiteral("old_value")).toBool(false);
        });
        if (deletionClearedReview && !run.value(QStringLiteral("pending_review")).toBool(false)) {
            run.insert(QStringLiteral("pending_review"), true);
            changes.append(changeEntry(QStringLiteral("pending_review"), false, true));
        }
        touchRun(run, QStringLiteral("RESTORE"), reason, changes);
    } else if (messageType == QLatin1String("CorrectRun")) {
        const QJsonObject changes = payload.value(QStringLiteral("changes")).toObject();
        // $defs/CorrectRunRequest.changes is additionalProperties: false, and the
        // Collector enforces exactly this list (RunFields.Correctable, and region_assignment
        // beside them, RequestParsers.Changes).
        // pending_review is an acknowledgement and accepts only false.
        static const QSet<QString> correctable{
            QStringLiteral("content_id"),      QStringLiteral("duty_name"),
            QStringLiteral("duty_category"),   QStringLiteral("job_id"),
            QStringLiteral("matched_at_utc"),  QStringLiteral("entered_at_utc"),
            QStringLiteral("ended_at_utc"),    QStringLiteral("duration_ms"),
            QStringLiteral("result"),          QStringLiteral("contributes_to_goal"),
            QStringLiteral("note"),            QStringLiteral("pending_review"),
            QStringLiteral("joined_in_progress"), QStringLiteral("region_assignment")};
        const QString reviewKey = QStringLiteral("pending_review");
        const bool explicitAcknowledgement = changes.contains(reviewKey);
        if (explicitAcknowledgement
            && (!changes.value(reviewKey).isBool() || changes.value(reviewKey).toBool())) {
            refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "mutation.pending_review_only_false");
            return {};
        }
        // RequestParsers.RunChangeSet: result and contributes_to_goal cannot be cleared (audit
        // 2026-10-20 G-4), result must be a declared token, and the switches must be booleans.
        const QString resultKey = QStringLiteral("result");
        if (changes.contains(resultKey)) {
            static const QStringList results{QStringLiteral("COMPLETED"), QStringLiteral("LEFT_OR_ABANDONED"),
                                             QStringLiteral("CANCELLED_BEFORE_ENTRY"), QStringLiteral("DISCONNECTED"),
                                             QStringLiteral("INTERRUPTED"), QStringLiteral("UNKNOWN")};
            const QJsonValue value = changes.value(resultKey);
            if (!value.isNull() && !value.isString())
                return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.not_string",
                                  {{QStringLiteral("field"), resultKey}});
            if (!results.contains(value.toString()))
                return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.not_one_of",
                                  {{QStringLiteral("field"), resultKey},
                                   {QStringLiteral("choices"), results.join(QStringLiteral(" / "))}});
        }
        for (const QString &key : {QStringLiteral("contributes_to_goal"), QStringLiteral("joined_in_progress")}) {
            const QJsonValue value = changes.value(key);
            const bool nullAllowed = key == QLatin1String("joined_in_progress");
            if (changes.contains(key) && !value.isBool() && !(nullAllowed && value.isNull()))
                return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.not_boolean",
                                  {{QStringLiteral("field"), key}});
        }
        // RequestParsers.CorrectRun / RunMutationService.CorrectRun: region_assignment moves one
        // finished automatic record to a character of another region (audit 2026-12-06, L1-2). It
        // is an object of the four declared keys, and never travels with a duty edit: the duty is
        // corrected in the target region's catalogue afterwards.
        const QString assignmentKey = QStringLiteral("region_assignment");
        const bool assigning = changes.contains(assignmentKey);
        const QJsonObject assignment = changes.value(assignmentKey).toObject();
        if (assigning) {
            if (!changes.value(assignmentKey).isObject())
                return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.missing",
                                  {{QStringLiteral("field"), assignmentKey}});
            static const QStringList assignmentFields{QStringLiteral("region"), QStringLiteral("profile_id"),
                                                      QStringLiteral("expected_baseline"),
                                                      QStringLiteral("baseline_overlap")};
            for (auto it = assignment.constBegin(); it != assignment.constEnd(); ++it) {
                if (!assignmentFields.contains(it.key()))
                    return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.unknown",
                                      {{QStringLiteral("field"), it.key()}});
            }
            for (const QString &field : assignmentFields) {
                const QJsonValue value = assignment.value(field);
                if (field == QLatin1String("region") ? !value.isString() : !value.isDouble())
                    return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.missing",
                                      {{QStringLiteral("field"), field}});
            }
            if (changes.contains(QStringLiteral("content_id")) || changes.contains(QStringLiteral("duty_name"))
                || changes.contains(QStringLiteral("duty_category")))
                return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"),
                                  "mutation.automatic_region.duty_separate");
        }
        const bool acknowledgesReview = changes.contains(QStringLiteral("result"))
                                        || explicitAcknowledgement;
        QJsonArray applied;
        for (auto it = changes.constBegin(); it != changes.constEnd(); ++it) {
            if (!correctable.contains(it.key()))
                return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.unknown",
                                  {{QStringLiteral("field"), it.key()}});
            if (it.key() == reviewKey || it.key() == assignmentKey)
                continue; // Recorded below: the acknowledgement once, the assignment as region and profile_id.
            const QJsonValue oldValue = run.value(it.key());
            if (oldValue == it.value())
                continue;
            applied.append(changeEntry(it.key(), oldValue, it.value()));
            run.insert(it.key(), it.value());
        }
        const auto derive = [&](const QString &key, const QJsonValue &value) {
            if (run.value(key) != value) {
                applied.append(changeEntry(key, run.value(key), value));
                run.insert(key, value);
            }
        };
        if (changes.contains(QStringLiteral("job_id"))) {
            const JobCatalog jobs;
            const QVariant jobId = changes.value(QStringLiteral("job_id")).toVariant();
            derive(QStringLiteral("job_name"), jobs.jobName(jobId));
            derive(QStringLiteral("role"), jobs.role(jobId));
        }
        if (changes.contains(QStringLiteral("content_id"))) {
            const QJsonValue contentId = changes.value(QStringLiteral("content_id"));
            const auto duty = DutyCatalog::shared()->lookup(contentId.toVariant(), runRegion(run));
            // RunMutationService.ApplyChangeSet: the duty comes from the run's own region's
            // catalogue and the zone moves with it; a duty the catalogue does not know keeps
            // the zone that was observed, and an explicit null (未知副本) clears it (OG-1).
            const QVariant territory = duty.value(QStringLiteral("territory_id"));
            if (contentId.isNull())
                derive(QStringLiteral("territory_id"), QJsonValue(QJsonValue::Null));
            else if (territory.isValid())
                derive(QStringLiteral("territory_id"), QJsonValue(territory.toLongLong()));
            for (const auto *field : {"duty_name", "duty_category"}) {
                const QString key = QString::fromLatin1(field);
                if (!changes.contains(key))
                    derive(key, QJsonValue::fromVariant(duty.value(key)));
            }
        }
        // RunMutationRules.ValidateFinalValue: a moved end point re-derives the
        // duration unless the request names one, and the corrected record as a
        // whole must be one that can exist (review OJ-6).
        const QJsonObject before = m_runs.at(index).toObject();
        const bool endpointsMoved =
            run.value(QStringLiteral("entered_at_utc")) != before.value(QStringLiteral("entered_at_utc"))
            || run.value(QStringLiteral("ended_at_utc")) != before.value(QStringLiteral("ended_at_utc"));
        if (endpointsMoved && !changes.contains(QStringLiteral("duration_ms"))) {
            const QDateTime enteredAt = fromIso(run.value(QStringLiteral("entered_at_utc")));
            const QDateTime endedAt = fromIso(run.value(QStringLiteral("ended_at_utc")));
            derive(QStringLiteral("duration_ms"),
                   enteredAt.isValid() && endedAt.isValid()
                       ? QJsonValue(static_cast<double>(enteredAt.msecsTo(endedAt)))
                       : QJsonValue(QJsonValue::Null));
        }
        if (QString code; const char *key = finalValueRefusal(run, &code))
            return refuseWith(errorCode, errorMessage, code, key);
        CharacterProfileEntry *assignedProfile = nullptr;
        if (assigning) {
            assignedProfile = assignAutomaticRunRegion(before, run, assignment, applied, errorCode, errorMessage,
                                                       errorDetails);
            if (!assignedProfile)
                return {};
        }
        // A note/job/time edit does not decide the outcome. Supplying the same
        // result still acknowledges a pending record and produces an audit row.
        if (acknowledgesReview && run.value(reviewKey).toBool(false)) {
            applied.append(changeEntry(reviewKey, true, false));
            run.insert(reviewKey, false);
        }
        if (applied.isEmpty()) {
            refuseWith(errorCode, errorMessage, QStringLiteral("ERR_NO_CHANGES"), "mutation.no_changes");
            return {};
        }
        // RunMutationService.CorrectRun (OG-4): nor may a correction put an automatic run into
        // the shape of one still in flight - left out of every statistic and the review list,
        // and never closed again. The run the state machine is still following has that shape
        // already and may be corrected as before (CS5-X2).
        if (readsAsInFlight(run) && !readsAsInFlight(before))
            return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"),
                              "mutation.unknown_needs_end");
        // RunMutationService.FinishAutomaticRegionCorrection checks the baseline last, inside the
        // same transaction as the commit, so a refusal there leaves the record as it was.
        if (assignedProfile
            && !automaticRegionBaselineAccepted(*assignedProfile, assignment, run, errorCode, errorMessage))
            return {};
        // RunMutationService.CorrectRun: only a correction that overrules the record marks
        // the run, and once marked it stays marked; the revision records the change.
        if (overrulesTheRecord(before.value(reviewKey).toBool(false), recognisedTheRegion(before), applied)
            && !run.value(QStringLiteral("manually_corrected")).toBool(false)) {
            applied.append(changeEntry(QStringLiteral("manually_corrected"), false, true));
            run.insert(QStringLiteral("manually_corrected"), true);
        }
        touchRun(run, QStringLiteral("CORRECT"), reason, applied);
        // RunMutationService.FinishAutomaticRegionCorrection: the overlap the player confirmed
        // leaves the target's baseline, and the record no longer belongs to the character it
        // was recorded for, so no identity counts it.
        if (assignedProfile) {
            assignedProfile->settings.baselineCompletedCount -=
                assignment.value(QStringLiteral("baseline_overlap")).toInt();
            forgetIdentityStamps({runId});
        }
    } else if (messageType == QLatin1String("UndoRevision")) {
        // Replay the newest revision's old_value as a *new* revision.
        // run_revisions stays append-only; nothing is ever deleted.
        // RunMutationService.UndoRevision: revision 1 is the record's creation.
        const int newest = run.value(QStringLiteral("revision")).toInt();
        if (newest <= 1)
            return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_UNDO_NOT_ALLOWED"), "mutation.undo.creation");
        QJsonObject target;
        for (const auto &value : std::as_const(m_revisions)) {
            const QJsonObject entry = value.toObject();
            if (entry.value(QStringLiteral("run_id")).toString() == runId
                && entry.value(QStringLiteral("revision")).toInt() == newest) {
                target = entry;
            }
        }
        if (target.isEmpty()) {
            refuseWith(errorCode, errorMessage, QStringLiteral("ERR_NOT_FOUND"), "history.run_not_found");
            return {};
        }

        QJsonArray applied;
        const QJsonArray targetChanges = target.value(QStringLiteral("changes")).toArray();
        for (const auto &value : targetChanges) {
            const QJsonObject change = value.toObject();
            const QString field = change.value(QStringLiteral("field")).toString();
            // manually_corrected is provenance: RunMutationService.Commit keeps it set
            // through an undo, so the undone correction's mark stays.
            if (field.isEmpty() || field == QLatin1String("manually_corrected"))
                continue;
            // RunMutationService.UndoRevision: a region move also changed the target's
            // baseline and is taken back by another move, never record by record; an
            // automatic record's by another correction of its region.
            if (field == QLatin1String("region"))
                return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_UNDO_NOT_ALLOWED"),
                                  run.value(QStringLiteral("source")).toString() == QLatin1String("AUTO_NETWORK")
                                      ? "mutation.undo.automatic_region" : "mutation.undo.region_migration");
            QJsonValue restored = change.value(QStringLiteral("old_value"));
            // A profile removed since, or one of another region: the run goes to nobody.
            if (field == QLatin1String("profile_id") && restored.isDouble()) {
                const CharacterProfileEntry *owner = findProfile(restored.toInt());
                if (!owner || owner->region != runRegion(run))
                    restored = QJsonValue(QJsonValue::Null);
            }
            applied.append(changeEntry(field, run.value(field), restored));
            run.insert(field, restored);
        }
        // The SYSTEM revision that closed an unfinished run cannot be taken back into the
        // shape it closed: no statistic would count the run, and no restart closes it again.
        if (target.value(QStringLiteral("actor")).toString() == QLatin1String("SYSTEM")
            && isUnsettledShape(run)) {
            return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_UNDO_NOT_ALLOWED"),
                              "mutation.undo.system_settlement");
        }
        // RunMutationRules.ValidateFinalValue: the restored run as a whole must be one
        // that can exist, whatever it was before.
        if (QString code; const char *key = finalValueRefusal(run, &code))
            return refuseWith(errorCode, errorMessage, code, key);
        if (applied.isEmpty()) {
            // RunMutationService.UndoRevision answers with the same sentence as a correction
            // that changes nothing.
            refuseWith(errorCode, errorMessage, QStringLiteral("ERR_NO_CHANGES"), "mutation.no_changes");
            return {};
        }
        // RunMutationService.UndoRevision commits an ordinary correction: the
        // contract's change_kind has no UNDO (review OJ-6). 已确认 tells it by its shape.
        touchRun(run, QStringLiteral("CORRECT"), reason, applied);
    } else {
        *errorCode = QStringLiteral("ERR_BAD_REQUEST");
        *errorMessage = QStringLiteral("不支持的消息类型：") + messageType;
        return {};
    }

    // 已确认 from the revisions, the new one included (re-review RB-1 / RD-5).
    stampReviewConfirmed(run);
    m_runs.replace(index, run);

    QJsonObject result;
    result.insert(QStringLiteral("run_id"), runId);
    result.insert(QStringLiteral("revision"), run.value(QStringLiteral("revision")));
    result.insert(QStringLiteral("audit_event_id"), ipc::newRequestId());
    result.insert(QStringLiteral("idempotent_replay"), false);
    result.insert(QStringLiteral("run"), run);
    return result;
}

// ---------------------------------------------------------------------------
// 导入本人记录 · PreviewRunImport / CommitRunImport
//
// A deliberately small RunImportService. It reads the canonical candidate fields -
// what a recognised screenshot, a JSON file and every 重新校验 carry - resolves the
// duty and the job through the catalogues, classifies the batch against this
// dataset, hands it out whole or in frozen pages and commits it once under a
// receipt. Every refusal and warning is the Collector's catalogue sentence. The
// tables, workbooks and backups RunImportSourceParser reads are not parsed here.
// ---------------------------------------------------------------------------

namespace {

constexpr int kMaxImportRows = 5000;

void appendSentence(QJsonArray &texts, QJsonArray &refs, const char *key, const QVariantMap &args = {})
{
    const QVariantMap ref = collector_text::textRef(key, args);
    texts.append(collector_text::chinese(ref));
    refs.append(QJsonObject::fromVariantMap(ref));
}

QJsonValue textOrNull(const QString &text)
{
    return text.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(text);
}

bool hasExplicitZone(const QString &text)
{
    static const QRegularExpression zone(QStringLiteral("(?:Z|[+-]\\d{2}:\\d{2})$"));
    return zone.match(text).hasMatch();
}

/// RunImportCandidateNormalizer.TryCalendarDay: a whole day and nothing else.
QDate calendarDay(const QString &text)
{
    for (const char *format : {"yyyy-MM-dd", "yyyy/M/d", "yyyy.M.d"}) {
        const QDate day = QDate::fromString(text, QLatin1String(format));
        if (day.isValid())
            return day;
    }
    return {};
}

/// Reads one candidate row the way RunImportCandidateNormalizer does and keeps the first
/// value it has to refuse: the Collector stops the row at that one.
class ImportRowReader
{
public:
    explicit ImportRowReader(QJsonObject row) : m_row(std::move(row)) {}

    bool failed() const { return m_key != nullptr; }
    const char *key() const { return m_key; }
    QVariantMap args() const { return m_args; }
    void refuse(const char *key, const QVariantMap &args = {})
    {
        if (!m_key) {
            m_key = key;
            m_args = args;
        }
    }

    /// A scalar as trimmed text; empty when absent, null or blank.
    QString text(const QString &field, int max, bool trim = true)
    {
        const QJsonValue value = m_row.value(field);
        QString text;
        if (value.isString()) {
            text = trim ? value.toString().trimmed() : value.toString();
        } else if (value.isBool()) {
            text = value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
        } else if (value.isDouble()) {
            text = QString::number(value.toDouble(), 'g', 17);
        } else if (value.isObject() || value.isArray()) {
            refuse("import.row.field_not_scalar", {{QStringLiteral("field"), field}});
            return {};
        }
        if (text.size() > max) {
            refuse("import.row.field_too_long", {{QStringLiteral("field"), field}, {QStringLiteral("max"), max}});
            return {};
        }
        return text;
    }

    /// A non-negative whole number, or -1 when absent.
    qint64 count(const QString &field, qint64 max = std::numeric_limits<int>::max())
    {
        static const QRegularExpression digits(QStringLiteral("^[0-9]+$"));
        const QString value = text(field, 100);
        if (value.isEmpty())
            return -1;
        bool ok = false;
        const qint64 number = value.toLongLong(&ok);
        if (!digits.match(value).hasMatch() || !ok || number > max) {
            refuse("import.row.field_not_count", {{QStringLiteral("field"), field}});
            return -1;
        }
        return number;
    }

    /// true / false (or 1 / 0, 是 / 否), null when absent.
    QJsonValue flag(const QString &field)
    {
        const QString value = text(field, 20).toLower();
        if (value.isEmpty())
            return {QJsonValue::Null};
        if (value == QLatin1String("true") || value == QLatin1String("1") || value == QStringLiteral("是"))
            return true;
        if (value == QLatin1String("false") || value == QLatin1String("0") || value == QStringLiteral("否"))
            return false;
        refuse("import.row.field_not_flag", {{QStringLiteral("field"), field}});
        return {QJsonValue::Null};
    }

    /// Historical labels apply only to joined_in_progress; blank stays unknown.
    QJsonValue entryMode()
    {
        const QString value = text(QStringLiteral("joined_in_progress"), 20);
        if (value == QStringLiteral("正常") || value == QStringLiteral("开局进入"))
            return false;
        if (value == QStringLiteral("中途") || value == QStringLiteral("中途加入"))
            return true;
        return flag(QStringLiteral("joined_in_progress"));
    }

    /// RunImportCandidateNormalizer.ParseTime: an instant as UTC text, null when absent. A
    /// time with an offset must carry its whole date; one without is read in \a zone.
    QJsonValue time(const QString &field, const char *name, const QString &zone)
    {
        QJsonValue none(QJsonValue::Null);
        const QString value = text(field, 100);
        if (value.isEmpty())
            return none;
        const QVariantMap which{{QStringLiteral("field"), collector_text::textRef(name)}};
        static const QRegularExpression clock(QStringLiteral("\\d{1,2}:\\d{2}"));
        static const QRegularExpression fullDate(QStringLiteral("^\\d{4}[-/]\\d{1,2}[-/]\\d{1,2}(?:T|\\s)"));
        if (!clock.match(value).hasMatch()) {
            refuse("import.row.time_date_only", which);
            return none;
        }
        if (hasExplicitZone(value)) {
            if (!fullDate.match(value).hasMatch()) {
                refuse("import.row.time_date_missing", which);
                return none;
            }
            QDateTime parsed = QDateTime::fromString(value, Qt::ISODateWithMs);
            if (!parsed.isValid())
                parsed = QDateTime::fromString(QString(value).replace(QLatin1Char(' '), QLatin1Char('T')), Qt::ISODateWithMs);
            if (parsed.isValid())
                return isoUtc(parsed);
        }
        QDateTime local;
        for (const char *format : {"yyyy-MM-dd HH:mm:ss", "yyyy-MM-dd HH:mm", "yyyy/M/d H:mm:ss", "yyyy/M/d H:mm",
                                   "yyyy-MM-dd'T'HH:mm:ss", "yyyy-MM-dd'T'HH:mm:ss.zzz", "yyyy-MM-dd'T'HH:mm"}) {
            local = QDateTime::fromString(value, QLatin1String(format));
            if (local.isValid())
                break;
        }
        if (!local.isValid()) {
            refuse("import.row.time_unrecognized", which);
            return none;
        }
        static const QRegularExpression offset(QStringLiteral("^([+-])(\\d{2}):(\\d{2})$"));
        const QRegularExpressionMatch fixed = offset.match(zone);
        const QTimeZone timeZone = fixed.hasMatch()
            ? QTimeZone::fromSecondsAheadOfUtc((fixed.captured(1) == QLatin1String("-") ? -1 : 1)
                                               * ((fixed.captured(2).toInt() * 3600) + (fixed.captured(3).toInt() * 60)))
            : QTimeZone(zone.toUtf8());
        if (zone.isEmpty() || !timeZone.isValid()) {
            refuse("import.row.time_zone_missing", which);
            return none;
        }
        local.setTimeZone(timeZone);
        return isoUtc(local);
    }

private:
    QJsonObject m_row;
    const char *m_key = nullptr;
    QVariantMap m_args;
};

/// One normalised candidate: what the preview hands back, and the run it would save.
struct ImportRow
{
    QJsonObject candidate;
    QJsonObject run; // empty when the row cannot be imported
    bool stable = false; // the source named the run_id
    QSet<QString> compared; // the facts the source provided
    QString fingerprint;
    QString prePreferredFingerprint;
    QJsonArray errors, errorRefs, warnings, warningRefs;
};

/// RunImportCandidateNormalizer.FactValues: the personal facts a source can state.
QJsonObject importFacts(const QJsonObject &run)
{
    const QJsonObject metadata = run.value(QStringLiteral("import_metadata")).toObject();
    const QJsonObject reflection = run.value(QStringLiteral("reflection")).toObject();
    const auto value = [](const QJsonObject &object, const char *key) {
        const QJsonValue stored = object.value(QLatin1String(key));
        return stored.isUndefined() ? QJsonValue(QJsonValue::Null) : stored;
    };
    QJsonObject facts;
    for (const char *key : {"region", "content_id", "mentor_roulette_id", "territory_id", "duty_name",
                            "duty_category", "job_id", "matched_at_utc", "entered_at_utc", "ended_at_utc",
                            "duration_ms", "result", "contributes_to_goal", "soft_deleted", "note"})
        facts.insert(QLatin1String(key), value(run, key));
    facts.insert(QStringLiteral("job_name"), run.value(QStringLiteral("job_name")).isString()
                                                 ? run.value(QStringLiteral("job_name"))
                                                 : QJsonValue(QStringLiteral("未知")));
    facts.insert(QStringLiteral("reflection_text"), value(reflection, "text"));
    facts.insert(QStringLiteral("reflection_mood"), value(reflection, "mood"));
    facts.insert(QStringLiteral("source_recorded_at"), value(metadata, "source_recorded_at"));
    facts.insert(QStringLiteral("source_recorded_at_utc"), value(metadata, "source_recorded_at_utc"));
    // Only when the source said how the duty was entered, as the Collector keeps it.
    if (run.value(QStringLiteral("joined_in_progress")).isBool())
        facts.insert(QStringLiteral("joined_in_progress"), run.value(QStringLiteral("joined_in_progress")));
    return facts;
}

QString sha256Hex(const QString &text)
{
    return QString::fromLatin1(QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256).toHex());
}

/// RunImportCandidateNormalizer.CanonicalValues: a source row's own values in a fixed form
/// for its identity - fields in ordinal order (a QJsonObject keeps its keys so), text
/// trimmed, empty cells left out - so a column added empty or moved does not change who
/// the row is.
QString canonicalImportValues(const QJsonObject &row)
{
    QJsonObject canonical;
    for (auto it = row.constBegin(); it != row.constEnd(); ++it) {
        const QJsonValue value = it.value();
        if (value.isNull() || value.isUndefined())
            continue;
        if (value.isString()) {
            const QString text = value.toString().trimmed();
            if (!text.isEmpty())
                canonical.insert(it.key(), text);
        } else {
            canonical.insert(it.key(), value);
        }
    }
    return QString::fromUtf8(QJsonDocument(canonical).toJson(QJsonDocument::Compact));
}

/// RunImportCandidateNormalizer.SourceDay: the calendar day a source text begins with
/// (yyyy-M-d, yyyy/M/d or yyyy.M.d, alone or before its clock) as yyyy-MM-dd - the day as
/// the source wrote it, in no particular zone. Empty otherwise.
QString sourceDay(const QJsonValue &text)
{
    static const QRegularExpression day(QStringLiteral("^(\\d{4})[-/.](\\d{1,2})[-/.](\\d{1,2})(?:$|[T\\s])"));
    const QRegularExpressionMatch match = day.match(text.toString());
    if (!match.hasMatch())
        return {};
    return QStringLiteral("%1-%2-%3")
        .arg(match.captured(1).toInt(), 4, 10, QLatin1Char('0'))
        .arg(match.captured(2).toInt(), 2, 10, QLatin1Char('0'))
        .arg(match.captured(3).toInt(), 2, 10, QLatin1Char('0'));
}

/// RunImportService.TwinKey: what makes two rows of one batch the same record - the duty,
/// the same clock time (game entry or source time) and the same reflection text. Empty
/// without a clock time: one day can hold several runs of a duty.
QString importTwinKey(const QJsonObject &run)
{
    const QJsonValue entered = run.value(QStringLiteral("entered_at_utc"));
    const QJsonValue sourceUtc =
        run.value(QStringLiteral("import_metadata")).toObject().value(QStringLiteral("source_recorded_at_utc"));
    if (!entered.isString() && !sourceUtc.isString())
        return {};
    const QJsonValue content = run.value(QStringLiteral("content_id"));
    const QJsonValue text = run.value(QStringLiteral("reflection")).toObject().value(QStringLiteral("text"));
    const QJsonArray key{runRegion(run), content.isDouble() ? QStringLiteral("content:") + QString::number(static_cast<qint64>(content.toDouble()))
                                            : QStringLiteral("name:") + run.value(QStringLiteral("duty_name")).toString(),
                         entered.isString() ? entered : QJsonValue(QJsonValue::Null),
                         sourceUtc.isString() ? sourceUtc : QJsonValue(QJsonValue::Null),
                         text.isString() ? text : QJsonValue(QJsonValue::Null)};
    return QString::fromUtf8(QJsonDocument(key).toJson(QJsonDocument::Compact));
}

/// RunImportCandidateNormalizer.Normalize, for the canonical candidate fields.
ImportRow normalizeImportRow(const QJsonObject &row, const QString &kind, const QJsonValue &sourceName,
                             const QString &zone, const QString &now, const JobCatalog &jobs)
{
    ImportRow out;
    out.candidate = row;
    const QStringList rowKeys = row.keys();
    for (const QString &key : rowKeys)
        out.compared.insert(key);
    if (row.value(QStringLiteral("reflection")).isObject())
        out.compared.unite({QStringLiteral("reflection_text"), QStringLiteral("reflection_mood")});
    if (row.value(QStringLiteral("import_metadata")).isObject())
        out.compared.insert(QStringLiteral("source_recorded_at_utc"));
    if (row.contains(QStringLiteral("source_recorded_at")))
        out.compared.insert(QStringLiteral("source_recorded_at_utc"));

    ImportRowReader read(row);
    static const QRegularExpression uuid(
        QStringLiteral("^[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}$"));
    const QString originalId = read.text(QStringLiteral("run_id"), 64);
    out.stable = !originalId.isEmpty();
    if (out.stable && !uuid.match(originalId).hasMatch())
        read.refuse("import.row.run_id_invalid");
    const QString runId = out.stable ? originalId.toLower() : QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString recordSourceName = read.text(QStringLiteral("source_name"), 500);
    const QJsonObject importedMetadata = row.value(QStringLiteral("import_metadata")).toObject();
    ImportRowReader stored(importedMetadata);
    if (recordSourceName.isEmpty())
        recordSourceName = stored.text(QStringLiteral("source_name"), 500);
    if (recordSourceName.isEmpty())
        recordSourceName = sourceName.toString();

    // The source's own time is provenance, never a game time.
    const QString storedSource = stored.text(QStringLiteral("source_recorded_at"), 200);
    const QString sourceRecorded = row.contains(QStringLiteral("source_recorded_at"))
        ? read.text(QStringLiteral("source_recorded_at"), 200) : storedSource;
    const bool clearedSource = sourceRecorded.isEmpty() && !storedSource.isEmpty();
    const QString storedUtc = stored.text(QStringLiteral("source_recorded_at_utc"), 100);
    QString sourceUtcText;
    if (!clearedSource) {
        sourceUtcText = row.contains(QStringLiteral("source_recorded_at_utc"))
            ? read.text(QStringLiteral("source_recorded_at_utc"), 100) : storedUtc;
    }
    const QString confirmationKey = QStringLiteral("mentor_confirmed");
    const QJsonValue mentorConfirmed = row.contains(confirmationKey) ? read.flag(confirmationKey) : stored.flag(confirmationKey);
    if (stored.failed())
        read.refuse(stored.key(), stored.args());
    ImportRowReader provenance(QJsonObject{{QStringLiteral("source_recorded_at"), sourceRecorded},
                                         {QStringLiteral("source_recorded_at_utc"), sourceUtcText}});
    const bool sourceDateOnly = calendarDay(sourceRecorded).isValid();
    QJsonValue sourceUtc(QJsonValue::Null);
    if (sourceDateOnly) {
        appendSentence(out.warnings, out.warningRefs, "import.warning.source_date_only");
    } else {
        const bool unchangedStoredSource = row.value(QStringLiteral("import_metadata")).isObject()
            && !sourceUtcText.isEmpty() && sourceRecorded == storedSource && sourceUtcText == storedUtc;
        const bool useSourceRecorded = !unchangedStoredSource && !sourceRecorded.isEmpty()
            && (!zone.isEmpty() || hasExplicitZone(sourceRecorded) || sourceUtcText.isEmpty());
        if (useSourceRecorded)
            sourceUtc = provenance.time(QStringLiteral("source_recorded_at"), "import.time_field.source_recorded", zone);
        else if (!sourceUtcText.isEmpty())
            sourceUtc = provenance.time(QStringLiteral("source_recorded_at_utc"), "import.time_field.source_recorded", zone);
    }
    if (provenance.failed())
        read.refuse(provenance.key(), provenance.args());
    const QJsonValue entered = read.time(QStringLiteral("entered_at_utc"), "import.time_field.entered", zone);
    const QJsonValue ended = read.time(QStringLiteral("ended_at_utc"), "import.time_field.ended", zone);
    const QJsonValue matched = read.time(QStringLiteral("matched_at_utc"), "import.time_field.matched", zone);

    qint64 contentId = read.count(QStringLiteral("content_id"));
    qint64 jobId = read.count(QStringLiteral("job_id"));
    const QString jobName = read.text(QStringLiteral("job_name"), 200);
    if (jobId < 0 && !jobName.isEmpty()) {
        QList<qint64> matches;
        const QVariantList allJobs = jobs.allJobs();
        for (const QVariant &value : allJobs) {
            const QVariantMap job = value.toMap();
            if (job.value(QStringLiteral("job_name")).toString().compare(jobName, Qt::CaseInsensitive) == 0
                || job.value(QStringLiteral("abbreviation")).toString().compare(jobName, Qt::CaseInsensitive) == 0)
                matches.append(job.value(QStringLiteral("job_id")).toLongLong());
        }
        if (matches.size() == 1)
            jobId = matches.first();
        else
            appendSentence(out.warnings, out.warningRefs, "import.warning.job_unmatched");
    }
    const QString dutyName = read.text(QStringLiteral("duty_name"), 500);
    // RunImportCandidateNormalizer.ParseRegion: the template's 区服 words, then the wire tokens.
    static const QHash<QString, QString> regionWords{
        {QStringLiteral("国服"), QStringLiteral("CN")},       {QStringLiteral("國服"), QStringLiteral("CN")},
        {QStringLiteral("繁中服"), QStringLiteral("TC")},     {QStringLiteral("国际服"), QStringLiteral("GLOBAL")},
        {QStringLiteral("國際服"), QStringLiteral("GLOBAL")}, {QStringLiteral("未知区服"), QStringLiteral("UNKNOWN")},
        {QStringLiteral("未知區服"), QStringLiteral("UNKNOWN")}};
    QString region = read.text(QStringLiteral("region"), 64);
    region = regionWords.value(region, region);
    if (region.isEmpty())
        region = QStringLiteral("UNKNOWN");
    else if (!isRegion(region))
        read.refuse("import.row.field_value_unsupported", {{QStringLiteral("field"), QStringLiteral("region")}});
    const bool hasExplicitContentId = contentId >= 0;
    if (!hasExplicitContentId && !dutyName.isEmpty()) {
        const QVariantMap catalogMatch = DutyCatalog::shared()->findByName(dutyName, region);
        if (!catalogMatch.isEmpty())
            contentId = catalogMatch.value(QStringLiteral("content_id")).toLongLong();
    }
    const QVariantMap duty = contentId >= 0 ? DutyCatalog::shared()->lookup(contentId, region) : QVariantMap();

    const QString resultText = read.text(QStringLiteral("result"), 64);
    static const QHash<QString, QString> spoken{
        {QStringLiteral("完成"), QStringLiteral("COMPLETED")}, {QStringLiteral("通关"), QStringLiteral("COMPLETED")},
        {QStringLiteral("已完成"), QStringLiteral("COMPLETED")}, {QStringLiteral("未知"), QStringLiteral("UNKNOWN")},
        {QStringLiteral("离开"), QStringLiteral("LEFT_OR_ABANDONED")}, {QStringLiteral("放弃"), QStringLiteral("LEFT_OR_ABANDONED")},
        {QStringLiteral("取消"), QStringLiteral("CANCELLED_BEFORE_ENTRY")}, {QStringLiteral("中断"), QStringLiteral("INTERRUPTED")},
        {QStringLiteral("掉线"), QStringLiteral("DISCONNECTED")}};
    static const QStringList results{QStringLiteral("COMPLETED"), QStringLiteral("LEFT_OR_ABANDONED"),
                                     QStringLiteral("CANCELLED_BEFORE_ENTRY"), QStringLiteral("DISCONNECTED"),
                                     QStringLiteral("INTERRUPTED"), QStringLiteral("UNKNOWN")};
    QString result = resultText.isEmpty() ? QStringLiteral("COMPLETED") : spoken.value(resultText, resultText);
    if (!results.contains(result))
        read.refuse("import.row.result_invalid");
    if (resultText.isEmpty())
        appendSentence(out.warnings, out.warningRefs, "import.warning.result_defaulted");
    const qint64 duration = read.count(QStringLiteral("duration_ms"), std::numeric_limits<qint64>::max());

    ImportRowReader nested(row.value(QStringLiteral("reflection")).toObject());
    const QString reflectionText = row.contains(QStringLiteral("reflection_text"))
        ? read.text(QStringLiteral("reflection_text"), 2000) : nested.text(QStringLiteral("text"), 2000);
    const QString moodText = row.contains(QStringLiteral("reflection_mood"))
        ? read.text(QStringLiteral("reflection_mood"), 32) : nested.text(QStringLiteral("mood"), 32);
    if (nested.failed())
        read.refuse(nested.key(), nested.args());
    static const QStringList moods{QStringLiteral("good"), QStringLiteral("ok"), QStringLiteral("bad"),
                                   QStringLiteral("unknown")};
    if (!moodText.isEmpty() && !moods.contains(moodText))
        read.refuse("import.row.mood_invalid");
    const QString mood = moodText.isEmpty() ? QStringLiteral("unknown") : moodText;
    if (mentorConfirmed.isBool())
        out.compared.insert(confirmationKey);
    else
        out.compared.remove(confirmationKey);
    const QJsonValue contributes = read.flag(QStringLiteral("contributes_to_goal"));
    const QJsonValue softDeleted = read.flag(QStringLiteral("soft_deleted"));
    const QJsonValue joined = read.entryMode();
    const QString note = read.text(QStringLiteral("note"), 1000);
    const qint64 roulette = read.count(QStringLiteral("mentor_roulette_id"));
    const qint64 territory = read.count(QStringLiteral("territory_id"));
    const QString category = read.text(QStringLiteral("duty_category"), 200);
    const QString sourceKey = read.text(QStringLiteral("source_key"), 500);
    if (read.failed()) {
        appendSentence(out.errors, out.errorRefs, read.key(), read.args());
        return out;
    }

    const QJsonValue none(QJsonValue::Null);
    const QVariant job = jobId >= 0 ? QVariant(jobId) : QVariant();
    const QString name = !dutyName.isEmpty() ? dutyName : duty.value(QStringLiteral("duty_name")).toString();
    if (contentId < 0 && name.isEmpty() && jobId < 0 && (jobName.isEmpty() || jobName == QStringLiteral("未知"))
        && matched.isNull() && entered.isNull() && ended.isNull() && sourceRecorded.isEmpty() && sourceUtc.isNull()
        && reflectionText.isEmpty() && note.isEmpty()) {
        appendSentence(out.errors, out.errorRefs, "import.row.empty");
        return out;
    }
    // RunMutationRules.ValidateFinalValue: supplied times are ordered; missing ones stay
    // missing on imported history. An omitted duration is derived from the two times.
    const QDateTime matchedAt = fromIso(matched);
    const QDateTime enteredAt = fromIso(entered);
    const QDateTime endedAt = fromIso(ended);
    if (matchedAt.isValid() && enteredAt.isValid() && matchedAt > enteredAt) {
        appendSentence(out.errors, out.errorRefs, "mutation.matched_after_entered");
        return out;
    }
    if (enteredAt.isValid() && endedAt.isValid() && enteredAt > endedAt) {
        appendSentence(out.errors, out.errorRefs, "mutation.entered_after_ended");
        return out;
    }
    if (result == QLatin1String("CANCELLED_BEFORE_ENTRY") && (enteredAt.isValid() || joined.isBool())) {
        appendSentence(out.errors, out.errorRefs, "mutation.cancellation_with_entry");
        return out;
    }
    QJsonValue durationMs = none;
    if (row.contains(QStringLiteral("duration_ms")))
        durationMs = duration >= 0 ? QJsonValue(static_cast<double>(duration)) : none;
    else if (enteredAt.isValid() && endedAt.isValid())
        durationMs = QJsonValue(static_cast<double>(enteredAt.msecsTo(endedAt)));

    const bool incomplete = result == QLatin1String("UNKNOWN")
        || (result != QLatin1String("CANCELLED_BEFORE_ENTRY")
            && (entered.isNull() || (result == QLatin1String("COMPLETED") && ended.isNull())));
    if (incomplete)
        appendSentence(out.warnings, out.warningRefs, result == QLatin1String("UNKNOWN")
                                                          ? "import.warning.result_unknown"
                                                          : "import.warning.time_missing");
    if (!reflectionText.isEmpty() && mood == QLatin1String("unknown"))
        appendSentence(out.warnings, out.warningRefs, "import.warning.mood_missing");
    int sourceWarnings = 0;
    const QJsonArray rowWarnings = row.value(QStringLiteral("warnings")).toArray();
    for (const auto &warning : rowWarnings) {
        if (sourceWarnings++ == 20)
            break;
        out.warnings.append(warning.isString() ? warning.toString() : QString::number(warning.toDouble()));
        out.warningRefs.append(none);
    }

    const QJsonObject metadata{
        {QStringLiteral("source_kind"), kind},
        {QStringLiteral("source_name"), textOrNull(recordSourceName)},
        {QStringLiteral("source_recorded_at"), textOrNull(sourceRecorded)},
        {QStringLiteral("source_recorded_at_utc"), sourceUtc},
        {QStringLiteral("imported_at_utc"), now},
        {QStringLiteral("mentor_confirmed"), mentorConfirmed.isBool() ? mentorConfirmed.toBool() : true},
        {QStringLiteral("incomplete"), incomplete}};
    const QJsonValue reflection = reflectionText.isEmpty()
        ? none
        : QJsonValue(QJsonObject{{QStringLiteral("mood"), mood}, {QStringLiteral("text"), reflectionText},
                                 {QStringLiteral("created_at_utc"), now}, {QStringLiteral("updated_at_utc"), now}});
    const QVariant zoneOfDuty = duty.value(QStringLiteral("territory_id"));
    QJsonValue resolvedTerritory = none;
    if (territory >= 0)
        resolvedTerritory = QJsonValue(territory);
    else if (zoneOfDuty.isValid())
        resolvedTerritory = QJsonValue(zoneOfDuty.toLongLong());
    out.run = QJsonObject{
        {QStringLiteral("run_id"), runId},
        {QStringLiteral("revision"), 1},
        {QStringLiteral("capture_session_id"), none},
        {QStringLiteral("region"), region},
        {QStringLiteral("game_build"), textOrNull(read.text(QStringLiteral("game_build"), 200, false))},
        {QStringLiteral("protocol_profile_id"), none},
        {QStringLiteral("mentor_roulette_id"), roulette >= 0 ? QJsonValue(roulette) : none},
        {QStringLiteral("content_id"), contentId >= 0 ? QJsonValue(contentId) : none},
        {QStringLiteral("territory_id"), resolvedTerritory},
        {QStringLiteral("duty_name"), textOrNull(name)},
        {QStringLiteral("duty_category"),
         textOrNull(!category.isEmpty() ? category : duty.value(QStringLiteral("duty_category")).toString())},
        {QStringLiteral("job_id"), jobId >= 0 ? QJsonValue(jobId) : none},
        {QStringLiteral("job_name"), !jobName.isEmpty() ? jobName : jobs.jobName(job)},
        {QStringLiteral("role"), jobs.role(job)},
        {QStringLiteral("matched_at_utc"), matched},
        {QStringLiteral("entered_at_utc"), entered},
        {QStringLiteral("ended_at_utc"), ended},
        {QStringLiteral("duration_ms"), durationMs},
        {QStringLiteral("result"), result},
        {QStringLiteral("detection_confidence"), QStringLiteral("NONE")},
        {QStringLiteral("source"), QStringLiteral("IMPORT")},
        {QStringLiteral("contributes_to_goal"), contributes.isBool() ? contributes.toBool() : true},
        {QStringLiteral("manually_created"), false},
        {QStringLiteral("manually_corrected"), false},
        {QStringLiteral("soft_deleted"), softDeleted.isBool() && softDeleted.toBool()},
        {QStringLiteral("deleted_at_utc"), none},
        {QStringLiteral("pending_review"), false},
        {QStringLiteral("note"), textOrNull(note)},
        {QStringLiteral("joined_in_progress"), joined},
        {QStringLiteral("reflection"), reflection},
        {QStringLiteral("import_metadata"), metadata},
        {QStringLiteral("created_at_utc"), now},
        {QStringLiteral("updated_at_utc"), now}};
    out.fingerprint = sha256Hex(kind + QLatin1Char('\n') + recordSourceName + QLatin1Char('\n')
                                + (out.stable ? runId : sourceKey) + QLatin1Char('\n')
                                + QString::fromUtf8(QJsonDocument(importFacts(out.run)).toJson(QJsonDocument::Compact)));
    // A catalogue preference enriches new previews, but must still recognise an
    // identical source row imported before that preference existed (or purged).
    if (!hasExplicitContentId
        && duty.value(QStringLiteral("name_ambiguous")).toBool()
        && duty.value(QStringLiteral("preferred_for_name_matching")).toBool()) {
        QJsonObject oldRun = out.run;
        oldRun.insert(QStringLiteral("content_id"), none);
        if (territory < 0)
            oldRun.insert(QStringLiteral("territory_id"), none);
        if (category.isEmpty())
            oldRun.insert(QStringLiteral("duty_category"), none);
        out.prePreferredFingerprint = sha256Hex(kind + QLatin1Char('\n') + recordSourceName + QLatin1Char('\n')
            + (out.stable ? runId : sourceKey) + QLatin1Char('\n')
            + QString::fromUtf8(QJsonDocument(importFacts(oldRun)).toJson(QJsonDocument::Compact)));
    }

    // The candidate in canonical form; a field the source left out stays out.
    for (const QString &field : rowKeys) {
        const QJsonValue original = row.value(field);
        if ((field == QLatin1String("content_id") || field == QLatin1String("territory_id")
             || field == QLatin1String("duty_category"))
            && (original.isNull() || (original.isString() && original.toString().trimmed().isEmpty())))
            continue;
        if (out.run.contains(field))
            out.candidate.insert(field, out.run.value(field));
    }
    if (!mentorConfirmed.isBool() && out.candidate.contains(QStringLiteral("import_metadata"))) {
        auto editable = out.candidate.value(QStringLiteral("import_metadata")).toObject();
        editable.remove(confirmationKey);
        out.candidate.insert(QStringLiteral("import_metadata"), editable);
    }
    out.candidate.insert(QStringLiteral("run_id"), out.stable ? QJsonValue(runId) : none);
    if (!sourceRecorded.isEmpty())
        out.candidate.insert(QStringLiteral("source_recorded_at"), sourceRecorded);
    if (!sourceUtc.isNull() || clearedSource || sourceDateOnly)
        out.candidate.insert(QStringLiteral("source_recorded_at_utc"), sourceUtc);
    out.candidate.insert(QStringLiteral("source_key"), textOrNull(sourceKey));
    if (!reflectionText.isEmpty()) {
        out.candidate.insert(QStringLiteral("reflection_text"), reflectionText);
        if (!moodText.isEmpty())
            out.candidate.insert(QStringLiteral("reflection_mood"), mood);
    }
    return out;
}

// Confirmation is compared on a match but is not part of the historical fingerprint.
bool sameMentorConfirmation(const QJsonObject &run, const QJsonObject &local, const QSet<QString> &compared)
{
    const QString key = QStringLiteral("mentor_confirmed");
    if (!compared.contains(key))
        return true;
    const auto stored = local.value(QStringLiteral("import_metadata")).toObject().value(key);
    return !stored.isBool() || run.value(QStringLiteral("import_metadata")).toObject().value(key) == stored;
}

bool sameProvidedFacts(const QJsonObject &run, const QJsonObject &local, const QSet<QString> &compared)
{
    if (!sameMentorConfirmation(run, local, compared))
        return false;
    const QJsonObject incoming = importFacts(run);
    const QJsonObject existing = importFacts(local);
    return std::ranges::all_of(compared, [&](const QString &field) {
        return !incoming.contains(field) || incoming.value(field) == existing.value(field);
    });
}

/// RunImportService.Classify against \a library: the same run id (a duplicate when every
/// fact the source stated agrees, a conflict otherwise), the same source fingerprint, or -
/// FindNearby - a run of the same duty within a minute of the entry, at the same source
/// time, or, when one of the two has no clock time, on the same source day as written in
/// the source and, where both name one, with the same job. Two clock times decide alone.
std::pair<QString, QJsonValue> classifyImportRun(const QJsonObject &run, bool stable,
                                                 const QSet<QString> &compared, const QString &fingerprint,
                                                 const QString &prePreferredFingerprint,
                                                 const QJsonArray &library,
                                                 const QHash<QString, QString> &fingerprints)
{
    const QJsonValue none(QJsonValue::Null);
    const QString runId = run.value(QStringLiteral("run_id")).toString();
    const auto findRun = [&library](const QString &id) {
        for (const auto &value : library) {
            QJsonObject local = value.toObject();
            if (local.value(QStringLiteral("run_id")).toString() == id)
                return local;
        }
        return QJsonObject{};
    };
    if (stable) {
        const auto local = findRun(runId);
        if (!local.isEmpty()) {
            const bool same = sameProvidedFacts(run, local, compared);
            return {same ? QStringLiteral("duplicate") : QStringLiteral("conflict"), runId};
        }
    }
    QString exact = fingerprints.value(fingerprint);
    if (exact.isEmpty() && !prePreferredFingerprint.isEmpty())
        exact = fingerprints.value(prePreferredFingerprint);
    if (!exact.isEmpty()) {
        const bool same = !compared.contains(QStringLiteral("mentor_confirmed"))
            || sameMentorConfirmation(run, findRun(exact), compared);
        return {same ? QStringLiteral("duplicate") : QStringLiteral("conflict"), exact};
    }

    const QDateTime entered = fromIso(run.value(QStringLiteral("entered_at_utc")));
    const QJsonObject metadata = run.value(QStringLiteral("import_metadata")).toObject();
    const QJsonValue sourceUtc = metadata.value(QStringLiteral("source_recorded_at_utc"));
    const QString day = sourceDay(metadata.value(QStringLiteral("source_recorded_at")));
    const QJsonValue content = run.value(QStringLiteral("content_id"));
    const QString name = run.value(QStringLiteral("duty_name")).toString();
    if ((!entered.isValid() && !sourceUtc.isString() && day.isEmpty())
        || (content.isNull() && name.trimmed().isEmpty()))
        return {QStringLiteral("new"), none};
    const bool undated = !entered.isValid() && !sourceUtc.isString();
    const QJsonValue job = run.value(QStringLiteral("job_id"));
    QString nearest;
    for (const auto &value : library) {
        const QJsonObject local = value.toObject();
        if (runRegion(local) != runRegion(run))
            continue;
        const bool sameDuty = content.isDouble() ? local.value(QStringLiteral("content_id")) == content
                                                 : local.value(QStringLiteral("duty_name")).toString() == name;
        if (!sameDuty)
            continue;
        const QDateTime localEntered = fromIso(local.value(QStringLiteral("entered_at_utc")));
        const QJsonObject localMetadata = local.value(QStringLiteral("import_metadata")).toObject();
        const QJsonValue localSourceUtc = localMetadata.value(QStringLiteral("source_recorded_at_utc"));
        const QJsonValue localJob = local.value(QStringLiteral("job_id"));
        // A run with no source day - every live-captured one - never matches by its day.
        const bool sameDay = !day.isEmpty() && (undated || (!localEntered.isValid() && !localSourceUtc.isString()))
            && (!job.isDouble() || !localJob.isDouble() || localJob == job)
            && sourceDay(localMetadata.value(QStringLiteral("source_recorded_at"))) == day;
        const bool near = (entered.isValid() && localEntered.isValid() && qAbs(entered.msecsTo(localEntered)) <= 60000)
            || (sourceUtc.isString() && localSourceUtc == sourceUtc) || sameDay;
        const QString localId = local.value(QStringLiteral("run_id")).toString();
        if (near && (nearest.isEmpty() || localId < nearest))
            nearest = localId;
    }
    return nearest.isEmpty() ? std::pair<QString, QJsonValue>{QStringLiteral("new"), none}
                             : std::pair<QString, QJsonValue>{QStringLiteral("possible_duplicate"), nearest};
}

/// One page of a frozen preview: the source fields and the whole batch's summary.
QJsonObject importPage(const QJsonObject &whole, int page, int pageSize)
{
    const QJsonArray all = whole.value(QStringLiteral("rows")).toArray();
    QJsonArray rows;
    for (qint64 i = static_cast<qint64>(page - 1) * pageSize; i < qMin(static_cast<qint64>(all.size()), static_cast<qint64>(page) * pageSize); ++i)
        rows.append(all.at(static_cast<int>(i)));
    QJsonObject out = whole;
    out.insert(QStringLiteral("rows"), rows);
    out.insert(QStringLiteral("page_info"),
               QJsonObject{{QStringLiteral("page"), page}, {QStringLiteral("page_size"), pageSize},
                           {QStringLiteral("total"), all.size()}});
    return out;
}

/// RunImportService.Paging: one preview response may use three quarters of an IPC frame, and
/// the frozen previews together 64 MiB.
constexpr qint64 kMaxPreviewResponseBytes = mr::ipc::kMaxFrameBytes * 3 / 4;
constexpr qint64 kMaxPreviewCacheBytes = 64LL * 1024 * 1024;

qint64 compactJsonBytes(const QJsonValue &value)
{
    if (value.isObject())
        return QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact).size();
    if (value.isArray())
        return QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact).size();
    return 4; // null
}

/// RunImportService.CandidateBytes: every row's candidate as one re-check request carries them.
qint64 importCandidateBytes(const QJsonArray &rows)
{
    qint64 total = 2 + qMax<qint64>(0, rows.size() - 1);
    for (const auto &row : rows)
        total += compactJsonBytes(row.toObject().value(QStringLiteral("candidate")));
    return total;
}

/// RunImportService.BoundedPageSize: the largest page size up to \a requested whose every
/// page fits one response, or 0 when not even one row per page fits.
int boundedImportPageSize(const QJsonObject &whole, int requested)
{
    const QJsonArray rows = whole.value(QStringLiteral("rows")).toArray();
    QList<qint64> rowBytes(rows.size() + 1, static_cast<qint64>(0));
    for (qsizetype i = 0; i < rows.size(); ++i)
        rowBytes[i + 1] = rowBytes[i] + compactJsonBytes(rows.at(i));
    for (int size = requested; size >= 1; --size) {
        const int pageCount = qMax(1, static_cast<int>((rows.size() + size - 1) / size));
        // The last page has the longest page number: its empty envelope bounds every page's.
        QJsonObject envelope = whole;
        envelope.insert(QStringLiteral("rows"), QJsonArray());
        envelope.insert(QStringLiteral("page_info"),
                        QJsonObject{{QStringLiteral("page"), pageCount}, {QStringLiteral("page_size"), size},
                                    {QStringLiteral("total"), rows.size()}});
        const qint64 envelopeBytes = compactJsonBytes(envelope);
        bool fits = envelopeBytes <= kMaxPreviewResponseBytes;
        for (qsizetype start = 0; fits && start < rows.size(); start += size) {
            const qsizetype end = qMin(start + size, rows.size());
            fits = envelopeBytes + rowBytes[end] - rowBytes[start] + end - start - 1 <= kMaxPreviewResponseBytes;
        }
        if (fits)
            return size;
    }
    return 0;
}

} // namespace

QJsonObject MockBackend::previewRunImport(const QJsonObject &payload, QString *errorCode, QString *errorMessage)
{
    const auto refuse = [&](const char *key, const QVariantMap &args = {}) {
        return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), key, args);
    };
    const auto unknownField = [&payload](const QStringList &declared) {
        const QStringList payloadKeys = payload.keys();
        for (const QString &key : payloadKeys) {
            if (!declared.contains(key))
                return key;
        }
        return QString();
    };
    const auto wholeNumber = [](const QJsonValue &value) {
        return value.isDouble() && value.toDouble() == std::floor(value.toDouble()) ? static_cast<qint64>(value.toDouble()) : static_cast<qint64>(-1);
    };

    // RunImportService.PreviewPage: a page of a frozen preview, never classified again.
    if (payload.contains(QStringLiteral("preview_id")) || payload.contains(QStringLiteral("page"))) {
        const QString extra = unknownField({QStringLiteral("preview_id"), QStringLiteral("page")});
        if (!extra.isEmpty())
            return refuse("ipc.field.unknown", {{QStringLiteral("field"), extra}});
        const QString previewId = payload.value(QStringLiteral("preview_id")).toString();
        for (const ImportPreview &preview : std::as_const(m_importPreviews)) {
            if (preview.previewId != previewId)
                continue;
            if (preview.pageSize == 0)
                return refuse("ipc.field.undeclared_value", {{QStringLiteral("field"), QStringLiteral("preview_id")}});
            const int total = static_cast<int>(preview.whole.value(QStringLiteral("rows")).toArray().size());
            const int pageCount = qMax(1, (total + preview.pageSize - 1) / preview.pageSize);
            const qint64 page = wholeNumber(payload.value(QStringLiteral("page")));
            if (page < 1 || page > pageCount)
                return refuse("ipc.field.out_of_range", {{QStringLiteral("field"), QStringLiteral("page")},
                                                          {QStringLiteral("min"), 1}, {QStringLiteral("max"), pageCount}});
            return importPage(preview.whole, static_cast<int>(page), preview.pageSize);
        }
        return refuse("import.commit.preview_expired");
    }

    const QString extra = unknownField({QStringLiteral("source_kind"), QStringLiteral("file_path"), QStringLiteral("text"),
                                        QStringLiteral("rows"), QStringLiteral("column_mapping"),
                                        QStringLiteral("time_zone"), QStringLiteral("source_name"),
                                        QStringLiteral("page_size")});
    if (!extra.isEmpty())
        return refuse("ipc.field.unknown", {{QStringLiteral("field"), extra}});
    int pageSize = 0;
    if (payload.contains(QStringLiteral("page_size"))) {
        const qint64 size = wholeNumber(payload.value(QStringLiteral("page_size")));
        if (size < 1 || size > 100)
            return refuse("ipc.field.out_of_range", {{QStringLiteral("field"), QStringLiteral("page_size")},
                                                      {QStringLiteral("min"), 1}, {QStringLiteral("max"), 100}});
        pageSize = static_cast<int>(size);
    }
    if (!payload.value(QStringLiteral("source_kind")).isString())
        return refuse("ipc.field.missing", {{QStringLiteral("field"), QStringLiteral("source_kind")}});
    const QString kind = payload.value(QStringLiteral("source_kind")).toString().toUpper();
    if (!RunImportSource::isKnownKind(kind))
        return refuse("import.preview.kind_unsupported");
    const QJsonValue sourceName = payload.value(QStringLiteral("source_name")).isString()
        ? payload.value(QStringLiteral("source_name")) : QJsonValue(QJsonValue::Null);
    if (sourceName.toString().size() > 500)
        return refuse("import.preview.source_name_too_long");
    // A file or text the parser could not read: "无法读取导入内容：" and why.
    const auto unreadable = [&refuse](const char *detail) {
        return refuse("import.source.unreadable", {{QStringLiteral("detail"), collector_text::textRef(detail)}});
    };

    QJsonArray rows;
    if (payload.contains(QStringLiteral("rows"))) {
        // Edited candidates take precedence over the file or text they came from.
        const QJsonValue value = payload.value(QStringLiteral("rows"));
        const QJsonArray valueRows = value.toArray();
        bool objects = value.isArray() && valueRows.size() <= kMaxImportRows;
        for (const auto &row : valueRows)
            objects = objects && row.isObject();
        if (!objects)
            return refuse("import.request.rows_invalid");
        rows = value.toArray();
    } else if (kind == QLatin1String("JSON")) {
        QByteArray text;
        if (payload.value(QStringLiteral("text")).isString()) {
            text = payload.value(QStringLiteral("text")).toString().toUtf8();
        } else if (payload.value(QStringLiteral("file_path")).isString()) {
            const QString path = payload.value(QStringLiteral("file_path")).toString();
            if (!QDir::isAbsolutePath(path))
                return refuse("import.preview.path_not_absolute");
            QFile file(path);
            if (!file.exists())
                return unreadable("import.source.file_not_found");
            if (file.size() > 20LL * 1024 * 1024)
                return unreadable("import.source.file_too_large");
            if (!file.open(QIODevice::ReadOnly))
                return unreadable("import.source.file_not_found");
            text = file.readAll();
        } else {
            return unreadable("import.source.file_required");
        }
        if (text.startsWith("\xEF\xBB\xBF"))
            text.remove(0, 3);
        QJsonParseError error{};
        const QJsonDocument document = QJsonDocument::fromJson(text, &error);
        if (error.error != QJsonParseError::NoError)
            return unreadable("import.json.malformed");
        if (!document.isArray())
            return unreadable("import.json.not_array");
        rows = document.array();
        if (rows.size() > kMaxImportRows)
            return unreadable("import.json.too_many_rows");
    } else if (kind == QLatin1String("SCREENSHOT") || kind == QLatin1String("ROWS")) {
        return unreadable("import.source.rows_required");
    } else {
        // Refused on purpose: this backend reads no table, workbook or backup.
        *errorCode = QStringLiteral("ERR_BAD_REQUEST");
        *errorMessage = QString::fromUtf8("模拟后端不读取表格、工作簿或备份文件；请用 JSON 文件或截图识别，"
                                          "或连接后台服务后导入。");
        return {};
    }

    // RunImportService.PreviewSource: a row without its own identity is known by its own
    // content and how many identical rows precede it, so adding, removing or moving other
    // rows leaves it recognisable on a later import; then the whole batch is classified once.
    const QString now = isoUtc(QDateTime::currentDateTimeUtc());
    QHash<QString, int> occurrences;
    const QString zone = payload.value(QStringLiteral("time_zone")).toString().trimmed();
    const JobCatalog jobs;
    QJsonArray rendered;
    QJsonArray entries;
    QMap<QString, int> counts{{QStringLiteral("new"), 0}, {QStringLiteral("duplicate"), 0},
                              {QStringLiteral("conflict"), 0}, {QStringLiteral("possible_duplicate"), 0},
                              {QStringLiteral("invalid"), 0}, {QStringLiteral("incomplete"), 0}};
    QHash<QString, QJsonObject> seenIds;
    QHash<QString, QJsonObject> seenFingerprints;
    QHash<QString, QString> seenTwins; // RunImportService.TwinKey -> run_id of the first copy
    for (int i = 0; i < rows.size(); ++i) {
        const int rowNumber = i + 1;
        ImportRow entry;
        if (!rows.at(i).isObject()) {
            appendSentence(entry.errors, entry.errorRefs, "import.json.row_not_object");
        } else {
            QJsonObject row = rows.at(i).toObject();
            const auto absent = [&row](const char *key) {
                const QJsonValue value = row.value(QLatin1String(key));
                return value.isUndefined() || value.isNull()
                    || (value.isString() && value.toString().trimmed().isEmpty());
            };
            if (absent("run_id") && absent("source_key")) {
                const QString own = sha256Hex(canonicalImportValues(row));
                const int occurrence = ++occurrences[own];
                row.insert(QStringLiteral("source_key"), own + QLatin1Char(':') + QString::number(occurrence));
            }
            entry = normalizeImportRow(row, kind, sourceName, zone, now, jobs);
        }
        QString status = QStringLiteral("invalid");
        QJsonValue matching(QJsonValue::Null);
        if (!entry.run.isEmpty()) {
            const QString runId = entry.run.value(QStringLiteral("run_id")).toString();
            std::tie(status, matching) = classifyImportRun(entry.run, entry.stable, entry.compared, entry.fingerprint,
                                                           entry.prePreferredFingerprint,
                                                           m_runs, m_importFingerprints);
            if (status == QLatin1String("new") || status == QLatin1String("possible_duplicate")) {
                if (entry.stable && seenIds.contains(runId)) {
                    const bool same = sameProvidedFacts(entry.run, seenIds.value(runId), entry.compared);
                    status = same ? QStringLiteral("duplicate") : QStringLiteral("conflict");
                    matching = runId;
                } else if (seenFingerprints.contains(entry.fingerprint)) {
                    const auto earlier = seenFingerprints.value(entry.fingerprint);
                    status = sameMentorConfirmation(entry.run, earlier, entry.compared)
                        ? QStringLiteral("duplicate") : QStringLiteral("conflict");
                    matching = earlier.value(QStringLiteral("run_id"));
                } else {
                    if (entry.stable)
                        seenIds.insert(runId, entry.run);
                    seenFingerprints.insert(entry.fingerprint, entry.run);
                    // The same card read twice (overlapping screenshots, one picture added twice)
                    // differs only in what the reading added: a possible duplicate of the first.
                    const QString twin = importTwinKey(entry.run);
                    if (!twin.isEmpty()) {
                        if (status == QLatin1String("new") && seenTwins.contains(twin)) {
                            status = QStringLiteral("possible_duplicate");
                            matching = seenTwins.value(twin);
                        } else if (!seenTwins.contains(twin)) {
                            seenTwins.insert(twin, runId);
                        }
                    }
                }
            }
        }
        const bool incomplete = entry.run.value(QStringLiteral("import_metadata")).toObject()
                                    .value(QStringLiteral("incomplete")).toBool(false);
        counts[status] += 1;
        if (incomplete)
            counts[QStringLiteral("incomplete")] += 1;
        rendered.append(QJsonObject{
            {QStringLiteral("row_number"), rowNumber},
            {QStringLiteral("status"), status},
            {QStringLiteral("can_import"), status == QLatin1String("new") || status == QLatin1String("possible_duplicate")},
            {QStringLiteral("incomplete"), incomplete},
            {QStringLiteral("candidate"), entry.candidate},
            {QStringLiteral("run"), entry.run.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(entry.run)},
            {QStringLiteral("errors"), entry.errors},
            {QStringLiteral("warnings"), entry.warnings},
            {QStringLiteral("error_refs"), entry.errorRefs},
            {QStringLiteral("warning_refs"), entry.warningRefs},
            {QStringLiteral("matching_run_id"), matching}});
        QJsonArray compared;
        for (const QString &field : std::as_const(entry.compared))
            compared.append(field);
        entries.append(QJsonObject{{QStringLiteral("row_number"), rowNumber},
                                   {QStringLiteral("run"), entry.run},
                                   {QStringLiteral("valid"), !entry.run.isEmpty() && entry.errors.isEmpty()},
                                   {QStringLiteral("stable"), entry.stable},
                                   {QStringLiteral("compared"), compared},
                                   {QStringLiteral("fingerprint"), entry.fingerprint},
                                   {QStringLiteral("pre_preferred_fingerprint"), entry.prePreferredFingerprint}});
    }
    QJsonObject summary;
    for (auto it = counts.constBegin(); it != counts.constEnd(); ++it)
        summary.insert(it.key(), it.value());
    summary.insert(QStringLiteral("total"), rows.size());

    ImportPreview preview;
    preview.previewId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    preview.pageSize = pageSize;
    preview.entries = entries;
    preview.whole = QJsonObject{{QStringLiteral("preview_id"), preview.previewId},
                                {QStringLiteral("source_kind"), kind},
                                {QStringLiteral("source_name"), sourceName},
                                {QStringLiteral("rows"), rendered},
                                {QStringLiteral("summary"), summary}};
    // RunImportService.FreezeAndCache: a preview too big to freeze, to answer unpaged, or whose
    // candidates could not travel back in one re-check request is refused; a paged one gets
    // the largest page size whose every page fits one response.
    const qint64 bytes = compactJsonBytes(preview.whole);
    if (bytes > kMaxPreviewCacheBytes || (pageSize == 0 && bytes > kMaxPreviewResponseBytes))
        return refuse("import.preview.too_large");
    if (pageSize > 0) {
        if (importCandidateBytes(rendered) > kMaxPreviewResponseBytes)
            return refuse("import.preview.too_large");
        pageSize = boundedImportPageSize(preview.whole, pageSize);
        if (pageSize == 0)
            return refuse("import.preview.too_large");
        preview.pageSize = pageSize;
    }
    // RunImportService.MaxPreviews: the oldest preview makes room for a new one.
    m_importPreviews.append(preview);
    while (m_importPreviews.size() > 8)
        m_importPreviews.removeFirst();
    return pageSize > 0 ? importPage(preview.whole, 1, pageSize) : preview.whole;
}

QJsonObject MockBackend::commitRunImport(const QJsonObject &payload, QString *errorCode, QString *errorMessage)
{
    const auto refuse = [&](const char *key, const QVariantMap &args = {}) {
        return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), key, args);
    };
    const QStringList payloadKeys = payload.keys();
    for (const QString &key : payloadKeys) {
        static const QStringList declared{QStringLiteral("preview_id"), QStringLiteral("row_numbers"),
                                          QStringLiteral("confirm_own_records"), QStringLiteral("deduct_from_baseline"),
                                          QStringLiteral("profile_id")};
        if (!declared.contains(key))
            return refuse("ipc.field.unknown", {{QStringLiteral("field"), key}});
    }
    if (!payload.value(QStringLiteral("confirm_own_records")).toBool(false))
        return refuse("import.commit.own_records_required");
    const QString previewId = payload.value(QStringLiteral("preview_id")).toString();
    const QString requestId = m_requestId.isEmpty() ? QUuid::createUuid().toString(QUuid::WithoutBraces) : m_requestId;
    if (QUuid::fromString(previewId).isNull())
        return refuse("import.commit.ids_invalid");
    QList<int> selected;
    bool valid = payload.value(QStringLiteral("row_numbers")).isArray();
    const QJsonArray rowNumbers = payload.value(QStringLiteral("row_numbers")).toArray();
    for (const auto &value : rowNumbers) {
        const int number = value.toInt(0);
        valid = valid && value.isDouble() && number >= 1 && value.toDouble() == number && !selected.contains(number);
        selected.append(number);
    }
    if (!valid || selected.isEmpty() || selected.size() > kMaxImportRows)
        return refuse("import.commit.selection_invalid");
    std::ranges::sort(selected);
    const bool deduct = payload.value(QStringLiteral("deduct_from_baseline")).toBool(false);
    const QJsonValue namedProfile = payload.value(QStringLiteral("profile_id"));
    if (!namedProfile.isUndefined() && (!namedProfile.isDouble() || namedProfile.toInt() < 1))
        return refuse("ipc.field.at_least", {{QStringLiteral("field"), QStringLiteral("profile_id")},
                                             {QStringLiteral("min"), 1}});
    const int chosenProfile = namedProfile.toInt(0);
    QStringList numbers;
    for (int number : std::as_const(selected))
        numbers.append(QString::number(number));
    // The baseline choice and the profile are part of the selection: a retry that changes
    // either is another commit.
    const QByteArray selection = (previewId + QLatin1Char(':') + numbers.join(QLatin1Char(','))
                                  + (deduct ? QStringLiteral(":deduct_from_baseline") : QString())
                                  + (chosenProfile > 0 ? QStringLiteral(":profile:%1").arg(chosenProfile)
                                                       : QString())).toUtf8();

    // A receipt for this preview, or for this request, answers its resend.
    for (const ImportReceipt &receipt : std::as_const(m_importReceipts)) {
        if (receipt.previewId != previewId && receipt.requestId != requestId)
            continue;
        if (receipt.selection != selection)
            return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_IDEMPOTENCY_CONFLICT"),
                              "import.commit.selection_changed");
        QJsonObject replay = receipt.response;
        replay.insert(QStringLiteral("replayed"), true);
        return replay;
    }
    if (m_appliedRequests.contains(requestId))
        return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_IDEMPOTENCY_CONFLICT"),
                          "import.commit.request_reused");
    const ImportPreview *preview = nullptr;
    for (const ImportPreview &stored : std::as_const(m_importPreviews)) {
        if (stored.previewId == previewId)
            preview = &stored;
    }
    if (!preview)
        return refuse("import.commit.preview_expired");
    QList<QJsonObject> chosen;
    for (int number : std::as_const(selected)) {
        QJsonObject found;
        for (const auto &entry : preview->entries) {
            if (entry.toObject().value(QStringLiteral("row_number")).toInt() == number)
                found = entry.toObject();
        }
        if (found.isEmpty())
            return refuse("import.commit.row_not_in_preview");
        chosen.append(found);
    }
    for (const QJsonObject &entry : std::as_const(chosen)) {
        if (!entry.value(QStringLiteral("valid")).toBool())
            return refuse("import.commit.rows_have_errors");
    }
    const CharacterProfileEntry *chosenOwner = chosenProfile > 0 ? findProfile(chosenProfile) : nullptr;
    if (chosenProfile > 0 && !chosenOwner)
        return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_NOT_FOUND"), "profile.not_found");
    const QString chosenRegion = chosenOwner ? chosenOwner->region : QString();

    // Every selected row is checked again against the library as it is now; a duplicate or a
    // conflict is never written over local data.
    QJsonArray outcomes;
    QJsonArray accepted;
    int duplicates = 0;
    int conflicts = 0;
    const QString now = isoUtc(QDateTime::currentDateTimeUtc());
    for (const QJsonObject &entry : std::as_const(chosen)) {
        const QJsonObject run = entry.value(QStringLiteral("run")).toObject();
        QSet<QString> compared;
        const QJsonArray comparedFields = entry.value(QStringLiteral("compared")).toArray();
        for (const auto &field : comparedFields)
            compared.insert(field.toString());
        const QString fingerprint = entry.value(QStringLiteral("fingerprint")).toString();
        auto [status, matching] = classifyImportRun(run, entry.value(QStringLiteral("stable")).toBool(), compared,
                                                    fingerprint, entry.value(QStringLiteral("pre_preferred_fingerprint")).toString(),
                                                    m_runs, m_importFingerprints);
        if (status == QLatin1String("duplicate")) {
            ++duplicates;
        } else if (status == QLatin1String("conflict")) {
            ++conflicts;
        } else {
            // The preview owns the complete candidate; its revision chain starts here. The
            // records of the named profile's region go to it, every other one to its
            // region's current profile (RunImportService.Commit).
            QJsonObject stored = run;
            stored.insert(QStringLiteral("profile_id"), runRegion(stored) == chosenRegion
                                                         ? chosenProfile
                                                         : ensureCurrentProfile(runRegion(stored)));
            stored.insert(QStringLiteral("review_confirmed"), false); // an import confirms nothing
            m_runs.append(stored);
            m_importFingerprints.insert(fingerprint, stored.value(QStringLiteral("run_id")).toString());
            QJsonArray changes;
            for (auto it = stored.constBegin(); it != stored.constEnd(); ++it) {
                if (it.key() != QLatin1String("review_confirmed")) // derived, never a recorded field
                    changes.append(changeEntry(it.key(), QJsonValue(QJsonValue::Null), it.value()));
            }
            m_revisions.append(QJsonObject{
                {QStringLiteral("revision_id"), QUuid::createUuid().toString(QUuid::WithoutBraces)},
                {QStringLiteral("run_id"), stored.value(QStringLiteral("run_id"))},
                {QStringLiteral("revision"), 1},
                {QStringLiteral("changed_at_utc"), now},
                {QStringLiteral("change_kind"), QStringLiteral("IMPORT")},
                {QStringLiteral("reason"), QStringLiteral("导入本人的历史记录")},
                {QStringLiteral("actor"), QStringLiteral("USER")},
                {QStringLiteral("changes"), changes}});
            accepted.append(stored.value(QStringLiteral("run_id")));
            status = QStringLiteral("imported");
            matching = run.value(QStringLiteral("run_id"));
        }
        outcomes.append(QJsonObject{{QStringLiteral("row_number"), entry.value(QStringLiteral("row_number"))},
                                    {QStringLiteral("status"), status},
                                    {QStringLiteral("run_id"), matching}});
    }

    // Each accepted completion deducts only the baseline of the profile it was filed under.
    // The receipt freezes the outcomes, so replay never deducts from any baseline again.
    QMap<QPair<QString, int>, int> contributing;
    for (const auto &id : std::as_const(accepted)) {
        const QJsonObject run = m_runs.at(indexOfRun(id.toString())).toObject();
        const QPair<QString, int> owner{runRegion(run), runProfileId(run)};
        if (!contributing.contains(owner))
            contributing.insert(owner, 0);
        if (!isSoftDeleted(run) && isConfirmedMentor(run)
            && run.value(QStringLiteral("result")).toString() == QLatin1String("COMPLETED")
            && run.value(QStringLiteral("contributes_to_goal")).toBool(true))
            ++contributing[owner];
    }
    int deducted = 0;
    QJsonArray adjustments;
    for (auto it = contributing.constBegin(); it != contributing.constEnd(); ++it) {
        CharacterProfileEntry *profile = findProfile(it.key().second);
        Q_ASSERT(profile);
        AchievementSettings &settings = profile->settings;
        const int regionalDeduction = deduct ? qMin(it.value(), settings.baselineCompletedCount) : 0;
        if (regionalDeduction > 0) {
            settings.baselineCompletedCount -= regionalDeduction;
            settings.baselineEffectiveAt = QDateTime::currentDateTimeUtc();
            settings.updatedAt = settings.baselineEffectiveAt;
            settings.auditEventId = ipc::newRequestId();
        }
        deducted += regionalDeduction;
        adjustments.append(QJsonObject{{QStringLiteral("region"), it.key().first},
            {QStringLiteral("profile_id"), profile->id},
            {QStringLiteral("baseline_deducted_count"), regionalDeduction},
            {QStringLiteral("baseline_completed_count"), settings.baselineCompletedCount}});
    }

    const QJsonObject response{{QStringLiteral("preview_id"), previewId},
                               {QStringLiteral("imported_count"), accepted.size()},
                               {QStringLiteral("duplicate_count"), duplicates},
                               {QStringLiteral("conflict_count"), conflicts},
                               {QStringLiteral("skipped_count"), 0},
                               {QStringLiteral("replayed"), false},
                               {QStringLiteral("run_ids"), accepted},
                               {QStringLiteral("rows"), outcomes},
                               {QStringLiteral("baseline_deducted_count"), deducted},
                               {QStringLiteral("baseline_completed_count"), achievementSettings(QStringLiteral("CN")).baselineCompletedCount},
                               {QStringLiteral("baseline_adjustments"), adjustments}};
    m_importReceipts.append(ImportReceipt{.previewId = previewId, .requestId = requestId, .selection = selection, .response = response});
    // The request id is spent: no other mutation may be answered under it.
    m_appliedRequests.insert(requestId, AppliedRequest{.messageType = QStringLiteral("CommitRunImport"), .fingerprint = selection, .result = response});
    return response;
}

// ---------------------------------------------------------------------------
// MentorPool uses the existing demo duties. No network or user history is involved.
// ---------------------------------------------------------------------------
QJsonObject MockBackend::mentorPoolResult(const QJsonObject &payload, QString *errorCode, QString *errorMessage)
{
    const QString region = payload.value(QStringLiteral("region")).toString();
    const QString action = payload.value(QStringLiteral("action")).toString();
    if (!isRegion(region) || region == QLatin1String("UNKNOWN"))
        return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.only_values",
                          {{QStringLiteral("field"), QStringLiteral("region")},
                           {QStringLiteral("choices"), QStringLiteral("CN / TC / GLOBAL")}});
    if (payload.size() != 2 || (action != QLatin1String("enable") && action != QLatin1String("disable")
                                && action != QLatin1String("browse") && action != QLatin1String("refresh")))
        return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.only_values",
                          {{QStringLiteral("field"), QStringLiteral("action")},
                           {QStringLiteral("choices"), QStringLiteral("browse / enable / disable / refresh")}});

    if (action == QLatin1String("enable"))
        m_mentorPoolConsent = QStringLiteral("enabled");
    else if (action == QLatin1String("disable"))
        m_mentorPoolConsent = QStringLiteral("disabled");

    QMap<int, QString> names;
    for (const auto &duty : kDuties) {
        const auto row = DutyCatalog::shared()->lookup(duty.contentId, region);
        const auto name = row.value(QStringLiteral("duty_name")).toString();
        if (!name.isEmpty())
            names.insert(duty.contentId, name);
    }
    QJsonArray duties;
    for (auto it = names.cbegin(); it != names.cend(); ++it)
        duties.append(QJsonObject{{QStringLiteral("content_id"), it.key()}, {QStringLiteral("name"), it.value()}});
    const bool enabled = m_mentorPoolConsent == QLatin1String("enabled");
    const QString source = enabled ? QStringLiteral("cache") : QStringLiteral("bundled");
    QString status = QStringLiteral("idle");
    if (enabled)
        status = QStringLiteral("ready");
    else if (action == QLatin1String("refresh"))
        status = QStringLiteral("blocked");
    return {{QStringLiteral("region"), region},
            {QStringLiteral("consent"), m_mentorPoolConsent},
            {QStringLiteral("status"), status},
            {QStringLiteral("source"), duties.isEmpty() ? QStringLiteral("none") : source},
            {QStringLiteral("game_version"), duties.isEmpty() ? QString() : QStringLiteral("demo")},
            {QStringLiteral("generation"), duties.isEmpty() ? 0 : 1798156800},
            {QStringLiteral("duties"), duties}};
}

// ---------------------------------------------------------------------------
// 导随心得 · SetRunReflection / GetReflectionSummary
// ---------------------------------------------------------------------------

QJsonObject MockBackend::applyReflection(const QJsonObject &payload, QString *errorCode,
                                         QString *errorMessage)
{
    // RequestParsers.SetRunReflection: the token is checked before the run is looked up.
    const QString mood = payload.value(QStringLiteral("mood")).toString();
    if (mood != QLatin1String("good") && mood != QLatin1String("ok")
        && mood != QLatin1String("bad") && mood != QLatin1String("unknown")) {
        return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.only_values",
                          {{QStringLiteral("field"), QStringLiteral("mood")},
                           {QStringLiteral("choices"), QStringLiteral("good / ok / bad")}});
    }

    const QString runId = payload.value(QStringLiteral("run_id")).toString();
    const int index = indexOfRun(runId);
    if (index < 0) {
        refuseWith(errorCode, errorMessage, QStringLiteral("ERR_NOT_FOUND"), "history.run_not_found");
        return {};
    }
    // RunReflectionService.Write: an unrecorded mood belongs to imported history only
    // (MentorRun.IsImportedHistory: source IMPORT or import metadata present).
    if (mood == QLatin1String("unknown")) {
        const QJsonObject stored = m_runs.at(index).toObject();
        if (stored.value(QStringLiteral("source")).toString() != QLatin1String("IMPORT")
            && !stored.value(QStringLiteral("import_metadata")).isObject())
            return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"),
                              "reflection.unrecorded_mood_import_only");
    }

    const QString text = payload.value(QStringLiteral("text")).toString().trimmed();
    if (text.size() > 2000) {
        *errorCode = QStringLiteral("ERR_BAD_REQUEST");
        *errorMessage = QStringLiteral("笔记最多 2000 字。");
        return {};
    }

    // A soft-deleted run may still receive a reflection (spec 1.4); the run's
    // own revision and updated_at_utc are deliberately left alone.
    QJsonObject run = m_runs.at(index).toObject();
    const QString stamp = isoUtc(QDateTime::currentDateTimeUtc());

    QJsonValue reflection = QJsonValue(QJsonValue::Null);
    if (!text.isEmpty()) {
        const QJsonObject previous = run.value(QStringLiteral("reflection")).toObject();
        QJsonObject entry;
        entry.insert(QStringLiteral("mood"), mood);
        entry.insert(QStringLiteral("text"), text);
        entry.insert(QStringLiteral("created_at_utc"),
                     previous.value(QStringLiteral("created_at_utc")).toString(stamp));
        entry.insert(QStringLiteral("updated_at_utc"), stamp);
        reflection = entry;
    }
    run.insert(QStringLiteral("reflection"), reflection);
    m_runs.replace(index, run);

    QJsonObject result;
    result.insert(QStringLiteral("run_id"), runId);
    result.insert(QStringLiteral("reflection"), reflection);
    result.insert(QStringLiteral("run"), run);
    return result;
}

QJsonObject MockBackend::reflectionSummary(int recentLimit) const
{
    const int limit = qBound(0, recentLimit, 20);

    QList<QJsonObject> withReflection;
    QList<QJsonObject> pending;
    for (const auto &value : m_runs) {
        const QJsonObject run = value.toObject();
        if (isSoftDeleted(run))
            continue;
        const bool completed =
            run.value(QStringLiteral("result")).toString() == QLatin1String("COMPLETED");
        if (run.value(QStringLiteral("reflection")).isObject())
            withReflection.append(run);
        else if (completed)
            pending.append(run);
    }

    // recent: newest reflection first; next_pending: newest matched run first, a run with no
    // match time last. Ties go to the lower run_id (RunReflectionRepository.GetSummary).
    const auto reflectionStamp = [](const QJsonObject &run) {
        return run.value(QStringLiteral("reflection"))
            .toObject()
            .value(QStringLiteral("updated_at_utc"))
            .toString();
    };
    std::ranges::stable_sort(withReflection,
                     [&](const QJsonObject &a, const QJsonObject &b) {
                         if (reflectionStamp(a) != reflectionStamp(b))
                             return reflectionStamp(a) > reflectionStamp(b);
                         return a.value(QStringLiteral("run_id")).toString()
                                < b.value(QStringLiteral("run_id")).toString();
                     });
    std::ranges::stable_sort(pending,
                     [](const QJsonObject &a, const QJsonObject &b) {
                         const QString matchedA = a.value(QStringLiteral("matched_at_utc")).toString();
                         const QString matchedB = b.value(QStringLiteral("matched_at_utc")).toString();
                         if (matchedA.isEmpty() != matchedB.isEmpty())
                             return matchedB.isEmpty();
                         if (matchedA != matchedB)
                             return matchedA > matchedB;
                         return a.value(QStringLiteral("run_id")).toString()
                                < b.value(QStringLiteral("run_id")).toString();
                     });

    QJsonArray recent;
    for (int i = 0; i < qMin(limit, static_cast<int>(withReflection.size())); ++i) {
        QJsonObject entry;
        entry.insert(QStringLiteral("run"), withReflection.at(i));
        entry.insert(QStringLiteral("reflection"),
                     withReflection.at(i).value(QStringLiteral("reflection")));
        recent.append(entry);
    }

    QJsonObject result;
    result.insert(QStringLiteral("reflection_count"), static_cast<int>(withReflection.size()));
    result.insert(QStringLiteral("pending_completed_count"), static_cast<int>(pending.size()));
    result.insert(QStringLiteral("recent"), recent);
    result.insert(QStringLiteral("next_pending"),
                  pending.isEmpty() ? QJsonValue(QJsonValue::Null)
                                    : QJsonValue(pending.first()));
    return result;
}

// ---------------------------------------------------------------------------
// Live events of mutations
// ---------------------------------------------------------------------------

void MockBackend::emitRunEventLater(bool created, const QJsonObject &run)
{
    QTimer::singleShot(0, this, [this, created, run] {
        // LiveEventBus.SchemaEventType / KindToken for RunCreated and RunUpdated.
        QVariantMap event = created
            ? liveEventEnvelope(QStringLiteral("RunStarted"), QStringLiteral("run_created"))
            : liveEventEnvelope(QStringLiteral("RunUpdated"), QStringLiteral("run_updated"));
        event.insert(QStringLiteral("run"), run.toVariantMap());
        Q_EMIT liveEvent(event);
    });
}

void MockBackend::publishMutationEvents(const QString &messageType, const QJsonObject &result)
{
    // A replay never gets here: requestWithId answers it from the stored outcome.
    if (messageType == QLatin1String("CreateManualRun") || messageType == QLatin1String("CorrectRun")
        || messageType == QLatin1String("SoftDeleteRun") || messageType == QLatin1String("RestoreRun")
        || messageType == QLatin1String("UndoRevision")) {
        // MessageDispatcher.PublishAndRender.
        emitRunEventLater(messageType == QLatin1String("CreateManualRun"), result.value(QStringLiteral("run")).toObject());
        emitStatsInvalidatedLater(QStringLiteral("记录已变更，统计需要重新查询。"));
    } else if (messageType == QLatin1String("SetRunReflection")) {
        // ReflectionHandlers.Set.
        emitRunEventLater(false, result.value(QStringLiteral("run")).toObject());
        emitStatsInvalidatedLater(QStringLiteral("reflection_changed"));
    } else if (messageType == QLatin1String("CommitRunImport")) {
        // RunImportHandlers.Commit: a resent commit, or one that imported nothing, says nothing.
        if (!result.value(QStringLiteral("replayed")).toBool() && result.value(QStringLiteral("imported_count")).toInt() > 0)
            emitStatsInvalidatedLater(QStringLiteral("records_imported"));
    } else if (messageType == QLatin1String("BatchMutateRuns")) {
        // MessageDispatcher.BatchMutateRuns, whatever the action - assign_profile and move_region
        // included.
        emitStatsInvalidatedLater(QStringLiteral("历史记录已批量更新，请重新查询。"));
    }
}

// ---------------------------------------------------------------------------
// Dispatch
// ---------------------------------------------------------------------------

MockBackend::CollectorSentence MockBackend::collectorSentence(const char *key, const QVariantMap &args)
{
    // A key the catalogue does not have would send an empty sentence.
    Q_ASSERT_X(collector_text::knows(QString::fromUtf8(key)), "MockBackend", key);
    const QVariantMap ref = collector_text::textRef(key, args);
    return {.chinese = collector_text::chinese(ref), .ref = QJsonObject::fromVariantMap(ref)};
}

QJsonObject MockBackend::refuseWith(QString *errorCode, QString *errorMessage, const QString &code,
                                    const char *key, const QVariantMap &args)
{
    const CollectorSentence sentence = collectorSentence(key, args);
    *errorCode = code;
    *errorMessage = sentence.chinese;
    m_errorRef = sentence.ref;
    m_errorRefMessage = sentence.chinese;
    return {};
}

BackendReply *MockBackend::requestWithId(const QString &messageType, const QJsonObject &payload,
                                         const QString &requestId)
{
    if (requestId.isEmpty())
        return request(messageType, payload);
    // RunMutationService.ApplySnapshot: the stored outcome of an applied request answers its
    // replay; a different request under the same id is refused, never answered as applied.
    const QByteArray fingerprint =
        messageType.toUtf8() + QByteArrayLiteral("\n") + QJsonDocument(payload).toJson(QJsonDocument::Compact);
    const auto applied = m_appliedRequests.constFind(requestId);
    if (applied != m_appliedRequests.constEnd() && isReplayableMutation(messageType)) {
        auto *reply = new BackendReply(requestId, messageType, this);
        if (applied->fingerprint == fingerprint) {
            QJsonObject replay = applied->result;
            replay.insert(QStringLiteral("idempotent_replay"), true);
            deliver(reply, replay, {}, {}, {}, {});
        } else {
            QString errorCode;
            QString errorMessage;
            const char *reusedKey = "idempotency.request_reused";
            if (messageType == QLatin1String("BatchMutateRuns"))
                reusedKey = "history.batch.request_reused";
            else if (isCharacterProfileMessage(messageType))
                reusedKey = "profile.request_reused";
            else if (messageType == QLatin1String("ResolveCharacterIdentity"))
                reusedKey = "identity.request_reused";
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_IDEMPOTENCY_CONFLICT"), reusedKey);
            const QJsonObject errorRef = m_errorRef;
            m_errorRef = {};
            m_errorRefMessage.clear();
            deliver(reply, {}, errorCode, errorMessage,
                    {{QStringLiteral("conflict"), QStringLiteral("idempotency")}}, errorRef);
        }
        return reply;
    }
    m_requestId = requestId;
    m_requestFingerprint = fingerprint;
    BackendReply *reply = request(messageType, payload);
    m_requestId.clear();
    m_requestFingerprint.clear();
    return reply;
}

void MockBackend::deliver(BackendReply *reply, const QJsonObject &result, const QString &errorCode,
                          const QString &errorMessage, const QJsonObject &errorDetails,
                          const QJsonObject &errorRef)
{
    // Deliver on the next event-loop turn so callers always observe the same
    // asynchronous behaviour as the real IPC backend - or later, when a test
    // asked for this type's answer to be held back (setReplyDelay).
    const bool failed = !errorCode.isEmpty();
    const int delay = m_replyDelays.value(reply->messageType(), m_replyDelays.value(QString(), 0));
    QTimer::singleShot(delay, reply, [reply, failed, result, errorCode, errorMessage, errorDetails, errorRef] {
        if (failed)
            reply->fail(errorCode, errorMessage, errorDetails, errorRef);
        else
            reply->succeed(result);
    });
}

BackendReply *MockBackend::request(const QString &messageType, const QJsonObject &wirePayload)
{
    auto *reply = new BackendReply(m_requestId.isEmpty() ? ipc::newRequestId() : m_requestId,
                                   messageType, this);

    QString errorCode;
    QString errorMessage;
    QJsonObject errorDetails;
    QJsonObject result;
    bool handled = true;
    QJsonObject payload = wirePayload;
    if (!resolveHistorySelection(messageType, payload, &errorCode, &errorMessage)) {
        // The Collector's own sentence and its reference (audit 2026-11-26 J-3).
        const QJsonObject errorRef = m_errorRef;
        m_errorRef = {};
        m_errorRefMessage.clear();
        deliver(reply, {}, errorCode, errorMessage, {}, errorRef);
        return reply;
    }
    const QJsonValue requestedRegion = payload.value(QStringLiteral("filter")).toObject().value(QStringLiteral("region"));
    if (!requestedRegion.isUndefined() && !requestedRegion.isNull()
        && (!requestedRegion.isString() || !isRegion(requestedRegion.toString()))) {
        deliver(reply, {}, QStringLiteral("ERR_BAD_REQUEST"),
                QStringLiteral("区服筛选必须是 CN、TC、GLOBAL、UNKNOWN 或留空。"), {}, {});
        return reply;
    }
    if (refusedProfileFilter(payload.value(QStringLiteral("filter")).toObject(), &errorCode, &errorMessage)) {
        const QJsonObject errorRef = m_errorRef;
        m_errorRef = {};
        m_errorRefMessage.clear();
        deliver(reply, {}, errorCode, errorMessage, {}, errorRef);
        return reply;
    }

    // RequestParsers.Paging (PayloadReader.Int), for QueryRuns and the two paged statistics
    // tables: omitted or null is the default, anything else must be an integer in range - page
    // from 1, page_size 1 to 200 - and is refused, never clamped. A page past the end is
    // answered, empty (RunRepository.Query).
    const auto refusedPaging = [&] {
        for (const auto &[field, maximum] : {std::pair<const char *, qint64>{"page", std::numeric_limits<int>::max()},
                                             std::pair<const char *, qint64>{"page_size", 200}}) {
            const QJsonValue value = payload.value(QLatin1String(field));
            if (value.isUndefined() || value.isNull())
                continue;
            const QVariantMap name{{QStringLiteral("field"), QString::fromLatin1(field)}};
            if (!value.isDouble() || value.toDouble() != std::floor(value.toDouble())) {
                refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"),
                           "ipc.field.not_integer", name);
                return true;
            }
            if (value.toDouble() < 1.0 || value.toDouble() > static_cast<double>(maximum)) {
                QVariantMap range = name;
                range.insert(QStringLiteral("min"), 1);
                range.insert(QStringLiteral("max"), maximum);
                refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"),
                           "ipc.field.out_of_range", range);
                return true;
            }
        }
        return false;
    };

    if (unsupportedCaptureRegion()
        && (messageType == QLatin1String("ConfirmCalibration") || messageType == QLatin1String("DiscardCalibration")
            || isSharedCalibrationMessage(messageType))) {
        deliver(reply, {}, QStringLiteral("ERR_CALIBRATION_NOT_READY"),
                QStringLiteral("所选区服没有可用的模拟校准模板。"), {}, {});
        return reply;
    }

    if (messageType == QLatin1String("GetVersion")) {
        result.insert(QStringLiteral("collector_version"), QStringLiteral("0.2.2-mock"));
        result.insert(QStringLiteral("protocol_version"), ipc::kProtocolVersion);
        result.insert(QStringLiteral("build_id"), QStringLiteral("phase1-mock"));
    } else if (messageType == QLatin1String("GetStatus")) {
        result = collectorStatus();
    } else if (messageType == QLatin1String("GetCaptureStatus")
               || messageType == QLatin1String("RescanCapturePaths")) {
        result = captureStatus();
    } else if (messageType == QLatin1String("GetCaptureValidationStatus")) {
        result = captureValidationStatus();
    } else if (messageType == QLatin1String("GetProtocolProfileStatus")) {
        const bool candidate = captureSettings().value(QStringLiteral("candidate_validation_enabled")).toBool();
        // $defs/ProtocolProfileStatus is additionalProperties: false; evidence_note says the
        // profile is synthetic.
        result.insert(QStringLiteral("status"), candidate
                          ? QStringLiteral("UNSUPPORTED_BUILD") : QStringLiteral("UNVERIFIED"));
        result.insert(QStringLiteral("profile_id"), candidate
                          ? QJsonValue(QJsonValue::Null) : QJsonValue(QStringLiteral("cn/2026.08.12")));
        result.insert(QStringLiteral("region"), QStringLiteral("CN"));
        result.insert(QStringLiteral("game_build"), candidate
                          ? QStringLiteral("2026.08.05.0000.0000")
                          : QStringLiteral("2026.08.12.0000.0000"));
        result.insert(QStringLiteral("verified_at_utc"), candidate
                          ? QJsonValue(QJsonValue::Null) : QJsonValue(isoUtc(m_now.addDays(-23))));
        result.insert(QStringLiteral("evidence_note"),
                      QString::fromUtf8("模拟数据：仅离线合成事件，"
                                        "从未针对真实流量校验。"));
        result.insert(QStringLiteral("message"), QJsonValue(QJsonValue::Null));
        if (captureRegion() == QLatin1String("GLOBAL")) {
            // The Global client of captureStatus(): the shipped global.2026.11.03 records it.
            result.insert(QStringLiteral("region"), QStringLiteral("GLOBAL"));
            result.insert(QStringLiteral("game_build"), captureStatus().value(QStringLiteral("game_build")));
            if (!candidate)
                result.insert(QStringLiteral("profile_id"), QString::fromLatin1(kRecordedGlobalProfile));
        }
        if (unsupportedCaptureRegion()) {
            result.insert(QStringLiteral("status"), QStringLiteral("UNSUPPORTED_BUILD"));
            result.insert(QStringLiteral("region"), captureRegion());
            result.insert(QStringLiteral("profile_id"), QJsonValue(QJsonValue::Null));
            result.insert(QStringLiteral("game_build"), captureStatus().value(QStringLiteral("game_build")));
            result.insert(QStringLiteral("verified_at_utc"), QJsonValue(QJsonValue::Null));
            // LiveProtocolPipeline.ProfileUnavailableText: no profile records anything for the region.
            const CollectorSentence unsupported = collectorSentence("profile.unavailable.region_unsupported");
            result.insert(QStringLiteral("message"), unsupported.chinese);
            result.insert(QStringLiteral("message_ref"), unsupported.ref);
        }
    } else if (messageType == QLatin1String("GetCaptureSettings")) {
        result = captureSettings();
    } else if (messageType == QLatin1String("UpdateCaptureSettings")) {
        result = applyCaptureSettings(payload, &errorCode, &errorMessage);
    } else if (messageType == QLatin1String("ListCaptureAdapters")) {
        QJsonObject adapter;
        adapter.insert(QStringLiteral("adapter_id"), QStringLiteral("Ethernet"));
        adapter.insert(QStringLiteral("description"), QStringLiteral("Intel(R) Ethernet"));
        adapter.insert(QStringLiteral("friendly_name"), QStringLiteral("Ethernet"));
        adapter.insert(QStringLiteral("ipv4_addresses"), QJsonArray{QStringLiteral("192.168.1.23")});
        adapter.insert(QStringLiteral("is_loopback"), false);
        adapter.insert(QStringLiteral("is_up"), true);
        adapter.insert(QStringLiteral("recommended"), !m_adapterUndetermined);
        QJsonArray adapters{adapter};
        if (m_adapterUndetermined) {
            // The accelerator card beside the house's: as far as the Collector
            // can see neither carries the game, so it recommends neither.
            adapters.append(QJsonObject{
                {QStringLiteral("adapter_id"), QStringLiteral("Accelerator")},
                {QStringLiteral("description"), QStringLiteral("TAP-Windows Adapter V9")},
                {QStringLiteral("friendly_name"), QStringLiteral("以太网 2")},
                {QStringLiteral("ipv4_addresses"), QJsonArray{QStringLiteral("10.8.0.x")}},
                {QStringLiteral("is_loopback"), false},
                {QStringLiteral("is_up"), true},
                {QStringLiteral("recommended"), false}});
        }
        result.insert(QStringLiteral("npcap_installed"), !m_npcapMissing);
        result.insert(QStringLiteral("npcap_version"),
                      m_npcapMissing ? QJsonValue(QJsonValue::Null)
                                     : QJsonValue(QStringLiteral("1.79")));
        const CollectorSentence guidance = collectorSentence("capture.npcap.not_installed");
        result.insert(QStringLiteral("install_hint"),
                      m_npcapMissing ? QJsonValue(guidance.chinese) : QJsonValue(QJsonValue::Null));
        result.insert(QStringLiteral("install_hint_ref"),
                      m_npcapMissing ? QJsonValue(guidance.ref) : QJsonValue(QJsonValue::Null));
        result.insert(QStringLiteral("adapters"), m_npcapMissing ? QJsonArray() : adapters);
    } else if (messageType == QLatin1String("SelectGameProcess")) {
        bool found = false;
        const QJsonArray gameProcesses = captureStatus().value(QStringLiteral("game_processes")).toArray();
        for (const auto &value : gameProcesses) {
            const auto choice = value.toObject();
            if (choice.value(QStringLiteral("process_id")) == payload.value(QStringLiteral("process_id"))
                && choice.value(QStringLiteral("selection_token")) == payload.value(QStringLiteral("selection_token")))
                found = true;
        }
        if (!found) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_FFXIV_NOT_RUNNING"),
                       "capture.select.game_exited");
        } else {
            m_selectedGameProcessId = payload.value(QStringLiteral("process_id")).toInt();
            result = captureStatus();
        }
    } else if (messageType == QLatin1String("StartCapture")) {
        if (m_npcapMissing) {
            // CaptureController: Npcap's own guidance, as GetStatus words it.
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_NPCAP_MISSING"), "capture.npcap.not_installed");
        } else if (m_capturing) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_CAPTURE_ALREADY_RUNNING"),
                       "capture.start.already_running");
        } else if (m_adapterUndetermined && payload.value(QStringLiteral("adapter_id")).toString().isEmpty()) {
            // CaptureController.ChooseAdapter: no card is recommended, and none is guessed.
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "capture.start.adapter_undetermined");
            errorDetails = {{QStringLiteral("adapters"), 2}};
        } else {
            m_capturing = true;
            result = captureStatus();
            const bool candidate = captureSettings().value(QStringLiteral("candidate_validation_enabled")).toBool();
            QTimer::singleShot(0, this, [this, candidate] {
                if (candidate || unsupportedCaptureRegion())
                    emitCaptureStatusChanged();
                else
                    emitStateChanged(currentRun().value(QStringLiteral("state")).toString());
            });
        }
    } else if (messageType == QLatin1String("StopCapture")) {
        if (!m_capturing) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_CAPTURE_NOT_RUNNING"),
                       "capture.stop.not_running");
        } else {
            // MentorRunStateMachine: a stopped capture interrupts a run inside its duty and
            // cancels one only matched. Nothing in flight finishes nothing.
            const QString liveState = currentRun().value(QStringLiteral("state")).toString();
            QString terminal;
            if (liveState == QLatin1String("ENTERED_DUTY"))
                terminal = QStringLiteral("INTERRUPTED");
            else if (liveState == QLatin1String("MENTOR_MATCHED"))
                terminal = QStringLiteral("CANCELLED_BEFORE_ENTRY");
            if (!terminal.isEmpty())
                finishLiveRun(terminal);
            m_capturing = false;
            result = captureStatus();
            QTimer::singleShot(0, this, [this, terminal] {
                if (terminal.isEmpty()) {
                    emitCaptureStatusChanged();
                } else {
                    // Both halves, exactly as the bus publishes them: the
                    // terminal announcement hangs off RunFinished.
                    emitStateChanged(terminal);
                    emitRunFinished(terminal);
                }
            });
        }
    } else if (messageType == QLatin1String("StartCaptureValidation")) {
        // CaptureValidationController.Start, in its order: one session at a time, the capture
        // resources free, then Npcap.
        const bool active = m_validationState == QLatin1String("WAITING")
                            || m_validationState == QLatin1String("RECORDING")
                            || m_validationState == QLatin1String("STOPPING");
        if (active) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "capture.validation.still_running");
        } else if (m_capturing && !m_npcapMissing) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "capture.ownership_busy");
        } else if (m_npcapMissing) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_NPCAP_MISSING"),
                       "capture.validation.npcap_unavailable");
        } else {
            m_validationState = QStringLiteral("WAITING");
            m_validationIdentityProbe = payload.value(QStringLiteral("identity_probe")).toBool();
            m_validationIdentitySteps.clear();
            result = captureValidationStatus();
        }
    } else if (messageType == QLatin1String("AddCaptureValidationMarker")) {
        // CaptureTraceMarkerText: the events of one run and the identity round's steps; a step
        // belongs to an identity round only.
        static const QStringList events{QStringLiteral("queued"), QStringLiteral("pop"), QStringLiteral("entered"),
                                        QStringLiteral("victory"), QStringLiteral("left")};
        static const QStringList identity{QStringLiteral("character_a"), QStringLiteral("character_b"),
                                          QStringLiteral("character_a_again"), QStringLiteral("after_teleport"),
                                          QStringLiteral("after_duty")};
        const QString marker = payload.value(QStringLiteral("marker")).toString();
        const QString separator = QStringLiteral(" / ");
        if (!events.contains(marker) && !identity.contains(marker)) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "capture.validation.marker_invalid",
                       {{QStringLiteral("markers"), QStringList(events + identity).join(separator)}});
        } else if (m_validationState != QLatin1String("RECORDING")) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"),
                       "capture.validation.marker_not_recording");
        } else if (identity.contains(marker) && !m_validationIdentityProbe) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "capture.validation.marker_invalid",
                       {{QStringLiteral("markers"), events.join(separator)}});
        } else {
            m_lastValidationMarker = marker;
            if (identity.contains(marker))
                m_validationIdentitySteps.insert(m_lastValidationMarker);
            ++m_validationMarkerCount;
            result = captureValidationStatus();
        }
    } else if (messageType == QLatin1String("StopCaptureValidation")) {
        if (m_validationState == QLatin1String("WAITING"))
            m_validationState = QStringLiteral("CANCELLED");
        else if (m_validationState == QLatin1String("RECORDING"))
            m_validationState = QStringLiteral("COMPLETED");
        result = captureValidationStatus();
    } else if (messageType == QLatin1String("ConfirmCalibration")) {
        result = applyCalibrationVerdicts(payload, &errorCode, &errorMessage);
    } else if (messageType == QLatin1String("DiscardCalibration")) {
        ++m_discardCalibrationCount;
        m_lastDiscardCalibration = payload;
        // CalibrationHandlers.Discard / LiveProtocolPipeline.DiscardCalibration.
        const bool retire = payload.value(QStringLiteral("retire_local_profile")).toBool();
        const bool restore = payload.value(QStringLiteral("restore_local_profile")).toBool();
        if (retire && restore) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "calibration.discard_conflict");
        } else if ((retire || restore)
                   && currentRun().value(QStringLiteral("state")).toString() != QLatin1String("IDLE")) {
            // RefuseWhileARunIsUnderWay: putting the profile in force away would cut the run short.
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_CALIBRATION_NOT_READY"),
                       "calibration.change_during_run");
        } else if (restore) {
            // The rollback: the retired file goes back and records again, so the fixture
            // returns to "a local profile is in force and nothing is being calibrated".
            if (!m_retiredLocalProfileAvailable) {
                refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_CALIBRATION_NOT_READY"),
                           "calibration.restore.nothing");
            } else {
                m_retiredLocalProfileAvailable = false;
                m_calibrationState = QStringLiteral("idle");
                result.insert(QStringLiteral("state"), QStringLiteral("IDLE"));
            }
        } else {
            // 重新校准 retires the local profile in force, which offers the rollback and arms
            // calibration again; 重新观察 alone keeps a profile in force recording and starts a
            // calibration under way over.
            const bool bound = localProfileBound();
            if (retire && bound) {
                m_retiredLocalProfileAvailable = true;
                m_calibrationState = QStringLiteral("observing");
            } else if (!bound && !m_calibrationState.isEmpty()) {
                m_calibrationState = QStringLiteral("observing");
            }
            // 重新观察 also forgets the player's refusal of shared calibration.
            if (m_sharedState == QLatin1String("user-rejected")
                || m_sharedState == QLatin1String("rejected"))
                m_sharedState = QStringLiteral("none");
            result.insert(QStringLiteral("state"), m_calibrationState.isEmpty()
                                                       ? QStringLiteral("IDLE") : m_calibrationState.toUpper());
        }
    } else if (isSharedCalibrationMessage(messageType)) {
        result = applySharedCalibration(messageType, payload, &errorCode, &errorMessage,
                                        &errorDetails);
    } else if (isSpeechMessage(messageType)) {
        result = applySpeech(messageType, payload, &errorCode, &errorMessage, &errorDetails);
    } else if (isUpdateDownloadMessage(messageType) && m_updateDownloadSupported) {
        // Without the feature the message falls through to the unknown-type refusal
        // below, as an older Collector refuses it.
        result = applyUpdateDownload(messageType, payload, &errorCode, &errorMessage, &errorDetails);
    } else if (messageType == QLatin1String("GetCurrentRun")) {
        result = currentRun();
    } else if (messageType == QLatin1String("SubscribeLiveEvents")) {
        result.insert(QStringLiteral("subscription_id"), ipc::newRequestId());
        result.insert(QStringLiteral("heartbeat_interval_ms"), 5000);
    } else if (messageType == QLatin1String("QueryRunCalendarDays")) {
        const QString month = payload.value(QStringLiteral("month")).toString();
        const QDate first = QDate::fromString(month + QStringLiteral("-01"), Qt::ISODate);
        bool valid = payload.value(QStringLiteral("month")).isString()
            && month.size() == 7 && first.isValid()
            && first.toString(QStringLiteral("yyyy-MM")) == month
            && (!payload.contains(QStringLiteral("filter")) || payload.value(QStringLiteral("filter")).isNull()
                || payload.value(QStringLiteral("filter")).isObject());
        for (auto it = payload.constBegin(); it != payload.constEnd(); ++it)
            if (it.key() != QLatin1String("month") && it.key() != QLatin1String("filter")) valid = false;
        const QStringList filterKeys{QStringLiteral("from_utc"), QStringLiteral("to_utc"),
            QStringLiteral("date_field"), QStringLiteral("content_id"), QStringLiteral("duty_category"),
            QStringLiteral("job_id"), QStringLiteral("result"), QStringLiteral("source"),
            QStringLiteral("corrected_only"), QStringLiteral("include_deleted"), QStringLiteral("deleted_only"),
            QStringLiteral("with_reflection"), QStringLiteral("pending_review"), QStringLiteral("text"), QStringLiteral("name_text"),
            QStringLiteral("name_exact"), QStringLiteral("reflection_text"), QStringLiteral("run_id"),
            QStringLiteral("history_from_day"), QStringLiteral("history_to_day"), QStringLiteral("joined_in_progress"),
            QStringLiteral("region"), QStringLiteral("profile_id"), QStringLiteral("profile_unassigned")};
        const QJsonObject filter = payload.value(QStringLiteral("filter")).toObject();
        for (auto it = filter.constBegin(); it != filter.constEnd(); ++it)
            if (!filterKeys.contains(it.key())) valid = false;
        if (!valid) {
            errorCode = QStringLiteral("ERR_BAD_REQUEST");
            errorMessage = QStringLiteral("日历查询需要有效的 YYYY-MM 月份和筛选对象。");
        } else { result = queryRunCalendarDaysPayload(payload);
}
    } else if (messageType == QLatin1String("QueryHistorySelection")) {
        result = queryHistorySelection(payload, &errorCode, &errorMessage);
    } else if (messageType == QLatin1String("StageHistorySelection")) {
        result = stageHistorySelection(payload, &errorCode, &errorMessage);
    } else if (messageType == QLatin1String("QueryRuns")) {
        if (!refusedPaging() && !refusedSort(payload, &errorCode, &errorMessage))
            result = queryRunsPayload(payload);
    } else if (messageType == QLatin1String("GetHistoryRetentionSettings")) {
        result.insert(QStringLiteral("retention_days"), m_historyRetentionDays);
    } else if (messageType == QLatin1String("UpdateHistoryRetentionSettings")) {
        const QJsonValue days = payload.value(QStringLiteral("retention_days"));
        if (!days.isDouble() || days.toDouble() != days.toInt(-1) || days.toInt(-1) < 0 || days.toInt(-1) > 36500) {
            // HistoryRetentionService.MaxRetentionDays.
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "history.retention_days_range",
                       {{QStringLiteral("max"), 36500}});
        } else {
            m_historyRetentionDays = days.toInt();
            result.insert(QStringLiteral("retention_days"), m_historyRetentionDays);
        }
    } else if (messageType == QLatin1String("SetDisplayTimeZone")) {
        // The Collector's SetDisplayTimeZone: null or "" follows the system; an id
        // the zone database does not know is refused and changes nothing.
        const QJsonValue requested = payload.value(QStringLiteral("time_zone"));
        const QString id = requested.toString().trimmed();
        const QTimeZone zone = id.isEmpty() ? QTimeZone(QTimeZone::LocalTime) : QTimeZone(id.toUtf8());
        // DisplayTimeZoneHandlers' refusals, with the catalogue sentences (audit 2026-11-26 J-3).
        const QVariantMap field{{QStringLiteral("field"), QStringLiteral("time_zone")}};
        if (!payload.contains(QStringLiteral("time_zone"))) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.missing", field);
        } else if (!(requested.isNull() || requested.isString())) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.not_string", field);
        } else if (!zone.isValid()) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.request.time_zone_unknown");
        } else {
            m_displayZone = zone;
            result.insert(QStringLiteral("time_zone"),
                          id.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(id));
            result.insert(QStringLiteral("utc_offset_minutes"),
                          QDateTime::currentDateTimeUtc().toTimeZone(zone).offsetFromUtc() / 60);
        }
    } else if (messageType == QLatin1String("GetPendingImageCleanup")) {
        QJsonArray ids;
        const auto pending = m_pendingImageCleanup.mid(0, 2000);
        for (const QString &id : pending) ids.append(id);
        result.insert(QStringLiteral("run_ids"), ids);
    } else if (messageType == QLatin1String("AcknowledgeImageCleanup")) {
        qsizetype acknowledged = 0;
        const QJsonArray runIds = payload.value(QStringLiteral("run_ids")).toArray();
        for (const auto &id : runIds)
            acknowledged += m_pendingImageCleanup.removeAll(id.toString());
        result.insert(QStringLiteral("acknowledged_count"), acknowledged);
    } else if (isCharacterProfileMessage(messageType)) {
        result = applyCharacterProfile(messageType, payload, &errorCode, &errorMessage, &errorDetails);
    } else if (messageType == QLatin1String("DutyCommunity")) {
        result = dutyCommunityResult(payload);
        result.insert(QStringLiteral("app_configured"), m_communityGithubConfigured);
    } else if (messageType == QLatin1String("MentorPool")) {
        result = mentorPoolResult(payload, &errorCode, &errorMessage);
    } else if (messageType == QLatin1String("ResolveCharacterIdentity")) {
        result = resolveCharacterIdentity(payload, &errorCode, &errorMessage);
    } else if (messageType == QLatin1String("BatchMutateRuns") && payload.contains(QStringLiteral("selection_id"))
               && currentRun().value(QStringLiteral("state")).toString() != QLatin1String("IDLE")) {
        // RunMutationService.BatchMutateRuns: a staged batch (every action) waits while a run is in
        // flight - retryable, nothing changed. The mock's live run is the one currentRun() reports.
        refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_DB_BUSY"), "history.batch.run_in_progress");
    } else if (messageType == QLatin1String("PreviewRunRegionMigration")) {
        result = assignRunsToProfile(payload, &errorCode, &errorMessage, &errorDetails, true);
    } else if (messageType == QLatin1String("BatchMutateRuns")
               && (payload.value(QStringLiteral("action")).toString() == QLatin1String("assign_profile")
                   || payload.value(QStringLiteral("action")).toString() == QLatin1String("move_region"))) {
        result = assignRunsToProfile(payload, &errorCode, &errorMessage, &errorDetails);
    } else if (messageType == QLatin1String("BatchMutateRuns")) {
        const QString action = payload.value(QStringLiteral("action")).toString();
        const QString reason = payload.value(QStringLiteral("reason")).toString().trimmed();
        const QJsonArray targets = payload.value(QStringLiteral("runs")).toArray();
        QSet<QString> seen;
        if ((action != QLatin1String("soft_delete") && action != QLatin1String("restore") && action != QLatin1String("purge"))
            || reason.isEmpty() || reason.size() > RunFormValidator::kMaxReasonLength || targets.isEmpty()
            || (!payload.contains(QStringLiteral("selection_id")) && targets.size() > kInlineHistorySelectionLimit)
            || payload.contains(QStringLiteral("profile_id"))) {
            errorCode = QStringLiteral("ERR_BAD_REQUEST");
            errorMessage = tr("批量操作、原因或记录数量无效。");
        }
        for (const auto &target : targets) {
            if (!errorCode.isEmpty()) break;
            const QString id = target.toObject().value(QStringLiteral("run_id")).toString();
            const int index = indexOfRun(id);
            if (seen.contains(id) || index < 0) {
                errorCode = index < 0 ? QStringLiteral("ERR_NOT_FOUND") : QStringLiteral("ERR_BAD_REQUEST");
                errorMessage = tr("记录不存在或重复，本批未应用。");
                break;
            }
            seen.insert(id);
            const QJsonObject run = m_runs.at(index).toObject();
            if (target.toObject().value(QStringLiteral("expected_revision")).toInt(-1) != run.value(QStringLiteral("revision")).toInt()) {
                errorCode = QStringLiteral("ERR_REVISION_CONFLICT");
                errorMessage = tr("记录已更新，请重新勾选，本批未应用。");
            } else if (action == QLatin1String("soft_delete") && isSoftDeleted(run)) {
                // RunMutationService.BatchMutateRuns: the Collector's own codes and sentences.
                refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_ALREADY_DELETED"),
                           "history.batch.already_deleted");
            } else if (action != QLatin1String("soft_delete") && !isSoftDeleted(run)) {
                refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_NOT_DELETED"),
                           "history.batch.not_deleted");
            }
        }
        if (errorCode.isEmpty()) {
            const QJsonArray beforeRuns = m_runs;
            const QJsonArray beforeRevisions = m_revisions;
            const QStringList beforeCleanup = m_pendingImageCleanup;
            QJsonArray changed;
            for (const auto &target : targets) {
                const QString id = target.toObject().value(QStringLiteral("run_id")).toString();
                if (action == QLatin1String("purge")) {
                    m_runs.removeAt(indexOfRun(id));
                    for (qsizetype index = m_revisions.size() - 1; index >= 0; --index)
                        if (m_revisions[index].toObject().value(QStringLiteral("run_id")).toString() == id) m_revisions.removeAt(index);
                    if (!m_pendingImageCleanup.contains(id)) m_pendingImageCleanup.append(id);
                } else {
                    QJsonObject single = target.toObject();
                    single.insert(QStringLiteral("reason"), reason);
                    applyMutation(action == QLatin1String("restore") ? QStringLiteral("RestoreRun") : QStringLiteral("SoftDeleteRun"), single, &errorCode, &errorMessage,
                                  &errorDetails);
                    if (!errorCode.isEmpty()) break;
                }
                changed.append(id);
            }
            if (!errorCode.isEmpty()) {
                m_runs = beforeRuns; m_revisions = beforeRevisions; m_pendingImageCleanup = beforeCleanup;
            } else {
                result = {{QStringLiteral("changed_count"), changed.size()}, {QStringLiteral("run_ids"), changed},
                          {QStringLiteral("action"), action}, {QStringLiteral("idempotent_replay"), false}};
            }
        }
    } else if (messageType == QLatin1String("QueryCandidateObservations")) {
        result = queryCandidatePayload(payload, &errorCode, &errorMessage);
    } else if (messageType == QLatin1String("ReviewCandidateObservation")) {
        result = reviewCandidatePayload(payload, &errorCode, &errorMessage);
    } else if (messageType == QLatin1String("ExportCandidateEvidence")) {
        m_lastCandidateExportRequest = payload;
        const auto key = QStringLiteral("candidate_round_id");
        if (payload.contains(key) && (!isUuid(payload.value(key))
                                      || payload.value(key).toString().toLower() != m_captureSettings.value(key).toString()
                                      || m_candidatePlayerRoundActive)) {
            errorCode = QStringLiteral("ERR_BAD_REQUEST");
            errorMessage = QStringLiteral("该轮候选采证已无法确认。请返回页面检查采证状态。");
        } else {
            result = exportCandidatePayload(payload);
        }
    } else if (messageType == QLatin1String("GetRunRevisions")) {
        // MessageDispatcher.GetRunRevisions + RunRevisionRepository.ListForRun:
        // oldest first, page / page_size defaulting to 1 / 50 and refused out
        // of range, the page asked for even when it is past the end, and an
        // unknown run is ERR_NOT_FOUND (review DT1-X1).
        const QString runId = payload.value(QStringLiteral("run_id")).toString();
        const int page = payload.value(QStringLiteral("page")).toInt(1);
        const int pageSize = payload.value(QStringLiteral("page_size")).toInt(50);
        if (indexOfRun(runId) < 0) {
            errorCode = QStringLiteral("ERR_NOT_FOUND");
            errorMessage = QStringLiteral("找不到该记录，请刷新列表后重试。");
        } else if (page < 1 || pageSize < 1 || pageSize > 200) {
            errorCode = QStringLiteral("ERR_BAD_REQUEST");
            errorMessage = QStringLiteral("page 必须大于等于 1，page_size 必须在 1 到 200 之间。");
        } else {
            QList<QJsonObject> chain;
            for (const auto &value : std::as_const(m_revisions)) {
                if (value.toObject().value(QStringLiteral("run_id")).toString() == runId)
                    chain.append(value.toObject());
            }
            std::ranges::stable_sort(chain, [](const QJsonObject &a, const QJsonObject &b) {
                return a.value(QStringLiteral("revision")).toInt()
                       < b.value(QStringLiteral("revision")).toInt();
            });
            QJsonArray items;
            const qint64 first = static_cast<qint64>(page - 1) * pageSize;
            for (qint64 i = first; i < qMin(static_cast<qint64>(chain.size()), first + pageSize); ++i)
                items.append(chain.at(static_cast<int>(i)));
            QJsonObject pageInfo;
            pageInfo.insert(QStringLiteral("page"), page);
            pageInfo.insert(QStringLiteral("page_size"), pageSize);
            pageInfo.insert(QStringLiteral("total"), static_cast<int>(chain.size()));
            result.insert(QStringLiteral("items"), items);
            result.insert(QStringLiteral("page_info"), pageInfo);
        }
    } else if (messageType == QLatin1String("GetRunEvents")) {
        const QString runId = payload.value(QStringLiteral("run_id")).toString();
        if (indexOfRun(runId) < 0) {
            errorCode = QStringLiteral("ERR_NOT_FOUND");
            errorMessage = QStringLiteral("找不到该记录，请刷新列表后重试。");
        } else {
            result.insert(QStringLiteral("run_id"), runId);
            result.insert(QStringLiteral("events"), runEvents(runId));
        }
    } else if (messageType == QLatin1String("GetDashboardStats")) {
        // RequestParsers.TrendTimeZone (audit 2026-12-06, J-1): left out, the legacy UTC series;
        // null, the display zone SetDisplayTimeZone holds; an id, that zone. An id the zone
        // database does not know, or a blank one, costs only the calendar: the trend is cut in
        // the display zone and says so with time_zone_unresolved. Only a value of the wrong
        // shape is refused, like any other field.
        const QString zoneKey = QStringLiteral("trend_time_zone");
        const QJsonValue requestedZone = payload.value(zoneKey);
        const QVariantMap field{{QStringLiteral("field"), zoneKey}};
        QTimeZone zone;
        bool unresolved = false;
        if (requestedZone.isNull()) {
            zone = m_displayZone;
        } else if (requestedZone.isString()) {
            const QString id = requestedZone.toString();
            zone = id.trimmed().isEmpty() ? QTimeZone() : QTimeZone(id.trimmed().toUtf8());
            unresolved = !zone.isValid();
            if (unresolved)
                zone = m_displayZone;
        }
        if (!requestedZone.isUndefined() && !requestedZone.isNull() && !requestedZone.isString()) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.not_string", field);
        } else if (requestedZone.toString().size() > kMaxTimeZoneIdLength) {
            refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.field.too_long",
                       {{QStringLiteral("field"), zoneKey}, {QStringLiteral("max"), kMaxTimeZoneIdLength}});
        } else {
            result = dashboardStats(payload.value(QStringLiteral("filter")).toObject(),
                                    payload.value(QStringLiteral("trend_granularity")).toString(), zone);
            if (unresolved) {
                QJsonObject trend = result.value(QStringLiteral("trend")).toObject();
                trend.insert(QStringLiteral("time_zone_unresolved"), true);
                result.insert(QStringLiteral("trend"), trend);
            }
        }
    } else if (messageType == QLatin1String("GetResultStats")) {
        result = resultStats(payload.value(QStringLiteral("filter")).toObject());
    } else if (messageType == QLatin1String("GetDungeonStats") || messageType == QLatin1String("GetJobStats")) {
        // MessageDispatcher.PagedStats: the paging refusals of QueryRuns, then StatsSorting.Read.
        if (!refusedPaging() && !refusedStatsSort(payload, &errorCode, &errorMessage))
            result = pagedStats(messageType, payload);
    } else if (messageType == QLatin1String("UndoRevision")
               || messageType == QLatin1String("CreateManualRun")
               || messageType == QLatin1String("CorrectRun")
               || messageType == QLatin1String("SoftDeleteRun")
               || messageType == QLatin1String("RestoreRun")
               || messageType == QLatin1String("UpdateAchievementBaseline")) {
        result = applyMutation(messageType, payload, &errorCode, &errorMessage, &errorDetails);
    } else if (messageType == QLatin1String("SetRunReflection")) {
        result = applyReflection(payload, &errorCode, &errorMessage);
    } else if (messageType == QLatin1String("PreviewRunImport")) {
        result = previewRunImport(payload, &errorCode, &errorMessage);
    } else if (messageType == QLatin1String("CommitRunImport")) {
        result = commitRunImport(payload, &errorCode, &errorMessage);
    } else if (messageType == QLatin1String("GetCalibrationEvidence")
               || messageType == QLatin1String("GetTemplateObservation")) {
        result = calibrationEvidence(messageType, payload, &errorCode, &errorMessage);
    } else if (messageType == QLatin1String("GetReflectionSummary")) {
        const QJsonValue limit = payload.value(QStringLiteral("recent_limit"));
        result = reflectionSummary(limit.isDouble() ? limit.toInt() : 3);
    } else if (messageType == QLatin1String("ExportCsv")
               || messageType == QLatin1String("ExportJson")) {
        // RunExporter.LoadPages reads the same filter and the same RunSort QueryRuns takes
        // (contracts/CHANGELOG.md 2026-11-03). The mock writes no file, so the order only
        // decides which rows would come first; the refusals are the Collector's.
        if (!refusedSort(payload, &errorCode, &errorMessage)) {
            result.insert(QStringLiteral("target_path"),
                          payload.value(QStringLiteral("target_path")));
            const qsizetype count = sortedRuns(payload.value(QStringLiteral("filter")).toObject(),
                                               payload.value(QStringLiteral("sort")).toObject()).size();
            const auto requested = payload.value(QStringLiteral("filter")).toObject()
                                       .value(QStringLiteral("run_id")).toArray().size();
            if (payload.contains(QStringLiteral("selection_id")) && count != requested) {
                errorCode = QStringLiteral("ERR_NOT_FOUND");
                errorMessage = tr("有选中的记录已不存在，请重新勾选。");
            }
            result.insert(QStringLiteral("row_count"), count);
            result.insert(QStringLiteral("byte_count"), count * 240);
            result.insert(QStringLiteral("completed_at_utc"),
                          isoUtc(QDateTime::currentDateTimeUtc()));
        }
    } else if (messageType == QLatin1String("BackupDatabase")) {
        // MessageDispatcher.BackupDatabase: without a target_path (the Desktop never sends one)
        // the managed backup folder beside the database. The mock writes no file there.
        const QDateTime completed = QDateTime::currentDateTimeUtc();
        const QString managed = QDir(dataDirectory()).filePath(
            QStringLiteral("backups/mentor_recorder-%1.db").arg(completed.toString(QStringLiteral("yyyyMMdd-HHmmss"))));
        result.insert(QStringLiteral("target_path"), payload.value(QStringLiteral("target_path")).toString(managed));
        result.insert(QStringLiteral("byte_count"), 2411520);
        result.insert(QStringLiteral("completed_at_utc"), isoUtc(completed));
        result.insert(QStringLiteral("integrity_check_passed"), true);
        result.insert(QStringLiteral("pruned_count"), 0);
    } else if (messageType == QLatin1String("CheckDatabaseIntegrity")) {
        result.insert(QStringLiteral("passed"), true);
        result.insert(QStringLiteral("detail"), QStringLiteral("ok"));
        result.insert(QStringLiteral("checked_at_utc"),
                      isoUtc(QDateTime::currentDateTimeUtc()));
    } else if (messageType == QLatin1String("CheckUpdateNow")) {
        // 检查更新: this backend never fetches anything, so the answer is the
        // very `update` object GetStatus already carries - the verdict
        // --mock-update-available fed it - and the outcome the 检查新版本并提示
        // setting implies. There is no kill switch to simulate offline, so
        // BLOCKED never comes from here.
        const QJsonObject update =
            collectorStatus().value(QStringLiteral("update")).toObject();
        result.insert(QStringLiteral("outcome"),
                      update.value(QStringLiteral("enabled")).toBool()
                          ? QStringLiteral("CHECKED") : QStringLiteral("DISABLED"));
        result.insert(QStringLiteral("update"), update);
    } else if (messageType == QLatin1String("ExportDiagnosticsReport")) {
        // The mock writes nothing: it has no capture pipeline to describe and
        // must never produce a file of invented counters. It answers the wire
        // shape and says so.
        result.insert(QStringLiteral("target_path"),
                      payload.value(QStringLiteral("target_path"))
                          .toString(QStringLiteral("（模拟后端未写入任何文件）")));
        result.insert(QStringLiteral("byte_count"), 0);
        result.insert(QStringLiteral("completed_at_utc"),
                      isoUtc(QDateTime::currentDateTimeUtc()));
    } else {
        handled = false;
    }

    if (!handled) {
        // MessageDispatcher.UnknownMessageType, which BackendReply::isUnknownMessage recognises:
        // the older Collector this mock plays (setUpdateDownloadSupported(false)) is told apart by
        // it, and a contract message the mock forgot reads the same (MockBackendTests' J-4 check).
        refuseWith(&errorCode, &errorMessage, QStringLiteral("ERR_BAD_REQUEST"), "ipc.unknown_message_type");
        errorDetails = {{QStringLiteral("message_type"), messageType}};
    }

    const bool failed = !errorCode.isEmpty();
    if (messageType == QLatin1String("BatchMutateRuns") && payload.contains(QStringLiteral("selection_id")))
        result.remove(QStringLiteral("run_ids"));
    // A refusal refuseWith() wrote carries its catalogue reference, as the
    // Collector's ErrorPayload does (message_ref).
    const QJsonObject errorRef =
        failed && !m_errorRef.isEmpty() && errorMessage == m_errorRefMessage ? m_errorRef : QJsonObject();
    m_errorRef = {};
    m_errorRefMessage.clear();
    // An applied mutation is remembered under the request_id it came with; a refused one
    // is not, so its retry is checked again (the Collector rolls the transaction back).
    if (!failed && !m_requestId.isEmpty() && isReplayableMutation(messageType))
        m_appliedRequests.insert(m_requestId, AppliedRequest{.messageType = messageType, .fingerprint = m_requestFingerprint, .result = result});
    // The Collector publishes before it answers.
    if (!failed)
        publishMutationEvents(messageType, result);
    deliver(reply, result, errorCode, errorMessage, errorDetails, errorRef);
    return reply;
}

} // namespace mr
