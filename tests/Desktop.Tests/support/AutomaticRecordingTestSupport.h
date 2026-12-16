// The backend the AutomaticRecording suites drive AutomaticRecordingController and
// AppController with: GetStatus, the capture settings and the validation commands are
// answered from its public fields, at once or when the test says.
#pragma once

#include "CollectorRefusalTestSupport.h"
#include "IBackend.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QStringList>

// Synchronous replies exercise BackendReply::whenDone's already-completed path;
// held status replies reproduce a previous connection finishing after reconnect.
namespace {
class RecordingBackend : public mr::IBackend
{
public:
    QString backendName() const override { return QStringLiteral("mock"); }
    bool isConnected() const override { return connected; }
    bool connected = true, failSettings = false, failWrite = false, failStop = false;
    bool holdStatus = false, holdStop = false, drainStop = false;
    // 保留 UpdateCaptureSettings 的回应，使两次设置写入能够同时在途，回应顺序
    // 由测试决定。
    bool holdWrites = false;
    mr::BackendReply *held = nullptr;
    bool holdSettings = false;
    mr::BackendReply *heldSettings = nullptr;
    QString holdFormalType;
    mr::BackendReply *heldFormal = nullptr;
    QList<mr::BackendReply *> heldWrites;
    QList<QJsonObject> heldWritePayloads;
    QJsonObject settings{{"follow_game", true}, {"candidate_validation_enabled", true},
                         {"research_payload_opcodes", QJsonArray{17, 29}}};
    QJsonObject validation{{"active", false}, {"state", "IDLE"}};
    QJsonObject game{{"install_path_readable", true}};
    /// GetStatus.warnings / warning_refs, sent only when not empty.
    QJsonArray warnings, warningRefs;
    QJsonObject capture{{"ffxiv_running", true}, {"ffxiv_process_id", 123},
                        {"profile_status", "VERIFIED"}, {"state", "RUNNING"},
                        {"candidate_validation_enabled", true}};
    QList<QJsonObject> writes;
    QStringList calls;
    void reconnect() { connected = false; emit connectionChanged(); connected = true; emit connectionChanged(); }
    /// 让第 \a index 条被保留的写入返回，携带采集服务此刻的完整设置——真实回应
    /// 同样是全量的，晚一条写入的改动并不在其中。
    void completeWrite(int index) {
        const QJsonObject p = heldWritePayloads.at(index);
        for (auto i = p.begin(); i != p.end(); ++i) settings.insert(i.key(), i.value());
        heldWrites.at(index)->succeed(settings);
    }
    mr::BackendReply *request(const QString &type, const QJsonObject &p = {}) override {
        calls.append(type);
        auto *r = new mr::BackendReply(QString::number(calls.size()), type, this);
        if (!holdFormalType.isEmpty() && type == holdFormalType) {
            holdFormalType.clear(); heldFormal = r; return r;
        }
        if (type == QLatin1String("GetCaptureSettings")) {
            if (holdSettings) { holdSettings = false; heldSettings = r; return r; }
            if (failSettings) r->fail("ERR_TEST", "settings unavailable"); else r->succeed(settings);
        } else if (type == QLatin1String("UpdateCaptureSettings")) {
            writes.append(p);
            if (holdWrites) { heldWrites.append(r); heldWritePayloads.append(p); return r; }
            if (failWrite) { r->fail("ERR_TEST", "write refused");
            } else { for (auto i = p.begin(); i != p.end(); ++i) settings.insert(i.key(), i.value()); r->succeed(settings); }
        } else if (type == QLatin1String("GetCaptureValidationStatus")) { r->succeed(validation);
        } else if (type == QLatin1String("StopCaptureValidation")) {
            if (holdStop) { held = r; holdStop = false; return r; }
            if (drainStop) { validation["state"] = "STOPPING"; r->succeed(validation); return r; }
            if (failStop) { r->fail("ERR_TEST", "stop refused");
            } else { validation.insert("active", false); r->succeed(validation); }
        } else if (type == QLatin1String("GetStatus")) {
            QJsonObject status{{"capture", capture}, {"game", game}};
            if (!warnings.isEmpty()) status.insert("warnings", warnings);
            if (!warningRefs.isEmpty()) status.insert("warning_refs", warningRefs);
            if (holdStatus) { held = r; holdStatus = false; } else { r->succeed(status);
}
        } else { mrtest::answerUnmodelled(r, type);
}
        return r;
    }
};
} // namespace
