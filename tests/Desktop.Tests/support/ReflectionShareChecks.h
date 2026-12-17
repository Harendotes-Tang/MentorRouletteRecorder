#pragma once

#include "BundledFonts.h"
#include "QmlComponentTestSupport.h"

#include <QDir>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QList>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QtMath>

namespace {
using mrtest::findVisualItem;

// Font discovery must run before the suite creates QML, with a fresh application per process.
template<typename Suite>
int runReflectionShareSuite(int argc, char **argv)
{
#ifdef Q_OS_WIN
    const bool bundledFontsOnly = qEnvironmentVariableIsSet("MR_REFLECTION_SHARE_BUNDLED_FONTS_ONLY");
    // 独立离屏进程从空字体目录启动，验证另一台电脑没有系统 Noto 时的真实内置资源。
    QTemporaryDir isolatedFontDirectory;
    if (bundledFontsOnly) {
        if (!isolatedFontDirectory.isValid())
            return 6;
        qputenv("QT_QPA_FONTDIR", isolatedFontDirectory.path().toUtf8());
    }
#endif
    QGuiApplication app(argc, argv);
    // 与生产 main.cpp 保持相同的字形栅格化方式，度量和 PNG 使用同一组提示信息。
    QQuickWindow::setTextRenderType(QQuickWindow::NativeTextRendering);
#ifdef Q_OS_WIN
    if (bundledFontsOnly && (QFontDatabase::hasFamily(QStringLiteral("Noto Serif SC"))
                             || QFontDatabase::hasFamily(QStringLiteral("Noto Sans SC")))) {
        qCritical("Bundled-font regression must start without system Noto fonts.");
        return 6;
    }
    // 普通模式先加载开发机的系统 Noto，再注册内置版本，覆盖同名字体已安装的情况。
    const QDir windowsDir(qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows")));
    const QDir userFonts(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
                         + QStringLiteral("/Microsoft/Windows/Fonts"));
    int preloadedNotoCount = 0;
    if (!bundledFontsOnly) {
        for (const QDir &directory : {QDir(windowsDir.filePath(QStringLiteral("Fonts"))), userFonts}) {
            const QStringList files = directory.entryList({QStringLiteral("Noto*SC*.ttf")}, QDir::Files);
            for (const QString &file : files)
                if (QFontDatabase::addApplicationFont(directory.filePath(file)) >= 0)
                    ++preloadedNotoCount;
        }
    }
    qInfo() << "Preloaded system Noto files:" << preloadedNotoCount;
#endif
    if (!mr::registerBundledFonts())
        return 6;
    QFont font = QGuiApplication::font();
    font.setFamilies({QStringLiteral("Noto Sans SC")});
    QGuiApplication::setFont(font);
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    Suite tests;
    return QTest::qExec(&tests, argc, argv);
}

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
