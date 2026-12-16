// The scene the 动效 suites share: real QML from src/Desktop/qml, loaded from source the way
// UiWorkflowRegressionTests does, over a real AppController on a backend that answers {} to
// every contract request (and refuses any other type, as the Collector does).
// Everything is in an anonymous namespace: each suite gets its own copy inside the shared
// test executable.
#pragma once

#include "AppController.h"
#include "CollectorRefusalTestSupport.h"
#include "IBackend.h"
#include "QmlComponentTestSupport.h"

#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>

#include <memory>

namespace {

class QuietBackend final : public mr::IBackend
{
public:
    QString backendName() const override { return QStringLiteral("mock"); }
    bool isConnected() const override { return true; }
    mr::BackendReply *request(const QString &type, const QJsonObject & = {}) override
    {
        auto *reply = new mr::BackendReply(QString::number(++m_serial), type, this);
        QTimer::singleShot(0, reply, [reply, type] { mrtest::answerUnmodelled(reply, type); });
        return reply;
    }

private:
    int m_serial = 0;
};

/// A QML scene over a real AppController, with ReduceMotion and the style pinned.
struct Scene {
    QuietBackend backend;
    mr::AppController controller{&backend, nullptr};
    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QString errors;

    bool create(const QByteArray &qml, bool reduceMotion, const QString &style = QString())
    {
        controller.setThemeMode(QStringLiteral("light"));
        auto *const context = engine.rootContext();
        context->setContextProperty(QStringLiteral("App"), &controller);
        context->setContextProperty(QStringLiteral("ReduceMotion"), reduceMotion);
        context->setContextProperty(QStringLiteral("ForceUiStyle"), style);
        QQmlComponent component(&engine);
        component.setData(qml, QUrl());
        root.reset(component.create());
        const auto componentErrors = component.errors();
        for (const auto &error : componentErrors)
            errors += error.toString() + QLatin1Char('\n');
        return root != nullptr;
    }

    QQuickWindow *window() const { return qobject_cast<QQuickWindow *>(root.get()); }

    QQuickItem *item(const QString &name) const
    {
        return window() ? mrtest::findVisualItem(window()->contentItem(), name) : nullptr;
    }
};

/// Equal as far as a scale, an opacity or a pixel position can be told apart.
[[maybe_unused]] bool fuzzyEqual(qreal a, qreal b) { return qAbs(a - b) < 0.01; }

} // namespace
