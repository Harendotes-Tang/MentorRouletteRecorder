// The backend and scene the achievement-progress and overview-read suites share: dashboard
// answers a test completes by hand (old-connection and out-of-order replies included) over a
// real AppController, and the ring, the dashboard or a custom window built from src/Desktop/qml.
// Everything is in an anonymous namespace: each suite gets its own copy inside its test executable.
#pragma once

#include "AppController.h"
#include "CollectorRefusalTestSupport.h"
#include "Formatters.h"
#include "IBackend.h"
#include "JobCatalog.h"
#include "RoleCatalog.h"
#include "StatisticsController.h"

#include <QByteArray>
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
#include <QStringList>
#include <QTimer>
#include <functional>
#include <memory>

namespace {

/// Dashboard answers are completed explicitly, including old-connection and out-of-order replies.
class ProgressBackend final : public mr::IBackend
{
public:
    QString backendName() const override { return QStringLiteral("mock"); }
    bool isConnected() const override { return true; }
    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        auto *reply = new mr::BackendReply(QString::number(++serial), type, this);
        types.append(type);
        if (type == QLatin1String("GetDashboardStats")) {
            dashboards.append(reply);
            lastDashboardPayload = payload;
            dashboardPayloadOf.insert(reply, payload);
        }
        else if (type == QLatin1String("UpdateAchievementBaseline")) {
            settingsReply = reply;
            settingsPayload = payload;
        }
        else if (type == QLatin1String("GetCurrentRun") && !currentRun.isEmpty()) {
            const QJsonObject answer = currentRun;
            QTimer::singleShot(0, reply, [reply, answer] { reply->succeed(answer); });
        }
        else {
            QTimer::singleShot(0, reply, [reply, type] { mrtest::answerUnmodelled(reply, type); });
        }
        return reply;
    }

    static QJsonObject snapshot(int progress, int goal = 2000, int baseline = 0)
    {
        return {{QStringLiteral("achievement_progress"), progress},
                {QStringLiteral("goal_count"), goal},
                {QStringLiteral("baseline_completed_count"), baseline},
                {QStringLiteral("remaining"), qMax(0, goal - progress)}};
    }
    /// One entry of a dashboard's achievements list: \a region's own figures.
    static QJsonObject regionSnapshot(const QString &region, int progress, int goal = 2000, int baseline = 0)
    {
        QJsonObject entry = snapshot(progress, goal, baseline);
        entry.insert(QStringLiteral("region"), region);
        return entry;
    }
    void read(mr::StatisticsController &stats, int progress, int goal = 2000, int baseline = 0)
    {
        stats.refreshDashboard();
        dashboards.takeLast()->succeed(snapshot(progress, goal, baseline));
    }

    /// The region a dashboard read asked for; "" for the overview of every region.
    QString regionOf(const mr::BackendReply *reply) const
    {
        return dashboardPayloadOf.value(reply).value(QStringLiteral("filter")).toObject()
            .value(QStringLiteral("region")).toString();
    }

    /// GetCurrentRun's answer; empty answers {} like any other read.
    QJsonObject currentRun;
    QList<QPointer<mr::BackendReply>> dashboards;
    QPointer<mr::BackendReply> settingsReply;
    QJsonObject settingsPayload;
    QJsonObject lastDashboardPayload;
    QHash<const mr::BackendReply *, QJsonObject> dashboardPayloadOf;
    /// Every message type asked for, in order.
    QStringList types;
    int serial = 0;
};

struct Scene {
    ProgressBackend backend;
    mr::AppController app{&backend, nullptr};
    mr::Formatters formatters;
    mr::JobCatalog jobs;
    mr::RoleCatalog roles;
    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QString errors;

    /// \a custom, when given, is the whole window instead of the ring or the dashboard.
    bool create(bool reduceMotion, const QString &style = QStringLiteral("harendotes"),
                bool dark = true, bool dashboard = false, const QByteArray &custom = {})
    {
        app.setThemeMode(dark ? QStringLiteral("dark") : QStringLiteral("light"));
        auto *context = engine.rootContext();
        context->setContextProperty(QStringLiteral("App"), &app);
        context->setContextProperty(QStringLiteral("Fmt"), &formatters);
        context->setContextProperty(QStringLiteral("Jobs"), &jobs);
        context->setContextProperty(QStringLiteral("Roles"), &roles);
        context->setContextProperty(QStringLiteral("ReduceMotion"), reduceMotion);
        context->setContextProperty(QStringLiteral("ForceUiStyle"), style);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &warnings) {
            for (const auto &warning : warnings)
                errors += warning.toString() + QLatin1Char('\n');
        });
        QQmlComponent component(&engine);
        QByteArray source = custom;
        if (source.isEmpty())
            source = dashboard ? QByteArray(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 1100; height: 760; visible: true; color: Theme.contentBackground
    DashboardPage { objectName: "dashboard"; anchors.fill: parent }
})") : QByteArray(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    id: shell
    width: 420; height: 340; visible: true; color: Theme.contentBackground
    property int clicks: 0
    MouseArea { anchors.fill: parent; onClicked: shell.clicks += 1 }
    ProgressRing {
        id: ring; objectName: "ring"; width: 200; height: 200; anchors.centerIn: parent
        maximum: 2000; value: 1980; label: String(value)
        detail: Fmt.percent(value / maximum, 1)
    }
    AchievementConfetti { objectName: "confetti"; anchors.fill: parent }
})");
        component.setData(source, QUrl());
        root.reset(component.create());
        const auto componentErrors = component.errors();
        for (const auto &error : componentErrors)
            errors += error.toString() + QLatin1Char('\n');
        return root != nullptr;
    }

    QQuickWindow *window() const { return qobject_cast<QQuickWindow *>(root.get()); }
    QObject *find(const char *name) const
    {
        if (auto *owned = root->findChild<QObject *>(QLatin1String(name))) return owned;
        // Repeater delegates belong to their creation context, while their visual
        // parent is the page. Inspect the rendered item tree as well.
        std::function<QQuickItem *(QQuickItem *)> visit = [&](QQuickItem *item) -> QQuickItem * {
            if (item->objectName() == QLatin1String(name)) return item;
            const auto children = item->childItems();
            for (auto *child : children) if (auto *match = visit(child)) return match;
            return nullptr;
        };
        return window() ? visit(window()->contentItem()) : nullptr;
    }
};

/// A dashboard answer with CN at \a cn and TC at \a tc (goal 100, baseline 0).
inline QJsonObject regionalSnapshot(int cn, int tc)
{
    QJsonObject snapshot = ProgressBackend::snapshot(cn);
    snapshot.insert(QStringLiteral("achievements"),
                    QJsonArray{ProgressBackend::regionSnapshot(QStringLiteral("CN"), cn),
                               ProgressBackend::regionSnapshot(QStringLiteral("TC"), tc, 100, 0)});
    return snapshot;
}
} // namespace
