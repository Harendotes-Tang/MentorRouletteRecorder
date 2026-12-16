#pragma once

#include "ReflectionShareController.h"
#include "ShareThemeState.h"
#include "Formatters.h"
#include "JobCatalog.h"

#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickWindow>
#include <memory>

namespace {
using mrtest::ShareThemeState;

/// The example collection of three 武士 runs, matched at \a time (UTC) on 12, 11 and
/// 10 October 2026, over the fields of \a base.
QVariantList exampleCollection(const QVariantMap &base, const QString &time)
{
    const QStringList names{QStringLiteral("伊弗利特讨伐战"), QStringLiteral("神兵要塞帝国南方堡"), QStringLiteral("险峻峡谷塞尔法特尔溪谷")};
    const QStringList notes{QStringLiteral("三剑一豆芽，全明星团队亲情奉献！（美美+1）"), QStringLiteral("有本打就好；；"), QStringLiteral("排了好久才排到…我们猪区还有救吗")};
    QVariantList runs;
    for (int i = 0; i < names.size(); ++i) {
        QVariantMap item = base;
        item.insert(QStringLiteral("duty_name"), names[i]);
        item.insert(QStringLiteral("job_id"), 34);
        item.insert(QStringLiteral("job_name"), QStringLiteral("武士"));
        item.insert(QStringLiteral("matched_at_utc"), QStringLiteral("2026-10-%1T%2Z").arg(12 - i).arg(time));
        item.insert(QStringLiteral("reflection"), QVariantMap{{QStringLiteral("text"), notes[i]}, {QStringLiteral("mood"), QStringLiteral("good")}});
        runs.append(item);
    }
    return runs;
}

/// What a share card or dialog reads from its context (App, Fmt, Jobs), the controller
/// that saves it, the window it is created in and the engine's warnings. A test puts any
/// further context property on context() before create().
struct ShareCardScene
{
    ShareThemeState theme;
    mr::Formatters formatters;
    mr::JobCatalog jobs;
    mr::ReflectionShareController controller;
    QList<QQmlError> warnings;
    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QString errors;

    ShareCardScene()
    {
        context()->setContextProperty(QStringLiteral("App"), &theme);
        context()->setContextProperty(QStringLiteral("Fmt"), &formatters);
        context()->setContextProperty(QStringLiteral("Jobs"), &jobs);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine,
                         [this](const QList<QQmlError> &list) { warnings.append(list); });
    }

    QQmlContext *context() const { return engine.rootContext(); }

    bool create(const QByteArray &qml)
    {
        QQmlComponent component(&engine);
        component.setData(qml, QUrl());
        root.reset(component.create());
        errors = component.errorString();
        return root != nullptr;
    }

    QQuickWindow *window() const { return qobject_cast<QQuickWindow *>(root.get()); }
};
} // namespace
