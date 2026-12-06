#include "CalibrationController.h"
#include "workflows/UtcTimestamp.h"

#include "CollectorText.h"
#include "DisplayTimeZone.h"
#include "IBackend.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>

namespace mr {
CalibrationController::CalibrationController(QObject *parent)
    : QObject(parent)
    , m_shared(new SharedCalibrationController(this))
{
    // error is a recipe and queueInferenceText is built on every read.
    onLanguageChanged(this, [this] { Q_EMIT changed(); });
    // So is each event's time_text.
    connect(DisplayTimeZone::notifier(), &DisplayTimeZone::changed, this,
            [this] { Q_EMIT changed(); });
}

void CalibrationController::setBackend(IBackend *backend)
{
    m_backend = backend;
    m_shared->setBackend(backend);
}

QString CalibrationController::rejectedMessage()
{
    return tr("有内容与你的实际游戏情况不符，本次校准需要重来。请照常完成随机任务，之后会再次提醒你核对。");
}

QString CalibrationController::queueInferenceText()
{
    return tr("根据你申请的随机任务和实际进入的副本来记录");
}

void CalibrationController::refreshFromCaptureStatus(const QVariantMap &capture)
{
    // Shared calibration reads the same snapshot, including the profile origin that
    // lives beside the calibration object rather than inside it.
    m_shared->refreshFromCaptureStatus(capture);
    // The answer to a restore speaks of the profile that stayed in use on this build. Once
    // another one is in force - the restored file itself after all, or anything after a
    // patch - it is no longer true.
    m_profileInForce = profileInForce(capture);
    if (!m_restoreAnswer.isEmpty() && m_profileInForce != m_restoreAnswerProfile) {
        m_restoreAnswer.clear();
        Q_EMIT changed();
    }
    const QVariant raw = capture.value(QStringLiteral("calibration"));
    if (!raw.isValid() || raw.isNull()) {
        publish(QStringLiteral("IDLE"), QString(), {}, {}, {}, {}, false, false);
        return;
    }
    const QVariantMap calibration = raw.toMap();

    // blocker_refs parallels blockers (contracts/collector-texts.md §2); a list of
    // another length is ignored as a whole, so the Chinese is shown.
    QStringList blockers;
    QVariantList blockerRefs;
    const auto blockerValues = calibration.value(QStringLiteral("blockers")).toList();
    const auto refValues = calibration.value(QStringLiteral("blocker_refs")).toList();
    const bool refsParallel = refValues.size() == blockerValues.size();
    for (qsizetype i = 0; i < blockerValues.size(); ++i) {
        const QString sentence = blockerValues.at(i).toString();
        if (sentence.isEmpty())
            continue;
        blockers.append(sentence);
        blockerRefs.append(refsParallel ? refValues.at(i) : QVariant());
    }

    QVariantList events;
    const auto eventValues = calibration.value(QStringLiteral("events")).toList();
    for (const auto &value : eventValues) {
        const QVariantMap event = value.toMap();
        if (event.value(QStringLiteral("event_id")).toString().isEmpty())
            continue;
        // time_text is worded in events(), so a 显示时区 change rewords it.
        events.append(event);
    }
    std::ranges::stable_sort(events, [](const QVariant &left, const QVariant &right) {
        // Wall clock, not session time: evidence may span a re-login, and session clocks
        // restart at zero.
        const QString leftAt = left.toMap().value(QStringLiteral("at_utc")).toString();
        const QString rightAt = right.toMap().value(QStringLiteral("at_utc")).toString();
        if (leftAt != rightAt)
            return leftAt < rightAt;
        return left.toMap().value(QStringLiteral("t_ms")).toLongLong()
             < right.toMap().value(QStringLiteral("t_ms")).toLongLong();
    });

    const QVariant progress = calibration.value(QStringLiteral("progress"));
    const QString state = calibration.value(QStringLiteral("state")).toString();
    // A local profile already written while observation continues is the provisional
    // case; the contract needs no new field to say it, because those two facts cannot
    // both be true of a calibration that finished.
    // WAITING is the same calibration with no capture session under it (the game is closed).
    const bool provisional = (state == QLatin1String("OBSERVING") || state == QLatin1String("WAITING"))
        && !calibration.value(QStringLiteral("local_profile_id")).toString().isEmpty();
    publish(state, calibration.value(QStringLiteral("game_build")).toString(), blockers, blockerRefs,
            progress.isValid() && !progress.isNull() ? progress.toMap() : QVariantMap(), events,
            provisional,
            // Optional: a Collector that does not report it offers no rollback, which is the
            // same thing a Collector reporting false says.
            calibration.value(QStringLiteral("retired_local_profile_available")).toBool());
}

void CalibrationController::publish(const QString &state, const QString &gameBuild,
                                    const QStringList &blockers, const QVariantList &blockerRefs,
                                    const QVariantMap &progress, const QVariantList &events,
                                    bool provisional, bool retiredLocalProfileAvailable)
{
    int required = 0;
    for (const auto &value : events) {
        if (value.toMap().value(QStringLiteral("requires_confirmation")).toBool())
            ++required;
    }
    const QString nextState = state.isEmpty() ? QStringLiteral("IDLE") : state;
    // A refusal or a failed request speaks of the state it happened in. The next draft, a
    // finished or stopped calibration and another game build are other states, and the line
    // must not follow the player there (review I4-2). Observing again - where a rejected draft
    // leads - keeps the sentence that says why.
    const bool observing = nextState == QLatin1String("OBSERVING") || nextState == QLatin1String("WAITING");
    const bool errorOutlived = !m_error.isEmpty()
        && ((nextState != m_state && !observing) || gameBuild != m_gameBuild);
    if (errorOutlived)
        m_error.clear();
    if (!errorOutlived && m_state == nextState && m_gameBuild == gameBuild && m_blockers == blockers
        && m_blockerRefs == blockerRefs && m_progress == progress && m_events == events && m_confirmCount == required
        && m_provisional == provisional
        && m_retiredLocalProfileAvailable == retiredLocalProfileAvailable) {
        return;
    }
    m_state = nextState;
    m_gameBuild = gameBuild;
    m_provisional = provisional;
    m_retiredLocalProfileAvailable = retiredLocalProfileAvailable;
    m_blockers = blockers;
    m_blockerRefs = blockerRefs;
    m_progress = progress;
    m_events = events;
    m_confirmCount = required;
    Q_EMIT changed();
}

void CalibrationController::confirm(const QVariantMap &verdicts)
{
    if (m_busy || !m_backend)
        return;
    QJsonArray payload;
    for (const auto &value : std::as_const(m_events)) {
        const QVariantMap event = value.toMap();
        if (!event.value(QStringLiteral("requires_confirmation")).toBool())
            continue;
        const QString id = event.value(QStringLiteral("event_id")).toString();
        // Either shape: a bare verdict, or a map carrying the name the player corrected.
        // Nothing but a relabel has anything to add, so the short form stays legal.
        const QVariant raw = verdicts.value(id);
        const QVariantMap answer = raw.canConvert<QVariantMap>() ? raw.toMap() : QVariantMap();
        const QString verdict = answer.isEmpty() ? raw.toString()
                                                 : answer.value(QStringLiteral("verdict")).toString();
        const QString rouletteName = answer.value(QStringLiteral("roulette_name")).toString();
        if (verdict != QLatin1String("CORRECT") && verdict != QLatin1String("WRONG")
            && (verdict != QLatin1String("RELABEL") || rouletteName.isEmpty())) {
            // A missing verdict is not a silent CORRECT. The dialog keeps its
            // button disabled until every row is answered; this is the guard
            // for anything that calls the slot directly.
            m_error = [] { return tr("还有内容没有核对。请逐条点“对”或“错”；选“错”后，如需改名，请选出正确的随机任务。"); };
            Q_EMIT changed();
            return;
        }
        QJsonObject entry{{QStringLiteral("event_id"), id}, {QStringLiteral("verdict"), verdict}};
        if (verdict == QLatin1String("RELABEL"))
            entry.insert(QStringLiteral("roulette_name"), rouletteName);
        payload.append(entry);
    }
    if (payload.isEmpty())
        return;

    m_busy = true;
    m_error.clear();
    m_restoreAnswer.clear();
    Q_EMIT changed();
    BackendReply *reply = m_backend->confirmCalibration(payload);
    const QPointer<BackendReply> guard(reply);
    reply->whenDone(this,
        [this, guard](bool ok, const QVariantMap &result, const QString &code, const QString &message) {
        m_busy = false;
        if (ok) {
            m_lastResult = result;
            m_error.clear();
            Q_EMIT changed();
            Q_EMIT confirmed(result.value(QStringLiteral("profile_id")).toString(),
                             result.value(QStringLiteral("bound_in_session")).toBool());
            return;
        }
        if (code == QLatin1String("ERR_CALIBRATION_REJECTED")) {
            m_error = [] { return rejectedMessage(); };
            Q_EMIT changed();
            Q_EMIT rejected(m_error.text());
            return;
        }
        // A player cannot act on a raw error token, and the card shows this text
        // verbatim; the code stays in the log, not on the page.
        Q_UNUSED(code);
        m_error = message.isEmpty() ? LiveText([] { return tr("没能启用这次校准，请稍后重试。"); })
                                    : collector_text::replyErrorText(guard, message);
        Q_EMIT changed();
    });
}

void CalibrationController::discard()
{
    sendDiscard(false, false);
}

void CalibrationController::recalibrate()
{
    sendDiscard(true, false);
}

void CalibrationController::restoreLocalProfile()
{
    sendDiscard(false, true);
}

void CalibrationController::sendDiscard(bool retireLocalProfile, bool restoreLocalProfile)
{
    if (m_busy || !m_backend)
        return;
    // A profile change is what both flags ask for, and the card must not keep showing what
    // the previous attempt said about a state that no longer exists.
    const bool changesProfile = retireLocalProfile || restoreLocalProfile;
    m_busy = true;
    m_error.clear();
    m_restoreAnswer.clear();
    Q_EMIT changed();
    BackendReply *reply = m_backend->discardCalibration(retireLocalProfile, restoreLocalProfile);
    const QPointer<BackendReply> guard(reply);
    reply->whenDone(this,
        [this, guard, retireLocalProfile, restoreLocalProfile, changesProfile](
            bool ok, const QVariantMap &result, const QString &code, const QString &message) {
        m_busy = false;
        if (!ok) {
            // The Collector's refusals here are already written for the player ("上一份本机
            // 校准已经无法使用，请重新校准。"), so they are shown verbatim; the token stays in
            // the log.
            if (restoreLocalProfile && code == QLatin1String("ERR_CALIBRATION_NOT_READY")
                && !message.isEmpty()) {
                // Possibly not a refusal at all: the file may be back and outranked. The
                // page tells the two apart by the status read below (see restoreAnswer).
                m_restoreAnswer = collector_text::replyErrorText(guard, message);
                m_restoreAnswerProfile = m_profileInForce;
            } else {
                const LiveText refusal = collector_text::replyErrorText(guard, message);
                m_error = [refusal, retireLocalProfile, restoreLocalProfile] {
                    if (!refusal.isEmpty())
                        return refusal.text();
                    if (retireLocalProfile)
                        return tr("没能重新开始校准，请稍后重试。");
                    if (restoreLocalProfile)
                        return tr("没能恢复上一份本机校准，请稍后重试。");
                    return tr("没能清空校准进度，请稍后重试。");
                };
            }
            Q_EMIT changed();
            // A restore the Collector answered may still have moved the file, so whether
            // there is anything left to restore is its to say again (CS8-D1).
            if (restoreLocalProfile)
                Q_EMIT refreshRequested();
            return;
        }
        // The Collector threw the draft away, so nothing derived from it may stay
        // on screen: progress, timeline and blockers all go with it.
        const QString state = result.value(QStringLiteral("state")).toString();
        m_lastResult.clear();
        // 重新观察丢掉的是草稿，不是已经写出并生效的本机档案：provisional 保持原样。
        // 重新校准 does stop that profile, and what is in force is not this controller's to
        // decide: the capture status is re-read and says so.
        publish(state.isEmpty() ? m_state : state, m_gameBuild, QStringList(), QVariantList(),
                QVariantMap(), QVariantList(), changesProfile ? false : m_provisional,
                // The rollback consumed the retired file; a retirement produced one. Either way
                // the next capture status is what decides, and it is asked for below.
                restoreLocalProfile ? false : m_retiredLocalProfileAvailable);
        Q_EMIT changed();
        if (changesProfile)
            Q_EMIT refreshRequested();
    });
}

QStringList CalibrationController::blockers() const
{
    QStringList out;
    out.reserve(m_blockers.size());
    for (qsizetype i = 0; i < m_blockers.size(); ++i) {
        const QString &sentence = m_blockers.at(i);
        QVariant ref = m_blockerRefs.value(i);
        if (!ref.isValid() || ref.isNull()) {
            if (sentence == QStringLiteral("打完这把副本，离开后再回来。"))
                ref = collector_text::textRef("calibration.blocker.finish_duty");
            else if (sentence == QStringLiteral("还没识别到你登录游戏。请保持软件开启，先登录进入游戏。"))
                ref = collector_text::textRef("calibration.blocker.no_login");
        }
        out.append(collector_text::render(ref, sentence));
    }
    return out;
}

QStringList CalibrationController::blockerKeys() const
{
    QStringList out;
    out.reserve(m_blockers.size());
    for (qsizetype i = 0; i < m_blockers.size(); ++i)
        out.append(m_blockerRefs.value(i).toMap().value(QStringLiteral("key")).toString());
    return out;
}

QVariantList CalibrationController::events() const
{
    QVariantList out;
    out.reserve(m_events.size());
    for (const QVariant &value : m_events) {
        QVariantMap event = value.toMap();
        // The legacy kind identifies a zone load cluster, which does not prove a login.
        const QVariant ref = event.value(QStringLiteral("kind")).toString() == QLatin1String("login")
            ? QVariant(collector_text::textRef("calibration.event.login"))
            : event.value(QStringLiteral("label_ref"));
        if (ref.isValid() && !ref.isNull())
            event.insert(QStringLiteral("label"),
                         collector_text::render(ref, event.value(QStringLiteral("label")).toString()));
        event.insert(QStringLiteral("time_text"),
                     eventTimeText(event.value(QStringLiteral("at_utc")).toString()));
        out.append(event);
    }
    return out;
}

QString CalibrationController::eventTimeText(const QString &atUtc)
{
    // Local wall-clock (显示时区), because that is the clock the user watched
    // while playing. The raw stamp stays on the map for anything that needs it.
    // The latest queue request before a pop or an entry may be from an earlier
    // day: a line not from today carries its date (「11-02 23:48」).
    const QDateTime local = DisplayTimeZone::toDisplay(parseUtcTimestamp(atUtc));
    if (!local.isValid())
        return {};
    const QString format = local.date() == DisplayTimeZone::today()
        ? QStringLiteral("HH:mm") : QStringLiteral("MM-dd HH:mm");
    return local.toString(format);
}

QString CalibrationController::profileInForce(const QVariantMap &capture)
{
    return capture.value(QStringLiteral("profile_status")).toString() + QLatin1Char('|')
         + capture.value(QStringLiteral("profile_origin")).toString() + QLatin1Char('|')
         + capture.value(QStringLiteral("game_build")).toString();
}

} // namespace mr
