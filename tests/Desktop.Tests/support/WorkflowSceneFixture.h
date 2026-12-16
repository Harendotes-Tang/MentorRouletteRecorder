// The scripted backend and the source-QML scenes HistoryPage and the suites split from it share:
// WorkflowBackend (mutation replies held for the test to answer), HistoryPage beside ReflectionDialog
// (UiFixture) and the overview with the two calibration dialogs (ShellScene). Everything is in an
// anonymous namespace: each suite gets its own copy inside its test executable.
#pragma once

#include "AppController.h"
#include "AppSettings.h"
#include "CollectorRefusalTestSupport.h"
#include "Formatters.h"
#include "IBackend.h"
#include "JobCatalog.h"
#include "QmlComponentTestSupport.h"
#include "RoleCatalog.h"
#include "RunFormValidator.h"

#include <QDate>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QVariantMap>

#include <functional>
#include <memory>

namespace {

// Keep mutation replies under the test's control. Read requests finish normally,
// and the mock name prevents AppController from launching a real Collector.
class WorkflowBackend final : public mr::IBackend
{
public:
    struct Pending {
        QString type;
        QJsonObject payload;
        QPointer<mr::BackendReply> reply;
    };

    QString backendName() const override { return QStringLiteral("mock"); }
    bool isConnected() const override { return true; }

    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        ++counts[type];
        lastPayloads.insert(type, payload);
        auto *reply = new mr::BackendReply(QString::number(++serial), type, this);
        if (type == QLatin1String("SetRunReflection") || type == QLatin1String("CorrectRun")
            || holdTypes.contains(type)) {
            pending.append({.type=type, .payload=payload, .reply=reply});
        } else if (failures.contains(type)) {
            const QString code = failures.value(type);
            QTimer::singleShot(0, reply, [reply, code, type] {
                // kUnknownType: a Collector without the message refuses it as every Collector does.
                if (code == QLatin1String(kUnknownType))
                    mrtest::refuseUnknownMessageType(reply, type);
                else
                    reply->fail(code, QStringLiteral("fixture refusal"));
            });
        } else {
            QJsonObject answer = answers.value(type);
            const QJsonObject custom = answerFor ? answerFor(type, payload) : QJsonObject();
            if (!custom.isEmpty()) {
                answer = custom;
            } else if (type == QLatin1String("QueryRunCalendarDays") && !answers.contains(type)) {
                const QString month = payload.value(QStringLiteral("month")).toString();
                const QDate first = QDate::fromString(month + QStringLiteral("-01"), Qt::ISODate);
                QJsonArray days;
                for (int day = 1; day <= first.daysInMonth(); ++day)
                    days.append(QDate(first.year(), first.month(), day).toString(Qt::ISODate));
                answer = {{QStringLiteral("month"), month}, {QStringLiteral("days"), days}};
            }
            // A type outside the contract is refused as the Collector refuses it (review R5 M6).
            QTimer::singleShot(0, reply, [reply, answer, type] { mrtest::answerUnmodelled(reply, type, answer); });
        }
        return reply;
    }

    /// A value of failures: the Collector does not know that message type.
    static constexpr char kUnknownType[] = "ipc.unknown_message_type";

    bool finish(const QString &type, bool success)
    {
        for (int index = 0; index < pending.size(); ++index) {
            if (pending[index].type != type || !pending[index].reply)
                continue;
            const Pending request = pending.takeAt(index);
            if (!success) {
                request.reply->fail(QStringLiteral("ERR_BAD_REQUEST"),
                                    QStringLiteral("fixture refusal"));
                return true;
            }
            const QString id = request.payload.value(QStringLiteral("run_id")).toString();
            QJsonObject run{{QStringLiteral("run_id"), id},
                            {QStringLiteral("duty_name"), QStringLiteral("fixture duty")},
                            {QStringLiteral("revision"), 2}};
            if (type == QLatin1String("SetRunReflection")) {
                run.insert(QStringLiteral("reflection"), QJsonObject{
                    {QStringLiteral("mood"), request.payload.value(QStringLiteral("mood"))},
                    {QStringLiteral("text"), request.payload.value(QStringLiteral("text"))}});
            }
            request.reply->succeed({{QStringLiteral("run_id"), id},
                                   {QStringLiteral("run"), run},
                                   {QStringLiteral("revision"), 2},
                                   {QStringLiteral("audit_event_id"), QStringLiteral("fixture audit")}});
            return true;
        }
        return false;
    }

    /// 额外挂起的消息类型，回应时机交给测试决定，用 release() 放行。
    QStringList holdTypes;

    /// 让 \a type 最早的一条挂起请求以 \a answer 成功返回。
    bool release(const QString &type, const QJsonObject &answer)
    {
        for (int index = 0; index < pending.size(); ++index) {
            if (pending[index].type != type || !pending[index].reply)
                continue;
            pending.takeAt(index).reply->succeed(answer);
            return true;
        }
        return false;
    }

    QHash<QString, int> counts;
    QHash<QString, QJsonObject> lastPayloads;
    /// What an ordinary (non-pending) request answers with; {} by default.
    QHash<QString, QJsonObject> answers;
    /// An answer that depends on the request; an empty object falls back to `answers`.
    std::function<QJsonObject(const QString &, const QJsonObject &)> answerFor;
    /// Message types that are refused, with the error code.
    QHash<QString, QString> failures;
    QList<Pending> pending;
    int serial = 0;
};

QVariantMap run(const QString &id = QStringLiteral("fixture-run"))
{
    return {{QStringLiteral("run_id"), id},
            {QStringLiteral("revision"), 1},
            {QStringLiteral("duty_name"), QStringLiteral("fixture duty")}};
}

struct UiFixture {
    WorkflowBackend backend;
    mr::AppController controller{&backend, nullptr};
    mr::Formatters formatters;
    mr::JobCatalog jobs;
    mr::RoleCatalog roles;
    mr::RunFormValidator validator;
    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QString errors;

    bool create()
    {
        engine.rootContext()->setContextProperty(QStringLiteral("App"), &controller);
        engine.rootContext()->setContextProperty(QStringLiteral("Fmt"), &formatters);
        engine.rootContext()->setContextProperty(QStringLiteral("Jobs"), &jobs);
        engine.rootContext()->setContextProperty(QStringLiteral("Roles"), &roles);
        engine.rootContext()->setContextProperty(QStringLiteral("RunForm"), &validator);
        engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 1100; height: 720; visible: true
    HistoryPage { objectName: "history"; anchors.fill: parent }
    ReflectionDialog { objectName: "reflection" }
})", QUrl());
        root.reset(component.create());
        const auto componentErrors = component.errors();
        for (const auto &error : componentErrors)
            errors += error.toString() + QLatin1Char('\n');
        return root != nullptr;
    }

    QObject *dialog() const { return root->findChild<QObject *>(QStringLiteral("reflection")); }
    QObject *textArea() const { return dialog()->findChild<QObject *>(QStringLiteral("reflectionTextArea")); }
    QObject *history() const { return root->findChild<QObject *>(QStringLiteral("history")); }
    bool openResult(const QVariantMap &value = run()) const
    {
        return QMetaObject::invokeMethod(dialog(), "openForResult", Q_ARG(QVariant, QVariant(value)));
    }
    bool resolve() const
    {
        return QMetaObject::invokeMethod(dialog(), "resolveWith",
                                        Q_ARG(QVariant, QVariant(QStringLiteral("COMPLETED"))),
                                        Q_ARG(QVariant, QVariant(QStringLiteral("confirmed"))));
    }
};

/// 总览页与两个校准对话框的最小场景：它们各自都有「请求在途时能不能关窗、迟到
/// 的回应还算不算数」这一问，放在一处便于对照。
struct ShellScene {
    mr::AppSettings settings;
    WorkflowBackend backend;
    mr::AppController controller{&backend, nullptr};
    mr::Formatters formatters;
    mr::JobCatalog jobs;
    mr::RoleCatalog roles;
    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QString errors;

    bool create()
    {
        auto *const context = engine.rootContext();
        context->setContextProperty(QStringLiteral("App"), &controller);
        context->setContextProperty(QStringLiteral("Fmt"), &formatters);
        context->setContextProperty(QStringLiteral("Jobs"), &jobs);
        context->setContextProperty(QStringLiteral("Roles"), &roles);
        context->setContextProperty(QStringLiteral("Settings"), &settings);
        context->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 1100; height: 900; visible: true
    DashboardPage { objectName: "dashboard"; anchors.fill: parent }
    // 两个对话框自带 objectName（calibrationDialog / sharedImportDialog），
    // 此处不再覆盖，测试按它们自己的名字查找。
    CalibrationDialog { }
    ImportCalibrationCodeDialog { }
})", QUrl());
        root.reset(component.create());
        const auto componentErrors = component.errors();
        for (const auto &error : componentErrors)
            errors += error.toString() + QLatin1Char('\n');
        return root != nullptr;
    }

    QQuickWindow *window() const { return qobject_cast<QQuickWindow *>(root.get()); }
    QObject *named(const QString &name) const
    {
        return root ? root->findChild<QObject *>(name) : nullptr;
    }
    QQuickItem *item(const QString &name) const
    {
        auto *scene = window();
        return scene ? mrtest::findVisualItem(scene->contentItem(), name) : nullptr;
    }
};

/// The text of the first item under \a from, visible or not, that starts with
/// \a prefix; empty when there is none.
QString textStartingWith(QQuickItem *from, const QString &prefix)
{
    if (!from)
        return {};
    QString text = from->property("text").toString();
    if (text.startsWith(prefix))
        return text;
    const auto children = from->childItems();
    for (QQuickItem *child : children) {
        const QString match = textStartingWith(child, prefix);
        if (!match.isEmpty())
            return match;
    }
    return {};
}

/// QueryRuns with nothing to list.
QJsonObject emptyRunsPage()
{
    return {{QStringLiteral("items"), QJsonArray{}},
            {QStringLiteral("page_info"), QJsonObject{{QStringLiteral("total"), 0}, {QStringLiteral("page"), 1}}}};
}

} // namespace
