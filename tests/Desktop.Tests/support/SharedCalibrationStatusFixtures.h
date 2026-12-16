// The 共享校准 tests' status builders and seams: candidate rows, the shared / calibration / capture status
// objects, the player-copy guard and the controller's browser and clipboard seams. Shared by
// SharedCalibrationTests.cpp, SharedCalibrationRequestsTests.cpp and SharedCalibrationMockTests.cpp.
// Everything is in an anonymous namespace: each suite gets its own copy.
#pragma once

#include "SharedCalibrationTestSupport.h"
#include "SharedCalibrationController.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QUrl>
#include <QVariantMap>

namespace {

using mrtest::kVectorCode;


///  provenance empty leaves the field out, as a Collector before 1.1.0 does.
/// popGate adds the match criterion with the gate the Collector judges it by
/// (criteria[].gate); empty leaves every gate out, as a Collector before 1.1.0
/// does and as a candidate reads before it was first judged.
QJsonObject candidate(const QString &source, const QString &status = QStringLiteral("VERIFYING"),
                      const QString &provenance = QString(), bool auditPending = false,
                      const QString &popGate = QString())
{
    QJsonObject zone{{QStringLiteral("message"), QStringLiteral("ZONE_INITIALIZATION")},
                     {QStringLiteral("verdict"), QStringLiteral("WAIT")},
                     {QStringLiteral("reason"), QString::fromUtf8("还没有见到登录时的换区。")},
                     {QStringLiteral("contradicting_sessions"), 0}};
    QJsonArray criteria{zone};
    if (!popGate.isEmpty()) {
        zone.insert(QStringLiteral("gate"), QStringLiteral("REQUIRED"));
        criteria = QJsonArray{zone, QJsonObject{
            {QStringLiteral("message"), QStringLiteral("CONTENT_FINDER_POP")},
            {QStringLiteral("verdict"), QStringLiteral("WAIT")},
            {QStringLiteral("reason"), QString::fromUtf8("等待识别这条匹配成功跟在排本之后出现；排一次随机任务就能核实。")},
            {QStringLiteral("contradicting_sessions"), 0},
            {QStringLiteral("gate"), popGate}}};
    }
    QJsonObject row{{QStringLiteral("sha12"), QStringLiteral("67ef1bb97e65")},
                    {QStringLiteral("source"), source},
                    {QStringLiteral("match_source"), QStringLiteral("REPLY_STATE")},
                    {QStringLiteral("status"), status},
                    {QStringLiteral("verdict"), QStringLiteral("WAIT")},
                    {QStringLiteral("criteria"), criteria},
                    {QStringLiteral("staging_overflowed"), false}};
    if (!provenance.isEmpty()) {
        row.insert(QStringLiteral("provenance"), provenance);
        row.insert(QStringLiteral("audit_pending"), auditPending);
    }
    return row;
}

QJsonObject sharedStatus(const QString &phase, bool userRejected = false,
                         const QString &lastFetch = QString(), const QJsonArray &candidates = {},
                         bool auditPending = false)
{
    QJsonObject status{
        {QStringLiteral("phase"), phase},
        {QStringLiteral("candidates"), candidates},
        {QStringLiteral("last_fetch_status"),
         lastFetch.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(lastFetch)},
        {QStringLiteral("last_index_attempts"), QJsonArray{QJsonObject{
             {QStringLiteral("source"), QStringLiteral("GITHUB_RAW")},
             {QStringLiteral("outcome"), QStringLiteral("TIMEOUT")}}}},
        {QStringLiteral("profile_id"), QJsonValue::Null},
        {QStringLiteral("bound_at_utc"), QJsonValue::Null},
        // Diagnostics only: nothing a player reads may ever repeat it.
        {QStringLiteral("last_refusal"), QStringLiteral("WRITE_FAILED")},
        {QStringLiteral("rejected_candidates"), 0},
        {QStringLiteral("user_rejected"), userRejected}};
    // Optional since 1.1.0: left out entirely unless asked for, so the "not reported"
    // path an older Collector produces is what every other row exercises.
    if (auditPending)
        status.insert(QStringLiteral("audit_pending"), true);
    return status;
}

QJsonObject calibrationWith(const QString &calibrationState, const QJsonObject &shared)
{
    QJsonObject calibration{{QStringLiteral("state"), calibrationState},
                            {QStringLiteral("game_build"), QStringLiteral("2026.09.01.0000.0000")},
                            {QStringLiteral("blockers"), QJsonArray{}},
                            {QStringLiteral("events"), QJsonArray{}}};
    if (!shared.isEmpty())
        calibration.insert(QStringLiteral("shared"), shared);
    return calibration;
}

QVariantMap captureWith(const QString &calibrationState, const QJsonObject &shared,
                        const QString &origin = QString(), const QString &profileStatus = QString())
{
    QJsonObject capture{{QStringLiteral("calibration"), calibrationWith(calibrationState, shared)}};
    if (!origin.isEmpty())
        capture.insert(QStringLiteral("profile_origin"), origin);
    if (!profileStatus.isEmpty())
        capture.insert(QStringLiteral("profile_status"), profileStatus);
    return capture.toVariantMap();
}

/// Maintainer words, wire tokens, the candidate's short id and the code itself.
void verifyPlayerCopy(const QString &text, bool mayBeEmpty = false)
{
    if (!mayBeEmpty)
        QVERIFY2(!text.isEmpty(), "no sentence at all");
    // The refusal token kept for diagnostics, the index outcome and the phases by name.
    static const QStringList words = mrtest::sharedCalibrationWords() + QStringList{
        QStringLiteral("WRITE_FAILED"), QStringLiteral("TIMEOUT"), QStringLiteral("FETCHING"),
        QStringLiteral("VERIFYING"), QStringLiteral("REJECTED"), QStringLiteral("UNAVAILABLE"),
        QStringLiteral("NONE_FOR_BUILD")};
    for (const QString &word : words) {
        QVERIFY2(!text.contains(word, Qt::CaseInsensitive),
                 qPrintable(QStringLiteral("player copy leaks \"%1\": %2").arg(word, text)));
    }
}


struct Seams
{
    QList<QUrl> opened;
    QStringList copied;
    bool openResult = true;
    void setOpenResult(bool result) { openResult = result; }

    void attach(mr::SharedCalibrationController &controller)
    {
        controller.setUrlOpener([this](const QUrl &url) { opened.append(url); return openResult; });
        controller.setClipboardWriter([this](const QString &text) { copied.append(text); });
    }
};

} // namespace
