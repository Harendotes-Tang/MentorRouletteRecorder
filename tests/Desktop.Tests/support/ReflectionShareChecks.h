#pragma once

#include "QmlComponentTestSupport.h"

#include <QImage>
#include <QList>
#include <QQuickItem>
#include <QtMath>

namespace {
using mrtest::findVisualItem;

QList<QQuickItem *> completeCards(QQuickItem *at)
{
    return mrtest::findVisualItems(at, QStringLiteral("reflectionShareCard"));
}

QList<QQuickItem *> visibleEntries(QQuickItem *at)
{
    QList<QQuickItem *> entries;
    if (at->objectName() == QStringLiteral("reflectionShareEntry") && at->isVisible())
        entries.append(at);
    const auto children = at->childItems();
    for (auto *child : children)
        entries.append(visibleEntries(child));
    return entries;
}

bool finalTextHasInk(const QImage &png, QQuickItem *body, QQuickItem *capture, qreal ratio)
{
    // 纹理纸面也有深浅变化，只统计接近正文墨色的像素；范围含基准画布的缩放。
    const QRectF bounds = body->mapRectToItem(capture, body->boundingRect());
    const QColor ink = body->property("color").value<QColor>();
    const int endY = qMin(png.height(), qCeil(bounds.bottom() * ratio));
    int glyphPixels = 0;
    for (int y = qMax(0, endY - qRound(40 * ratio)); y < endY; ++y)
        for (int x = qMax(0, qFloor(bounds.left() * ratio));
             x < qMin(png.width(), qCeil(bounds.right() * ratio)); ++x) {
            const QColor pixel = png.pixelColor(x, y);
            if (pixel.alpha() > 200 && qAbs(pixel.red() - ink.red())
                + qAbs(pixel.green() - ink.green()) + qAbs(pixel.blue() - ink.blue()) < 60)
                ++glyphPixels;
        }
    return glyphPixels > 20;
}
}
