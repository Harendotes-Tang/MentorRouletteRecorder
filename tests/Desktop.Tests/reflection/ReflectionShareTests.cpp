#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "ReflectionShareChecks.h"
#include "ReflectionShareController.h"
#include "BundledFonts.h"
#include "AppSettings.h"
#include "DisplayTimeZone.h"
#include "Formatters.h"
#include "JobCatalog.h"
#include "GameNames.h"
#include "LanguageManager.h"

#include <QDir>
#include <QDate>
#include <QDateTime>
#include <QTimeZone>
#include <QFileInfo>
#include <QFile>
#include <QGuiApplication>
#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QImage>
#include <QPainterPath>
#include <QLocale>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRawFont>
#include <QQuickStyle>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QWheelEvent>
#include <QScopeGuard>
#include <QtMath>

#include <memory>
#include <utility>

namespace {
using mrtest::findVisualItem;

}
namespace {
class ReflectionShareTests : public QObject
{
    Q_OBJECT
private:
private Q_SLOTS:
    void bundledFontsUseOriginalStaticGlyphs_data() {
        QTest::addColumn<QString>("family");
        QTest::addColumn<QString>("resource");
        QTest::addColumn<bool>("bold");
        QTest::newRow("serif-regular") << QStringLiteral("MR Reflection Serif")
            << QStringLiteral(":/resources/fonts/NotoSerifSC-Regular.otf") << false;
        QTest::newRow("serif-bold") << QStringLiteral("MR Reflection Serif")
            << QStringLiteral(":/resources/fonts/NotoSerifSC-Bold.otf") << true;
        QTest::newRow("sans-regular") << QStringLiteral("Noto Sans SC")
            << QStringLiteral(":/resources/fonts/NotoSansSC-Regular.otf") << false;
    }

    void bundledFontsUseOriginalStaticGlyphs() {
        QFETCH(QString, family);
        QFETCH(QString, resource);
        QFETCH(bool, bold);
        QFont requested(family);
        requested.setPixelSize(40);
        requested.setBold(bold);
        QCOMPARE(QFontInfo(requested).family(), family);
        const QRawFont actual = QRawFont::fromFont(requested);
        const QRawFont expected(resource, 40);
        QVERIFY(actual.isValid());
        QVERIFY(expected.isValid());
        // 比较实际字体轮廓表，既防止系统字体替换，也防止变量字体或伪粗体冒充静态字重。
        const QByteArray outlines = expected.fontTable("CFF ");
        QVERIFY(!outlines.isEmpty());
        QCOMPARE(actual.fontTable("CFF "), outlines);
        const QString supportedSample = QStringLiteral("末日暗影亚马乌罗提赤色熊喵龙巢神殿导随记录心得");
        for (QChar character : supportedSample)
            QVERIFY2(actual.supportsCharacter(character), qPrintable(QString(character)));
        if (resource.contains(QStringLiteral("NotoSerifSC"))) {
            // Curve 的字形缓存会把字体复制到64px；Windows按同名字体重新选脸时，
            // cmap/CFF读对也可能取错轮廓，所以必须检查缩放后的实际路径。
            QRawFont resized = actual;
            resized.setPixelSize(64);
            const QRawFont expected64(resource, 64);
            const QString outlineSample = QStringLiteral("日马提ヴォルカニック・ハートABC");
            for (QChar character : outlineSample) {
                const QString sample(character);
                const auto glyphs = resized.glyphIndexesForString(sample);
                const auto expectedGlyphs = expected64.glyphIndexesForString(sample);
                QCOMPARE(glyphs, expectedGlyphs);
                QVERIFY(!glyphs.isEmpty() && glyphs.first() != 0);
                const QPainterPath path = resized.pathForGlyph(glyphs.first());
                const QPainterPath reference = expected64.pathForGlyph(expectedGlyphs.first());
                QVERIFY2(!path.isEmpty() && !reference.isEmpty(), qPrintable(sample));
                QCOMPARE(path, reference);
            }
        }
    }

    void referenceHeadingFitsBeforeElidingName() {
        QQmlEngine engine;
        QList<QQmlError> warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) { warnings.append(errors); });
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import MentorRecorder
Window { visible: true; width: 1200; height: 600
    ReflectionShareHeading { objectName: "heading"; width: 1000
        gameIdentity: "测试冒险者@白银乡"; countLabel: "共 3 条"
        dateOptions: ["2026.10.09 – 2026.10.12", "2026.10.09 – 10.12", "10.09 – 10.12"]
    }
})", QUrl());
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *heading = findVisualItem(window->contentItem(), QStringLiteral("heading"));
        auto *name = findVisualItem(heading, QStringLiteral("reflectionShareCharacterName"));
        auto *server = findVisualItem(heading, QStringLiteral("reflectionShareServerName"));
        auto *date = findVisualItem(heading, QStringLiteral("reflectionShareTimeText"));
        QVERIFY(name && server && date);
        QStringList seen;
        bool elided = false;
        // 从宽到窄跨过实际字体的三个日期档位；省略角色名必须发生在最后一档之后。
        for (int width = 1000; width >= 360; width -= 8) {
            heading->setWidth(width);
            QTest::qWait(16);
            const QString selected = heading->property("dateLabel").toString();
            if (seen.isEmpty() || seen.last() != selected) seen.append(selected);
            if (name->property("truncated").toBool()) {
                QCOMPARE(selected, QStringLiteral("10.09 – 10.12"));
                elided = true;
            }
            QCOMPARE(server->property("text").toString(), QStringLiteral("@白银乡"));
            QTRY_VERIFY(server->mapRectToItem(heading, server->boundingRect()).right() <= width + 1);
            QTRY_VERIFY(date->mapRectToItem(heading, date->boundingRect()).right() <= width + 1);
        }
        QCOMPARE(seen, QStringList({QStringLiteral("2026.10.09 – 2026.10.12"),
                                    QStringLiteral("2026.10.09 – 10.12"), QStringLiteral("10.09 – 10.12")}));
        QVERIFY(elided);
        heading->setProperty("gameIdentity", QStringLiteral("OnlyName"));
        QTRY_VERIFY(!server->isVisible());
        QCOMPARE(name->property("text").toString(), QStringLiteral("OnlyName"));
        heading->setProperty("gameIdentity", QString());
        QTRY_VERIFY(!findVisualItem(heading, QStringLiteral("reflectionShareGameIdentity"))->isVisible());
        QVERIFY2(warnings.isEmpty(), warnings.isEmpty() ? "" : qPrintable(warnings.first().toString()));
    }
    void initTestCase() {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
    }
    void localizedExportTitlesRemainComplete_data() {
        QTest::addColumn<QString>("language");
        QTest::addColumn<bool>("single");
        QTest::addColumn<int>("contentId");
        for (const QString &language : {QStringLiteral("en"), QStringLiteral("ja")}) {
            QTest::newRow(qPrintable(language + QStringLiteral("-single"))) << language << true << 1057;
            QTest::newRow(qPrintable(language + QStringLiteral("-collection"))) << language << false << 1057;
        }
        QTest::newRow("en-single-closing-parenthesis") << QStringLiteral("en") << true << 175;
        QTest::newRow("ja-single-closing-parenthesis") << QStringLiteral("ja") << true << 863;
        QTest::newRow("ja-collection-closing-quote") << QStringLiteral("ja") << false << 620;
    }
    void localizedExportTitlesRemainComplete() {
        QFETCH(QString, language);
        QFETCH(bool, single);
        QFETCH(int, contentId);
        const QString previousLanguage = mr::LanguageManager::currentCode();
        const QLocale previousLocale;
        const QFont previousFont = QGuiApplication::font();
        mr::LanguageManager lang(nullptr);
        mr::GameNames names;
        mr::Formatters formatters;
        mr::JobCatalog jobs;
        mr::ReflectionShareController controller;
        QQmlEngine engine;
        const auto restoreLanguage = qScopeGuard([&] {
            lang.attachEngine(nullptr);
            lang.setLanguage(previousLanguage);
            QLocale::setDefault(previousLocale);
            QGuiApplication::setFont(previousFont);
        });
        lang.initialize(language);
        QVERIFY(QCoreApplication::translate("ReflectionShareCard", "导随记录") != QStringLiteral("导随记录"));
        lang.attachEngine(&engine);
        engine.rootContext()->setContextProperty(QStringLiteral("Fmt"), &formatters);
        engine.rootContext()->setContextProperty(QStringLiteral("Jobs"), &jobs);
        engine.rootContext()->setContextProperty(QStringLiteral("Names"), &names);
        engine.rootContext()->setContextProperty(QStringLiteral("Lang"), &lang);
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import MentorRecorder
Window { visible: true; width: 1180; height: 1000
    ReflectionShareCard { width: 1140 }
})", QUrl());
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *card = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareCard"));
        QVERIFY(card);
        QVariantMap run{{QStringLiteral("content_id"), contentId},
                        {QStringLiteral("duty_name"), QStringLiteral("记录中的中文名")},
                        {QStringLiteral("job_id"), 19}, {QStringLiteral("result"), QStringLiteral("COMPLETED")},
                        {QStringLiteral("matched_at_utc"), QStringLiteral("2026-10-18T12:00:00Z")},
                        {QStringLiteral("reflection"), QVariantMap{{QStringLiteral("text"), QStringLiteral("Full exported reflection.")}}}};
        if (single) card->setProperty("runData", run);
        else card->setProperty("runsData", QVariantList{run, run});
        QTRY_COMPARE(visibleEntries(card).size(), single ? 1 : 2);
        auto *entry = visibleEntries(card).constFirst();
        auto *title = findVisualItem(entry, QStringLiteral("reflectionShareDutyTitle"));
        auto *metadata = findVisualItem(entry, QStringLiteral("reflectionShareResultText"));
        QVERIFY(title && metadata);
        // 这一条专测行尾右括号；轮廓度量准确后，原来的640宽可容纳整行。
        // 显式收窄此测试样本，继续覆盖真实换行后的括号归属。
        if (single && language == QLatin1String("en") && contentId == 175)
            title->setWidth(320);
        const QString expected = names.duty(contentId, run.value(QStringLiteral("duty_name")).toString());
        QVERIFY(!expected.isEmpty());
        QVERIFY(expected != run.value(QStringLiteral("duty_name")).toString());
        QTRY_COMPARE(QString(title->property("text").toString()).remove(QLatin1Char('\n')), expected);
        title->ensurePolished();
        QVERIFY(!title->property("truncated").toBool());
        QVERIFY(metadata->y() >= title->y() + title->height());
        if (single) {
            QVERIFY(title->property("lineCount").toInt() >= 2);
            const QString wrapped = title->property("text").toString();
            if (contentId == 1057 && language == QLatin1String("en")) {
                QVERIFY(wrapped.section(QLatin1Char('\n'), 0, 0).contains(QStringLiteral("Custom Match")));
            } else if (contentId == 1057) {
                for (const QString &word : {QStringLiteral("ベイサイド"), QStringLiteral("バトルグラウンド"), QStringLiteral("カスタムマッチ")})
                    QVERIFY2(wrapped.contains(word), qPrintable(wrapped));
                QVERIFY(!wrapped.contains(QStringLiteral("\n・")));
            } else if (language == QLatin1String("ja") && contentId == 863) {
                QVERIFY2(wrapped.section(QLatin1Char('\n'), 0, 0).contains(QStringLiteral("ヴォルカニック・")), qPrintable(wrapped));
            }
        } else {
            auto *heading = findVisualItem(card, QStringLiteral("reflectionShareCollectionTitle"));
            auto *details = findVisualItem(card, QStringLiteral("reflectionShareCollectionMeta"));
            QVERIFY(heading && details);
            heading->ensurePolished();
            QVERIFY(heading->property("paintedWidth").toReal() <= heading->width() + 0.5);
            QVERIFY(heading->x() + heading->width() <= 706);
            QVERIFY(details->y() >= heading->y() + heading->height());
            QVERIFY(!heading->property("truncated").toBool());
        }
        const QString closingPunctuation = QStringLiteral(")）]】」』・：");
        const QStringList titleLines = title->property("text").toString().split(QLatin1Char('\n'));
        for (const QString &line : titleLines) {
            const QString trimmed = line.trimmed();
            QVERIFY2(trimmed.isEmpty() || !closingPunctuation.contains(trimmed.front()), qPrintable(title->property("text").toString()));
        }
        auto *date = findVisualItem(card, QStringLiteral("reflectionShareExportDate"));
        auto *brand = findVisualItem(card, QStringLiteral("reflectionShareBrand"));
        auto *footer = findVisualItem(card, QStringLiteral("reflectionShareFooterLine"));
        QVERIFY(date && brand && footer);
        QCOMPARE(brand->property("text").toString(), language == QLatin1String("en")
            ? QStringLiteral("Powered by Mentor Recorder") : QStringLiteral("Powered by メンターレコーダー"));
        QVERIFY(footer->property("stacked").toBool());
        QVERIFY(brand->y() + brand->baselineOffset() >= date->y() + date->baselineOffset() + 28);
        QVERIFY(qAbs(brand->x() + (brand->width() / 2) - (footer->width() / 2)) < 0.5);
        QVERIFY(!date->property("truncated").toBool());
        QVERIFY(!brand->property("truncated").toBool());
        QVERIFY(brand->property("implicitWidth").toReal() <= brand->width() + 0.5);
        QVERIFY(footer->width() <= 520);
        const qreal scale = card->property("templateScale").toReal();
        const QRectF brandBounds = brand->mapRectToItem(card, brand->boundingRect());
        QVERIFY(brandBounds.bottom() <= card->height() - (36 * scale));
        QTemporaryDir output;
        QSignalSpy saved(&controller, &mr::ReflectionShareController::saved);
        const QString filename = QStringLiteral("localized-%1-%2%3.png")
            .arg(language, single ? QStringLiteral("single") : QStringLiteral("collection"),
                 contentId == 1057 ? QString() : QStringLiteral("-%1").arg(contentId));
        const QString path = output.filePath(filename);
        controller.saveTo(card, path);
        QTRY_COMPARE(saved.count(), 1);
        QVERIFY(!QImage(path).isNull());
        const QString evidence = qEnvironmentVariable("MR_REFLECTION_SHARE_SCREENSHOT_DIR");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            QVERIFY(QImage(path).save(QDir(evidence).filePath(filename)));
        }
    }
    void partialFailureRetriesOnlyFailedAndCombinedOverflowIsExplicit() {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
Window {
    width: 600; height: 450; visible: true
    Rectangle { objectName: "first"; width: 300; height: 150; color: "magenta" }
    Rectangle { objectName: "second"; y: 160; width: 300; height: 180; color: "cyan" }
    Rectangle { objectName: "tooLarge"; x: 400; width: 100; height: 20000; color: "white" }
})", QUrl());
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *first = root->findChild<QQuickItem *>(QStringLiteral("first"));
        auto *second = root->findChild<QQuickItem *>(QStringLiteral("second"));
        auto *tooLarge = root->findChild<QQuickItem *>(QStringLiteral("tooLarge"));
        QVERIFY(first && second && tooLarge);
        second->setVisible(false);
        QTemporaryDir target;
        mr::ReflectionShareController controller;
        QSignalSpy saved(&controller, &mr::ReflectionShareController::saved);
        const auto entry = [](const QString &id, QQuickItem *item) {
            return QVariantMap{{QStringLiteral("run_id"), id}, {QStringLiteral("label"), QStringLiteral("同名")},
                {QStringLiteral("item"), QVariant::fromValue<QObject *>(item)}};
        };
        controller.saveBatchTo({entry(QStringLiteral("a"), first), entry(QStringLiteral("b"), second)}, target.path());
        QTRY_VERIFY(!controller.busy());
        QCOMPARE(saved.count(), 1);
        QCOMPARE(controller.successfulCount(), 1);
        QCOMPARE(controller.failedCount(), 1);
        QCOMPARE(controller.batchResults().at(1).toMap().value(QStringLiteral("run_id")).toString(), QStringLiteral("b"));
        QVERIFY(controller.batchResults().at(1).toMap().value(QStringLiteral("error")).toString().contains(QStringLiteral("预览")));
        const QString firstPath = controller.batchResults().at(0).toMap().value(QStringLiteral("path")).toString();
        const QImage before(firstPath);
        first->setProperty("color", QColor("black"));
        second->setVisible(true);
        controller.retryFailed();
        QTRY_VERIFY(!controller.busy());
        QCOMPARE(saved.count(), 2);
        QCOMPARE(controller.successfulCount(), 2);
        QCOMPARE(controller.failedCount(), 0);
        QCOMPARE(controller.batchResults().at(0).toMap().value(QStringLiteral("path")).toString(), firstPath);
        QCOMPARE(QImage(firstPath), before);
        QCOMPARE(QDir(target.path()).entryList({QStringLiteral("*.png")}, QDir::Files).size(), 2);
        controller.retryFailed();
        QCOMPARE(saved.count(), 2);
        controller.saveTo(tooLarge, target.filePath(QStringLiteral("overflow.png")));
        QTRY_VERIFY(!controller.busy());
        QCOMPARE(saved.count(), 2);
        QVERIFY(controller.feedback().contains(QStringLiteral("逐条 PNG")));
        QVERIFY(!QFileInfo::exists(target.filePath(QStringLiteral("overflow.png"))));
        tooLarge->setWidth(8000);
        tooLarge->setHeight(8000);
        controller.saveTo(tooLarge, target.filePath(QStringLiteral("area-overflow.png")));
        QTRY_VERIFY(!controller.busy());
        QCOMPARE(saved.count(), 2);
        QVERIFY(controller.feedback().contains(QStringLiteral("5000 万像素")));
        QVERIFY(!QFileInfo::exists(target.filePath(QStringLiteral("area-overflow.png"))));
        controller.saveBatchTo({entry(QStringLiteral("a"), first)}, {});
        QCOMPARE(saved.count(), 2);
        QCOMPARE(controller.successfulCount(), 0);
        QVERIFY(controller.feedback().contains(QStringLiteral("取消")));
        controller.saveBatchTo({entry(QStringLiteral("a"), first)}, target.filePath(QStringLiteral("missing")));
        QCOMPARE(saved.count(), 2);
        QVERIFY(controller.feedback().contains(QStringLiteral("不存在")));
    }
    void actualPngContainsFullOffscreenLongText() {
        QQmlEngine engine;
        const QString text = QStringLiteral("长中文心得：这是完整文字，不应该成为首页的两行摘要。\n").repeated(55);
        engine.rootContext()->setContextProperty(QStringLiteral("LongText"), text);
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
Window {
    width: 800; height: 600; visible: true
    Rectangle {
        objectName: "card"; width: 680; height: body.height + 120; color: "white"
        Text { id: body; objectName: "body"; x: 32; y: 32; width: 616;
            text: LongText; textFormat: Text.PlainText; wrapMode: Text.Wrap; font.pixelSize: 20; color: "black" }
        Rectangle { x: 32; y: parent.height - 64; width: 30; height: 30; color: "magenta" }
    }
})", QUrl());
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *card = root->findChild<QQuickItem *>(QStringLiteral("card"));
        QVERIFY(card);
        QVERIFY(card->height() > window->height());
        QCOMPARE(root->findChild<QObject *>(QStringLiteral("body"))->property("text").toString(), text);
        QTemporaryDir target;
        QVERIFY(target.isValid());
        mr::ReflectionShareController controller;
        QSignalSpy saved(&controller, &mr::ReflectionShareController::saved);
        const QString path = target.filePath(QStringLiteral("long.png"));
        controller.saveTo(card, path);
        QTRY_COMPARE(saved.count(), 1);
        QVERIFY(!controller.busy());
        QImage png(path);
        QVERIFY(!png.isNull());
        const qreal ratio = window->effectiveDevicePixelRatio();
        QCOMPARE(png.size(), QSize(qCeil(card->width()), qCeil(card->height())) * ratio);
        // 此标记在真实窗口视口之外，PNG 包含它才能证明保存了完整卡片。
        QCOMPARE(png.pixelColor(qRound(45 * ratio), png.height() - qRound(50 * ratio)), QColor("magenta"));
        QCOMPARE(controller.savedPath(), path);
        controller.saveTo(card, target.filePath(QStringLiteral("missing/failed.png")));
        QTRY_VERIFY(!controller.busy());
        QCOMPARE(saved.count(), 1);
        QVERIFY(controller.savedPath().isEmpty());
        QVERIFY(controller.feedback().contains(QStringLiteral("无法创建")));
        QCOMPARE(root->findChild<QObject *>(QStringLiteral("body"))->property("text").toString(), text);
    }
    void cancelAndWriteFailureNeverReportSuccess() {
        mr::ReflectionShareController controller;
        QSignalSpy saved(&controller, &mr::ReflectionShareController::saved);
        controller.saveTo(nullptr, {});
        QCOMPARE(saved.count(), 0);
        QVERIFY(controller.feedback().contains(QStringLiteral("取消")));
        QVERIFY(controller.savedPath().isEmpty());
        controller.saveTo(nullptr, QStringLiteral("not-captured.png"));
        QCOMPARE(saved.count(), 0);
        QVERIFY(controller.feedback().contains(QStringLiteral("预览")));
        QTemporaryDir target;
        QImage image(20, 20, QImage::Format_ARGB32);
        image.fill(Qt::white);
        QString error;
        QVERIFY(!mr::ReflectionShareController::writePng(image, target.filePath(QStringLiteral("missing/fail.png")), &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(saved.count(), 0);
        const QString path = target.filePath(QStringLiteral("valid.png"));
        QVERIFY(mr::ReflectionShareController::writePng(image, path, &error));
        QCOMPARE(QImage(path).size(), image.size());
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ReflectionShare) {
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
    ReflectionShareTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "ReflectionShareTests.moc"
