#pragma once

#include "CollectorRefusalTestSupport.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "DutyCatalog.h"
#include "Formatters.h"
#include "GameNames.h"
#include "IBackend.h"
#include "JobCatalog.h"
#include "LanguageManager.h"
#include "RoleCatalog.h"
#include "StatsModels.h"

#include <QDir>
#include <QFile>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <QTimer>
#include <algorithm>
#include <limits>
#include <memory>
#include <tuple>
#include <utility>

namespace {

QJsonObject duty(const QJsonValue &id, const QJsonValue &category, int completions,
                 int attempts = 100, const QString &name = QStringLiteral("recorded duty"))
{
    return {{QStringLiteral("content_id"), id}, {QStringLiteral("duty_category"), category},
            {QStringLiteral("duty_name"), name}, {QStringLiteral("completed_count"), completions},
            {QStringLiteral("attempt_count"), attempts}};
}

QJsonArray compositionRows()
{
    return {duty(15, QString::fromUtf8("四人迷宫"), 3),
            duty(16, QString::fromUtf8("四人迷宫"), 2),
            duty(830, QString::fromUtf8("讨伐歼灭战"), 5),
            duty(42, QString::fromUtf8("行会令"), 5),
            // A main-scenario name never turns a different content identity into a member.
            duty(1, QString::fromUtf8("四人迷宫"), 10, 100,
                 QString::fromUtf8("最终决战天幕魔导城")),
            duty(QJsonValue::Null, QString::fromUtf8("四人迷宫"), 7),
            duty(999999, QString::fromUtf8("讨伐歼灭战"), 4),
            duty(QJsonValue::Null, QJsonValue::Null, 6)};
}

class StatisticsBackend final : public mr::IBackend
{
public:
    QJsonArray rows = compositionRows();
    QJsonArray jobRows;
    QJsonObject dashboard;
    bool fail = false;
    int requests = 0;

    QString backendName() const override { return QStringLiteral("composition-test"); }
    bool isConnected() const override { return true; }
    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        auto *reply = new mr::BackendReply(QString::number(++m_serial), type, this);
        QJsonObject answer;
        const bool statsRows = type == QLatin1String("GetDungeonStats") || type == QLatin1String("GetJobStats");
        const bool rejected = fail && statsRows;
        if (statsRows) {
            ++requests;
            const QJsonArray source = type == QLatin1String("GetDungeonStats") ? rows : jobRows;
            const int page = payload.value(QStringLiteral("page")).toInt(1);
            const int pageSize = payload.value(QStringLiteral("page_size")).toInt(200);
            QJsonArray items;
            for (int i = (page - 1) * pageSize; i < qMin(page * pageSize, static_cast<int>(source.size())); ++i)
                items.append(source.at(i));
            answer = {{QStringLiteral("items"), items},
                      {QStringLiteral("distinct_count"), source.size()},
                      {QStringLiteral("page_info"), QJsonObject{
                          {QStringLiteral("page"), page}, {QStringLiteral("page_size"), pageSize},
                          {QStringLiteral("total"), source.size()}}}};
            // The Collector fingerprints a multi-page aggregate (contracts/ipc-v1.schema.json).
            if (source.size() > pageSize)
                answer.insert(QStringLiteral("snapshot_id"), QString(64, u'c'));
        } else if (type == QLatin1String("GetDashboardStats")) {
            answer = dashboard;
        }
        QTimer::singleShot(0, reply, [reply, answer, rejected, type] {
            if (rejected)
                reply->fail(QStringLiteral("ERR_INTERNAL"), QString::fromUtf8("读取失败测试"));
            else
                mrtest::answerUnmodelled(reply, type, answer);
        });
        return reply;
    }

private:
    int m_serial = 0;
};

QVariantMap bucket(const QVariantList &buckets, const QString &label)
{
    for (const QVariant &value : buckets) {
        if (value.toMap().value(QStringLiteral("label")).toString() == label)
            return value.toMap();
    }
    return {};
}

qint64 count(const QVariantList &buckets, const char *label)
{
    return bucket(buckets, QString::fromUtf8(label)).value(QStringLiteral("completed_count")).toLongLong();
}

// The RunFilter part a bucket hands to App.showHistoryForCompletions.
QVariantMap history(const QVariantList &buckets, const char *label)
{
    const QVariantMap found = bucket(buckets, QString::fromUtf8(label));
    // A label that names no bucket is no "empty filter".
    if (found.isEmpty())
        return {{QStringLiteral("missing_bucket"), QString::fromUtf8(label)}};
    return found.value(QStringLiteral("history_filter")).toMap();
}

QVariantMap byCategory(const char *category)
{
    return {{QStringLiteral("duty_category"), QVariantList{QString::fromUtf8(category)}}};
}

QVariantMap byContent(std::initializer_list<qint64> ids)
{
    QVariantList values;
    for (const qint64 id : ids)
        values.append(id);
    return {{QStringLiteral("content_id"), values}};
}

qint64 total(const QVariantList &buckets)
{
    qint64 result = 0;
    for (const QVariant &value : buckets)
        result += value.toMap().value(QStringLiteral("completed_count")).toLongLong();
    return result;
}

using mrtest::findVisualItem;
using mrtest::findVisualItems;
using mrtest::qmlList;

qreal sceneLeft(QQuickItem *item)
{
    return item->mapToScene(QPointF(0, 0)).x();
}

// The right edge of the widest child, relative to the layout: more than the
// layout's own width means a column spilled past the card's margin.
qreal childrenRight(QQuickItem *layout)
{
    qreal right = 0;
    const QList<QQuickItem *> children = layout->childItems();
    for (QQuickItem *child : children)
        right = qMax(right, child->x() + child->width());
    return right;
}

struct Scene {
    StatisticsBackend backend;
    mr::AppController controller{&backend, nullptr};
    mr::Formatters formatters;
    mr::JobCatalog jobs;
    mr::RoleCatalog roles;
    mr::AppSettings settings;
    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QString errors;
    QStringList warnings;

    bool create(const QString &theme, const QString &style, int width, bool graphs,
                const QString &pageType = QStringLiteral("DungeonsPage"))
    {
        controller.setThemeMode(theme);
        engine.rootContext()->setContextProperty(QStringLiteral("App"), &controller);
        engine.rootContext()->setContextProperty(QStringLiteral("Fmt"), &formatters);
        engine.rootContext()->setContextProperty(QStringLiteral("Jobs"), &jobs);
        engine.rootContext()->setContextProperty(QStringLiteral("Roles"), &roles);
        engine.rootContext()->setContextProperty(QStringLiteral("Settings"), &settings);
        engine.rootContext()->setContextProperty(QStringLiteral("Names"), mr::GameNames::shared());
        if (auto *language = mr::LanguageManager::instance()) {
            engine.rootContext()->setContextProperty(QStringLiteral("Lang"), language);
            language->attachEngine(&engine);
        }
        engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        engine.rootContext()->setContextProperty(QStringLiteral("ForceUiStyle"), style);
        engine.rootContext()->setContextProperty(QStringLiteral("GraphsAvailable"), graphs);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine,
                         [this](const QList<QQmlError> &list) {
            for (const auto &warning : list)
                warnings.append(warning.toString());
        });
        const QByteArray qml = QByteArrayLiteral(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: )") + QByteArray::number(width) + QByteArrayLiteral(R"(; height: 920; visible: true
    color: Theme.windowBackground
    )") + pageType.toUtf8() + QByteArrayLiteral(R"( { objectName: "dungeonsPage"; anchors.fill: parent; anchors.margins: 24 }
})");
        QQmlComponent component(&engine);
        component.setData(qml, QUrl());
        root.reset(component.create());
        const QList<QQmlError> componentErrors = component.errors();
        for (const auto &error : componentErrors)
            errors += error.toString() + QLatin1Char('\n');
        controller.dungeons()->reload();
        if (pageType == QLatin1String("JobsPage"))
            controller.jobs()->reload();
        if (pageType == QLatin1String("DashboardPage"))
            controller.refreshDashboard();
        return root != nullptr;
    }

    QQuickWindow *window() const { return qobject_cast<QQuickWindow *>(root.get()); }
    QQuickItem *item(const QString &name) const { return findVisualItem(window()->contentItem(), name); }

    bool capture(const QString &name) const
    {
        const QString evidence = qEnvironmentVariable("MR_COMPOSITION_SCREENSHOT_DIR");
        if (evidence.isEmpty()) return true;
        QTest::qWait(80);
        return QDir().mkpath(evidence) && window()->grabWindow().save(QDir(evidence).filePath(name));
    }

    /// The count of the Repeater named \a name, or -1 when there is none.
    int repeaterCount(const char *name) const
    {
        auto *repeater = root->findChild<QObject *>(QString::fromLatin1(name));
        return repeater ? repeater->property("count").toInt() : -1;
    }
};
} // namespace
