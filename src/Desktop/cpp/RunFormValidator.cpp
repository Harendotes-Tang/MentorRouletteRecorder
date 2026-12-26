#include "RunFormValidator.h"

#include "CollectorText.h"
#include "DisplayTimeZone.h"
#include "Formatters.h"
#include "workflows/UtcTimestamp.h"

#include <QDate>
#include <QDateTime>
#include <QTime>

namespace {

QVariantMap failure(const QString &code, const QString &message)
{
    QVariantMap out;
    out.insert(QStringLiteral("ok"), false);
    out.insert(QStringLiteral("code"), code);
    out.insert(QStringLiteral("message"), message);
    return out;
}

QVariantMap success()
{
    QVariantMap out;
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("code"), QString());
    out.insert(QStringLiteral("message"), QString());
    return out;
}

QString text(const QVariantMap &map, const char *key)
{
    return map.value(QString::fromLatin1(key)).toString().trimmed();
}

QString display(const QString &value)
{
    return value.isEmpty() ? mr::Formatters::dash() : value;
}

QString eventDate(const QVariantMap &form, const char *key)
{
    const QString name = QString::fromLatin1(key);
    return form.contains(name) ? text(form, key) : text(form, "date");
}

/// Compare the instants the dialog will actually send. Callers without this
/// map still validate their typed times in the display zone.
QDateTime formDateTime(const QVariantMap &utcTimes, const char *key, const QString &date, const QString &time)
{
    if (utcTimes.contains(QLatin1String(key)))
        return mr::parseUtcTimestamp(text(utcTimes, key));
    return mr::RunFormValidator::toDateTime(date, time).toDateTime();
}

} // namespace

namespace mr {

RunFormValidator::RunFormValidator(QObject *parent) : QObject(parent) {}

bool RunFormValidator::isValidDate(const QString &value)
{
    return QDate::fromString(value.trimmed(), QStringLiteral("yyyy-MM-dd")).isValid();
}

QVariant RunFormValidator::toDateTime(const QString &date, const QString &time)
{
    const QDate day = QDate::fromString(date.trimmed(), QStringLiteral("yyyy-MM-dd"));
    if (!day.isValid() || time.trimmed().isEmpty())
        return {};

    QTime clock = QTime::fromString(time.trimmed(), QStringLiteral("HH:mm:ss.zzz"));
    if (!clock.isValid())
        clock = QTime::fromString(time.trimmed(), QStringLiteral("HH:mm:ss"));
    if (!clock.isValid())
        clock = QTime::fromString(time.trimmed(), QStringLiteral("HH:mm"));
    if (!clock.isValid())
        return {};
    // Typed in the 显示时区, like every time the form shows.
    return QVariant::fromValue(DisplayTimeZone::fromWallClock(day, clock));
}

QString RunFormValidator::toUtcIso(const QString &date, const QString &time)
{
    const QDateTime at = toDateTime(date, time).toDateTime();
    return at.isValid() ? at.toUTC().toString(Qt::ISODateWithMs) : QString();
}

QVariantMap RunFormValidator::validate(const QVariantMap &form, const QVariantMap &before)
{
    const QString reasonLabel = form.value(QStringLiteral("reason_label"),
                                           tr("修正原因")).toString();

    if (text(form, "reason").isEmpty()) {
        return failure(QStringLiteral("ERR_REASON_REQUIRED"),
                       tr("请先填写%1，再保存。")
                           .arg(reasonLabel));
    }
    // The Collector's own limits, counted the way it counts them (UTF-16 code
    // units, the reason as sent - trimmed - and the note as typed). Refused here
    // in words instead of after the round trip as "note 超过 1000 个字符的上限"
    // (review OI-6).
    const qsizetype reasonLength = text(form, "reason").size();
    if (reasonLength > kMaxReasonLength) {
        return failure(QStringLiteral("ERR_BAD_REQUEST"),
                       tr("%1最多 %2 个字，当前 %3 个字。")
                           .arg(reasonLabel).arg(kMaxReasonLength).arg(reasonLength));
    }
    const qsizetype noteLength = form.value(QStringLiteral("note")).toString().size();
    if (noteLength > kMaxNoteLength) {
        return failure(QStringLiteral("ERR_BAD_REQUEST"),
                       tr("备注最多 %1 个字，当前 %2 个字。")
                           .arg(kMaxNoteLength).arg(noteLength));
    }

    // Existing key retained for the IPC-free form contract: reviewed import
    // context exempts missing endpoints, independently of the selected outcome.
    const bool incompleteImport = form.value(QStringLiteral("edit_mode")).toBool()
        && form.value(QStringLiteral("incomplete_import_context")).toBool();
    const QString date = text(form, "date");
    const QString matchedText = text(form, "matched");
    // A missing imported endpoint has no calendar day either. Never validate
    // a display placeholder as a date or manufacture a time for a note edit.
    if ((!incompleteImport || !matchedText.isEmpty()) && !isValidDate(date)) {
        return failure(QStringLiteral("ERR_BAD_REQUEST"),
                       tr("请按“年-月-日”填写日期，例如 2026-10-15。"));
    }

    if (!incompleteImport && matchedText.isEmpty()) {
        return failure(QStringLiteral("ERR_BAD_REQUEST"),
                       tr("匹配时间不能为空。"));
    }

    const QVariantMap utcTimes = form.value(QStringLiteral("utc_times")).toMap();
    const QDateTime matched = formDateTime(utcTimes, "matched", date, matchedText);
    if (!matchedText.isEmpty() && !matched.isValid()) {
        return failure(QStringLiteral("ERR_BAD_REQUEST"),
                       tr("请按“时:分:秒”填写匹配时间，例如 21:30:00。"));
    }

    const QString enteredText = text(form, "entered");
    const QString endedText = text(form, "ended");
    const QString enteredDate = eventDate(form, "entered_date");
    const QString endedDate = eventDate(form, "ended_date");
    if (!enteredText.isEmpty() && !isValidDate(enteredDate)) {
        return failure(QStringLiteral("ERR_BAD_REQUEST"),
                       tr("请按“年-月-日”填写进本日期，例如 2026-10-15。"));
    }
    if (!endedText.isEmpty() && !isValidDate(endedDate)) {
        return failure(QStringLiteral("ERR_BAD_REQUEST"),
                       tr("请按“年-月-日”填写结束日期，例如 2026-10-15。"));
    }
    const QDateTime entered = formDateTime(utcTimes, "entered", enteredDate, enteredText);
    const QDateTime ended = formDateTime(utcTimes, "ended", endedDate, endedText);

    if (!enteredText.isEmpty() && !entered.isValid()) {
        return failure(QStringLiteral("ERR_BAD_REQUEST"),
                       tr("请按“时:分:秒”填写进本时间，例如 21:30:00。"));
    }
    if (!endedText.isEmpty() && !ended.isValid()) {
        return failure(QStringLiteral("ERR_BAD_REQUEST"),
                       tr("请按“时:分:秒”填写结束时间，例如 22:00:00。"));
    }

    if (text(form, "result") == QLatin1String("CANCELLED_BEFORE_ENTRY")
        && (entered.isValid() || !form.value(QStringLiteral("entry")).isNull())) {
        return failure(QStringLiteral("ERR_BAD_REQUEST"),
                       collector_text::render(collector_text::textRef("mutation.cancellation_with_entry")));
    }

    if (entered.isValid() && matched.isValid() && entered < matched) {
        return failure(QStringLiteral("ERR_TIME_ORDER"),
                       tr("时间顺序错误：进本时间早于匹配时间。"));
    }
    if (ended.isValid() && entered.isValid() && ended < entered) {
        return failure(QStringLiteral("ERR_NEGATIVE_DURATION"),
                       tr("结束时间不能早于进本时间。如果跨了零点，请把结束日期改为第二天。"));
    }
    if (ended.isValid() && !entered.isValid() && matched.isValid() && ended < matched) {
        return failure(QStringLiteral("ERR_TIME_ORDER"),
                       tr("时间顺序错误：结束时间早于匹配时间。"));
    }

    // 进本 and 结束 may both be left empty, whatever the result: the record keeps
    // its outcome and its duration stays unknown (docs/manual-correction.md §7).

    if (form.value(QStringLiteral("edit_mode")).toBool() && diff(before, form).isEmpty()) {
        return failure(QStringLiteral("ERR_NO_CHANGES"),
                       tr("内容还没有变化，无需保存。"));
    }

    return success();
}

QVariantList RunFormValidator::diff(const QVariantMap &before, const QVariantMap &form)
{
    QVariantList rows;
    const auto add = [&rows](const QString &label, const QString &a, const QString &b) {
        if (a == b)
            return;
        QVariantMap row;
        row.insert(QStringLiteral("k"), label);
        row.insert(QStringLiteral("a"), display(a));
        row.insert(QStringLiteral("b"), display(b));
        rows.append(row);
    };

    // Recorded names and identity decide whether a field changed.
    // Labels show the localized names and distinguishing IDs in the table.
    const auto addName = [&rows](const QString &label, const QVariantMap &before,
                                 const QVariantMap &form, const char *key, const char *shownKey,
                                 const char *identityKey) {
        const bool sameIdentity = before.value(QLatin1String(identityKey)).toLongLong()
            == form.value(QLatin1String(identityKey)).toLongLong();
        if (sameIdentity && text(before, key) == text(form, key))
            return;
        const auto shown = [key, shownKey](const QVariantMap &map) {
            const QString labelled = text(map, shownKey);
            return labelled.isEmpty() ? text(map, key) : labelled;
        };
        QVariantMap row;
        row.insert(QStringLiteral("k"), label);
        row.insert(QStringLiteral("a"), display(shown(before)));
        row.insert(QStringLiteral("b"), display(shown(form)));
        rows.append(row);
    };

    addName(tr("副本"), before, form, "duty_name", "duty_label", "content_id");
    addName(tr("职业"), before, form, "job_name", "job_label", "job_id");
    add(tr("匹配日期"), text(before, "date"), text(form, "date"));
    add(tr("匹配时间"), text(before, "matched"), text(form, "matched"));
    if (!text(before, "entered").isEmpty() || !text(form, "entered").isEmpty())
        add(tr("进本日期"), eventDate(before, "entered_date"),
            eventDate(form, "entered_date"));
    add(tr("进本时间"), text(before, "entered"), text(form, "entered"));
    if (!text(before, "ended").isEmpty() || !text(form, "ended").isEmpty())
        add(tr("结束日期"), eventDate(before, "ended_date"),
            eventDate(form, "ended_date"));
    add(tr("结束时间"), text(before, "ended"), text(form, "ended"));
    add(tr("结果"),
        Formatters::resultLabel(before.value(QStringLiteral("result")).toString()),
        Formatters::resultLabel(form.value(QStringLiteral("result")).toString()));
    add(tr("计入进度"),
        before.value(QStringLiteral("contributes")).toBool() ? tr("是")
                                                             : tr("否"),
        form.value(QStringLiteral("contributes")).toBool() ? tr("是")
                                                           : tr("否"));
    add(tr("进入方式"),
        Formatters::joinedInProgressLabel(before.value(QStringLiteral("entry"))),
        Formatters::joinedInProgressLabel(form.value(QStringLiteral("entry"))));
    add(tr("备注"), text(before, "note"), text(form, "note"));
    return rows;
}

} // namespace mr
