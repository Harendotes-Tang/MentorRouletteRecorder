// The production ImportRecordsDialog in a window of its own over a controller, as the import suites
// that drive it open it (ImportDialogScene), with the keyboard and mouse helpers they share.
// Everything is in an anonymous namespace: each suite gets its own copy inside its test executable.
#pragma once

#include "ImportRecordsController.h"
#include "QmlComponentTestSupport.h"

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QWindow>

namespace {

void typeAscii(QWindow *window, const QByteArray &text)
{
    // QTest::keyClicks only accepts QWidget; its QWindow char overload sends
    // each supplied character as event text, preserving case and punctuation.
    for (char character : text)
        QTest::keyClick(window, character);
}

/// The production ImportRecordsDialog over \a controller, with \a app as App and motion reduced;
/// the engine's QML warnings are collected. Declare \a controller and \a app before the scene.
struct ImportDialogScene
{
    QStringList warnings; // Before the engine: a warning may still arrive while the scene closes.
    mrtest::QmlComponentScene qml;

    ImportDialogScene(mr::ImportRecordsController &controller, QObject &app)
    {
        QQmlContext *context = qml.engine.rootContext();
        context->setContextProperty(QStringLiteral("ImportRecords"), &controller);
        context->setContextProperty(QStringLiteral("App"), &app);
        context->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QObject::connect(&qml.engine, &QQmlEngine::warnings, &qml.engine, [this](const QList<QQmlError> &errors) {
            for (const QQmlError &error : errors)
                warnings.append(error.toString());
        });
    }

    /// A \a width x \a height window with the dialog opened in it; \a probe names the source.
    bool open(int width, int height, const char *probe)
    {
        return load(QStringLiteral(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: %1; height: %2; visible: true
    ImportRecordsDialog { Component.onCompleted: open() }
})").arg(width).arg(height).toUtf8(), probe);
    }

    /// Any other window around the dialog.
    bool load(const QByteArray &source, const char *probe)
    {
        return qml.create(source, QStringLiteral("/dialogs/") + QLatin1String(probe));
    }

    QQuickWindow *window() const { return qml.window(); }

    template <typename T = QQuickItem>
    T *find(const char *name) const
    {
        return qml.root->findChild<T *>(QLatin1String(name));
    }
};

QPoint itemCenter(QQuickItem *item)
{
    return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
}

} // namespace
