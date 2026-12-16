// The 导随心得 share card as a picture: reference pictures and empty mood, identity wrapping and
// readable names. The fonts and the dialog are in ReflectionShareTests.cpp and ReflectionShareDialogTests.cpp.

#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "ReflectionShareCardScene.h"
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
QString headingInkAlignmentError(const QImage &png, QQuickItem *card, qreal ratio)
{
    // 检查实际 PNG 墨迹，避免“基线相同”掩盖字号、字重不同造成的视觉偏移。
    auto *heading = findVisualItem(card, card->property("single").toBool()
        ? QStringLiteral("reflectionShareSingleHeading") : QStringLiteral("reflectionShareCollectionMeta"));
    if (!heading) return QStringLiteral("缺少可验证题头");
    const qreal targetCenter = heading->property("firstLineCenter").toReal();
    qreal topCenter = png.height();
    qreal bottomCenter = 0;
    QStringList centers;
    for (const char *name : {"reflectionShareEyebrow", "reflectionShareCharacterName",
                             "reflectionShareServerName", "reflectionShareCount", "reflectionShareTimeText"}) {
        auto *label = findVisualItem(card, QString::fromLatin1(name));
        if (!label || !label->isVisible()) continue;
        // 数学布局严格对齐；独立于下方抗锯齿栅格化的像素容差。
        const QFontMetricsF metrics(label->property("font").value<QFont>());
        QString firstLine = label->property("text").toString().section(QLatin1Char('\n'), 0, 0);
        if (label->objectName() == QStringLiteral("reflectionShareCharacterName"))
            firstLine = metrics.elidedText(firstLine, Qt::ElideRight, label->width());
        const QRectF glyphs = metrics.tightBoundingRect(firstLine);
        const qreal layoutCenter = label->mapToItem(heading,
            QPointF(0, label->baselineOffset() + glyphs.center().y())).y();
        if (qAbs(layoutCenter - targetCenter) > 0.02)
            return QStringLiteral("题头轮廓中心未对齐：%1，偏差 %2").arg(QString::fromLatin1(name)).arg(layoutCenter - targetCenter);
        const QRectF mapped = label->mapRectToItem(card, label->boundingRect());
        const QRect region = QRectF(mapped.x() * ratio, mapped.y() * ratio,
                                     mapped.width() * ratio, mapped.height() * ratio).toAlignedRect()
                                 .intersected(png.rect());
        const QColor ink = label->property("color").value<QColor>();
        QRect inkBounds;
        for (int y = region.top(); y <= region.bottom(); ++y)
            for (int x = region.left(); x <= region.right(); ++x) {
                const QColor pixel = png.pixelColor(x, y);
                if (pixel.alpha() > 200 && qAbs(pixel.red() - ink.red())
                    + qAbs(pixel.green() - ink.green()) + qAbs(pixel.blue() - ink.blue()) < 50)
                    inkBounds |= QRect(x, y, 1, 1);
            }
        if (inkBounds.isEmpty()) return QStringLiteral("题头文字没有可验证墨迹：%1").arg(QString::fromLatin1(name));
        const qreal center = (inkBounds.top() + inkBounds.bottom()) / 2.0;
        topCenter = qMin(topCenter, center);
        bottomCenter = qMax(bottomCenter, center);
        centers.append(QStringLiteral("%1=%2").arg(QString::fromLatin1(name)).arg(center / ratio));
    }
    if (centers.size() < 3) return QStringLiteral("题头有效文字段不足");
    qInfo().noquote() << "heading ink centers:" << centers.join(QStringLiteral(", "));
    // 色差阈值会排除细笔画的抗锯齿端点；允许两个物理像素或一个逻辑像素的栅格偏差。
    // 这是 Windows / FreeType、1x–2x 验证矩阵的经验容差，不替代上方严格的轮廓中心断言。
    return bottomCenter - topCenter <= qMax(static_cast<qreal>(2), ratio) ? QString() : centers.join(QStringLiteral(", "));
}

class ReflectionShareCardTests : public QObject
{
    Q_OBJECT
private:
    struct IdentityStage
    {
        IdentityStage(mr::ReflectionShareController &testController, const mr::AppSettings &testSettings,
                      const QVariantMap &sourceRun, const QString &sourceBaseName, const QString &evidencePath,
                      const QTemporaryDir &outputDirectory, const QSignalSpy &savedSignal)
            : controller(testController), settings(testSettings), run(sourceRun), baseName(sourceBaseName),
              evidence(evidencePath), output(outputDirectory), saved(savedSignal)
        {
        }

        mr::ReflectionShareController &controller;
        const mr::AppSettings &settings;
        QQuickWindow *window = nullptr;
        QObject *dialog = nullptr;
        const QVariantMap &run;
        const QString &baseName;
        const QString &evidence;
        const QTemporaryDir &output;
        const QSignalSpy &saved;
        QQuickItem *input = nullptr;
        QQuickItem *option = nullptr;
        QQuickItem *mode = nullptr;
        QQuickItem *individual = nullptr;
        QQuickItem *identity = nullptr;

        void verifyIdentityVisibilityAndWrapping()
        {
            controller.saveTo(individual, output.filePath(QStringLiteral("identity.png")));
            QTRY_COMPARE(saved.count(), 1);
            if (!evidence.isEmpty()) QVERIFY(QImage(output.filePath(QStringLiteral("identity.png"))).save(QDir(evidence).filePath(QStringLiteral("identity-single.png"))));
            const qreal withIdentityHeight = individual->height();
            option->setProperty("checked", false);
            QTRY_VERIFY(!identity->isVisible());
            QCOMPARE(individual->height(), withIdentityHeight);
            controller.saveTo(individual, output.filePath(QStringLiteral("hidden.png")));
            QTRY_COMPARE(saved.count(), 2);
            const QImage hidden(output.filePath(QStringLiteral("hidden.png")));
            QVERIFY(!hidden.isNull());
            option->setProperty("checked", true);
            input->setProperty("text", QString());
            QTRY_VERIFY(!identity->isVisible());
            QCOMPARE(individual->height(), hidden.height() / window->effectiveDevicePixelRatio());
            input->setProperty("text", QStringLiteral("很长的冒险者名字").repeated(4) + QStringLiteral("@白银乡"));
            QTRY_VERIFY(identity->isVisible());
            auto *characterLabel = findVisualItem(identity, QStringLiteral("reflectionShareCharacterName"));
            auto *server = findVisualItem(identity, QStringLiteral("reflectionShareServerName"));
            auto *heading = findVisualItem(individual, QStringLiteral("reflectionShareSingleHeading"));
            QVERIFY(characterLabel && server && heading);
            QTRY_VERIFY(characterLabel->property("truncated").toBool());
            QCOMPARE(server->property("text").toString(), QStringLiteral("@白银乡"));
            QVERIFY(!heading->property("dateLabel").toString().contains(QStringLiteral("2026")));
            QVERIFY(server->mapRectToItem(heading, server->boundingRect()).right() <= heading->width() + 1);
            QCOMPARE(individual->height(), withIdentityHeight);
            controller.saveTo(individual, output.filePath(QStringLiteral("long.png")));
            QTRY_COMPARE(saved.count(), 3);
            if (!evidence.isEmpty()) QVERIFY(QImage(output.filePath(QStringLiteral("long.png"))).save(QDir(evidence).filePath(QStringLiteral("identity-long.png"))));
        }

        void verifyIdentityCombinedAndKeyboard()
        {
            mode->setProperty("currentIndex", 1);
            QQuickItem *combined = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareCombinedCard"));
            QTRY_VERIFY(combined->isVisible());
            {
                // The file is named by the day the image prints, the 显示时区's, not the
                // computer's (audit 2026-11-26, I4-2): one of these two zones 26 h apart is
                // on another date than the computer.
                QByteArray zone("Pacific/Kiritimati");
                if (QDateTime::currentDateTimeUtc().toTimeZone(QTimeZone(zone)).date() == QDate::currentDate())
                    zone = "Etc/GMT+12";
                QVERIFY2(QTimeZone(zone).isValid(), zone.constData());
                const QString previous = mr::DisplayTimeZone::id();
                mr::DisplayTimeZone::set(QString::fromLatin1(zone));
                const QString named = controller.suggestedFileName(combined);
                const QString zoneToday = mr::DisplayTimeZone::today().toString(Qt::ISODate);
                mr::DisplayTimeZone::set(previous);
                QVERIFY(zoneToday != QDate::currentDate().toString(Qt::ISODate));
                QCOMPARE(named, QStringLiteral("导随心得合集_%1_2条.png").arg(zoneToday));
                // The zone switch keeps 合成长图, chosen in the same turn (StyledComboBox::keepRow).
                QTest::qWait(50);
                QCOMPARE(mode->property("currentIndex").toInt(), 1);
            }
            const auto entries = visibleEntries(combined);
            QCOMPARE(entries.size(), 2);
            auto *title = findVisualItem(entries.first(), QStringLiteral("reflectionShareDutyTitle"));
            auto *metadata = findVisualItem(entries.first(), QStringLiteral("reflectionShareResultText"));
            QCOMPARE(title->property("text").toString(), QStringLiteral("休养胜地布雷福洛克斯\n野营地"));
            QVERIFY(title->y() + title->height() <= metadata->y());
            input->setProperty("text", QStringLiteral("测试冒险者@白银乡"));
            controller.saveTo(combined, output.filePath(QStringLiteral("phrases.png")));
            QTRY_COMPARE(saved.count(), 4);
            if (!evidence.isEmpty()) {
                QVERIFY(QImage(output.filePath(QStringLiteral("phrases.png"))).save(QDir(evidence).filePath(QStringLiteral("phrase-collection.png"))));
                QVERIFY(window->grabWindow().save(QDir(evidence).filePath(QStringLiteral("identity-dialog.png"))));
            }
            QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
            QTRY_VERIFY(!dialog->property("visible").toBool());
            QCOMPARE(settings.shareGameIdentity(), QStringLiteral("测试冒险者@白银乡"));
            QVERIFY(openShareRuns(dialog, {run}));
            QTRY_VERIFY(dialog->property("visible").toBool());
            QCOMPARE(input->property("text").toString(), settings.shareGameIdentity());
            QCOMPARE(dialog->property("runData").toMap(), run);
            window->resize(720, 560);
            input->setProperty("text", QStringLiteral("缺少服务器"));
            auto *saveButton = findVisualItem(window->contentItem(), QStringLiteral("saveReflectionImageButton"));
            QTRY_VERIFY(saveButton && !saveButton->isEnabled());
            QTest::qWait(80);
            auto *dialogContent = qvariant_cast<QQuickItem *>(dialog->property("contentItem"));
            QVERIFY(dialogContent);
            QVERIFY(saveButton->mapRectToItem(dialogContent, saveButton->boundingRect()).bottom() <= dialogContent->height());
            // 使用真实按键完成 ID 编辑、焦点切换和关闭。
            input->forceActiveFocus();
            QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
            const QByteArray typed = QByteArrayLiteral("Adventurer@World");
            for (char character : typed) QTest::keyClick(window, character);
            QTest::keyClick(window, Qt::Key_Tab);
            QTRY_VERIFY(saveButton->isEnabled());
            QCOMPARE(settings.shareGameIdentity(), QStringLiteral("Adventurer@World"));
            QTest::keyClick(window, Qt::Key_Tab, Qt::ShiftModifier);
            QTRY_VERIFY(input->hasActiveFocus());
            QTest::keyClick(window, Qt::Key_Escape);
            QTRY_VERIFY(!dialog->property("visible").toBool());
            QVERIFY(openShareRuns(dialog, {run}));
            QTRY_VERIFY(dialog->property("visible").toBool());
        }

        void verifyReadableFileNamesAndCollisionSuffixes()
        {
            // 无真实游玩时间时不得把导出日期伪装成游玩时间；过滤路径字符。
            QObject simple;
            simple.setProperty("runData", QVariantMap{{QStringLiteral("duty_name"), QStringLiteral("副本/名称:*? ")}});
            QCOMPARE(controller.suggestedFileName(&simple), QStringLiteral("导随心得_时间未知_副本_名称___.png"));
            simple.setProperty("runData", QVariantMap{{QStringLiteral("duty_name"), QStringLiteral("副本/名称:*? ")},
                                                      {QStringLiteral("matched_at_utc"), QStringLiteral("invalid-time")}});
            QCOMPARE(controller.suggestedFileName(&simple), QStringLiteral("导随心得_时间未知_副本_名称___.png"));
            // 实际批量写入相同名称，验证递增后缀及保留旧文件字节。
            individual = nullptr;
            const auto cards = completeCards(window->contentItem());
            for (auto *card : cards) if (card->isVisible()) { individual = card; break; }
            QVERIFY(individual);
            const QVariantMap batch{{QStringLiteral("run_id"), QStringLiteral("batch-a")}, {QStringLiteral("item"), QVariant::fromValue<QObject *>(individual)}};
            controller.saveBatchTo({batch}, output.path());
            QTRY_COMPARE(controller.successfulCount(), 1);
            QTRY_VERIFY(!controller.busy());
            QVERIFY(QFileInfo::exists(output.filePath(baseName)));
            QImage sentinel(23, 17, QImage::Format_RGB32);
            sentinel.fill(Qt::magenta);
            sentinel.setText(QStringLiteral("existing"), QStringLiteral("never overwrite this file"));
            QVERIFY(sentinel.save(output.filePath(baseName)));
            QFile existing(output.filePath(baseName));
            QVERIFY(existing.open(QIODevice::ReadOnly));
            const QByteArray originalBytes = existing.readAll();
            existing.close();
            controller.saveBatchTo({batch}, output.path());
            QTRY_COMPARE(controller.successfulCount(), 1);
            QTRY_VERIFY(!controller.busy());
            QVERIFY(QFileInfo::exists(output.filePath(baseName.chopped(4) + QStringLiteral(" (2).png"))));
            QVERIFY(!QImage(output.filePath(baseName.chopped(4) + QStringLiteral(" (2).png"))).isNull());
            controller.saveBatchTo({batch}, output.path());
            QTRY_COMPARE(controller.successfulCount(), 1);
            QTRY_VERIFY(!controller.busy());
            QVERIFY(QFileInfo::exists(output.filePath(baseName.chopped(4) + QStringLiteral(" (3).png"))));
            QVERIFY(existing.open(QIODevice::ReadOnly));
            QCOMPARE(existing.readAll(), originalBytes);
        }
    };

    static bool openShareRuns(QObject *dialog, const QVariantList &runs)
    {
        return QMetaObject::invokeMethod(dialog, "openForRuns", Q_ARG(QVariant, QVariant(runs)));
    }

    static void verifyReferenceCollection(const QVariantMap &run, mr::ReflectionShareController &controller,
                                          QQuickItem *card, QQuickWindow *window, const QTemporaryDir &output,
                                          const QSignalSpy &saved, const QString &evidence)
    {
        const auto save = [&](const QString &name) {
            controller.saveTo(card, output.filePath(name));
        };
        const auto keep = [&](const QString &name) {
            const QImage png(output.filePath(name));
            return !png.isNull() && (evidence.isEmpty() || png.save(QDir(evidence).filePath(name)));
        };
        const QVariantList runs = exampleCollection(run, QStringLiteral("06:40:00"));
        card->setProperty("runsData", runs);
        QTRY_COMPARE(visibleEntries(card).size(), 3);
        const auto collectionEntries = visibleEntries(card);
        for (auto *entry : collectionEntries) {
            QVERIFY(findVisualItem(entry, QStringLiteral("reflectionShareResultText")));
            QVERIFY(findVisualItem(entry, QStringLiteral("reflectionShareMoodTag")));
        }
        const auto referenceHeightForFont = [&] {
            qreal height = 1054.0;
            for (auto *entry : collectionEntries) {
                auto *metadata = findVisualItem(entry, QStringLiteral("reflectionShareResultText"));
                auto *mood = findVisualItem(entry, QStringLiteral("reflectionShareMoodTag"));
                const qreal bottom = qMax(metadata->y() + metadata->height(),
                                           mood->isVisible() ? mood->y() + mood->height() : 0.0);
                height += qMax(0.0, bottom - 77.0);
            }
            return height;
        };
        QTRY_COMPARE(card->height(), referenceHeightForFont());
        save(QStringLiteral("reference-collection.png"));
        QTRY_COMPARE(saved.count(), 4);
        QVERIFY(keep(QStringLiteral("reference-collection.png")));
        const QString collectionAlignment = headingInkAlignmentError(QImage(output.filePath(QStringLiteral("reference-collection.png"))),
                                                                     card, window->effectiveDevicePixelRatio());
        QVERIFY2(collectionAlignment.isEmpty(), qPrintable(collectionAlignment));
        QCOMPARE(card->property("runsData").toList(), runs);
    }

private Q_SLOTS:
    void initTestCase() {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
    }
    void referencePicturesAndEmptyMood() {
        ShareCardScene scene;
        auto &controller = scene.controller;
        QVERIFY2(scene.create(R"(import QtQuick
import MentorRecorder
Window { visible: true; width: 1180; height: 900
    ReflectionShareCard { width: 1140; gameIdentity: "赤色熊喵@龙巢神殿" }
})"), qPrintable(scene.errors));
        auto *window = scene.window();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *card = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareCard"));
        QVariantMap run{{QStringLiteral("duty_name"), QStringLiteral("末日暗影亚马乌罗提")},
            {QStringLiteral("matched_at_utc"), QStringLiteral("2026-10-13T12:33:00Z")},
            {QStringLiteral("job_id"), 40}, {QStringLiteral("job_name"), QStringLiteral("贤者")},
            {QStringLiteral("result"), QStringLiteral("COMPLETED")},
            {QStringLiteral("reflection"), QVariantMap{{QStringLiteral("text"), QStringLiteral("DPS伤害太低差点团灭")}, {QStringLiteral("mood"), QStringLiteral("good")}}}};
        card->setProperty("runData", run);
        QTRY_COMPARE(card->height(), 506.0);
        auto *date = findVisualItem(card, QStringLiteral("reflectionShareExportDate"));
        auto *brand = findVisualItem(card, QStringLiteral("reflectionShareBrand"));
        auto *footer = findVisualItem(card, QStringLiteral("reflectionShareFooterLine"));
        QVERIFY(date && brand && footer);
        QCOMPARE(date->mapToItem(card, QPointF(0, date->baselineOffset())).y(),
                 brand->mapToItem(card, QPointF(0, brand->baselineOffset())).y());
        QVERIFY(footer->width() <= 520);
        QTemporaryDir output;
        QSignalSpy saved(&controller, &mr::ReflectionShareController::saved);
        const QString evidence = qEnvironmentVariable("MR_REFLECTION_SHARE_SCREENSHOT_DIR");
        const auto save = [&](const QString &name) {
            controller.saveTo(card, output.filePath(name));
        };
        const auto keep = [&](const QString &name) {
            const QImage png(output.filePath(name));
            return !png.isNull() && (evidence.isEmpty() || png.save(QDir(evidence).filePath(name)));
        };
        save(QStringLiteral("reference-single.png"));
        QTRY_COMPARE(saved.count(), 1);
        QVERIFY(keep(QStringLiteral("reference-single.png")));
        const QString singleAlignment = headingInkAlignmentError(QImage(output.filePath(QStringLiteral("reference-single.png"))),
                                                                 card, window->effectiveDevicePixelRatio());
        QVERIFY2(singleAlignment.isEmpty(), qPrintable(singleAlignment));
        auto *body = findVisualItem(card, QStringLiteral("reflectionShareFullText"));
        auto *stamp = findVisualItem(card, QStringLiteral("reflectionShareResultStamp"));
        QVariantMap edge = run;
        edge.insert(QStringLiteral("duty_name"), QStringLiteral("超长副本名需要按词组换行并完整保留").repeated(5));
        const QString longBody = QStringLiteral("标点与（括号）以及 English words 12345 保持可读，正文逐行增长，不会压住卷尾印章。\n").repeated(8) + QStringLiteral("最后一行完整保留。");
        edge.insert(QStringLiteral("reflection"), QVariantMap{{QStringLiteral("text"), longBody}});
        card->setProperty("runData", edge);
        auto *title = findVisualItem(card, QStringLiteral("reflectionShareDutyTitle"));
        QTRY_VERIFY(title->property("lineCount").toInt() > 2);
        QVERIFY(!title->property("truncated").toBool());
        QVERIFY(!findVisualItem(card, QStringLiteral("reflectionShareMoodTag"))->isVisible());
        QCOMPARE(body->property("text").toString(), longBody);
        QVERIFY(stamp->y() >= body->y() + body->height() - 12);
        save(QStringLiteral("reference-single-edge.png"));
        QTRY_COMPARE(saved.count(), 2);
        QVERIFY(keep(QStringLiteral("reference-single-edge.png")));
        QVERIFY(finalTextHasInk(QImage(output.filePath(QStringLiteral("reference-single-edge.png"))), body, card, window->effectiveDevicePixelRatio()));
        QCOMPARE(card->property("runData").toMap(), edge);
        QList<int> fontStages;
        // 与实际绘制使用相同的 QML 字体回退；C++ 默认字体替代可能选到另一张字形表。
        QQmlComponent metricComponent(&scene.engine);
        metricComponent.setData("import QtQuick\nTextMetrics {}", QUrl());
        std::unique_ptr<QObject> measuredText(metricComponent.create());
        QVERIFY2(measuredText, qPrintable(metricComponent.errorString()));
        for (int length = 1; length <= 48; ++length) {
            QVariantMap titled = run;
            const QString name = QStringLiteral("副").repeated(length);
            titled.insert(QStringLiteral("duty_name"), name);
            card->setProperty("runData", titled);
            int expectedSize = 32;
            for (const int candidate : {48, 42, 36, 32}) {
                QFont font = title->property("font").value<QFont>();
                font.setPixelSize(candidate);
                measuredText->setProperty("font", QVariant::fromValue(font));
                measuredText->setProperty("text", name);
                if (measuredText->property("advanceWidth").toReal() <= title->width()) {
                    expectedSize = candidate;
                    break;
                }
            }
            QTRY_COMPARE(title->property("font").value<QFont>().pixelSize(), expectedSize);
            if (fontStages.isEmpty() || fontStages.last() != expectedSize) fontStages.append(expectedSize);
        }
        QCOMPARE(fontStages, QList<int>({48, 42, 36, 32}));
        QVariantMap imported = run;
        imported.remove(QStringLiteral("matched_at_utc"));
        imported.insert(QStringLiteral("import_metadata"), QVariantMap{{QStringLiteral("source_recorded_at"), QStringLiteral("2026-10-13 20:33:00")}});
        card->setProperty("runData", imported);
        auto *heading = findVisualItem(card, QStringLiteral("reflectionShareSingleHeading"));
        auto *server = findVisualItem(heading, QStringLiteral("reflectionShareServerName"));
        auto *sourceTime = findVisualItem(heading, QStringLiteral("reflectionShareTimeText"));
        auto *job = findVisualItem(card, QStringLiteral("reflectionShareJobIcon"));
        QVERIFY(server && sourceTime && job);
        QTRY_VERIFY(server->width() >= server->implicitWidth() - 1);
        QVERIFY(sourceTime->property("text").toString().contains(QStringLiteral("游玩时间未知")));
        QTRY_VERIFY(sourceTime->mapRectToItem(card, sourceTime->boundingRect()).bottom()
                    <= job->mapRectToItem(card, job->boundingRect()).top());
        save(QStringLiteral("reference-source-time.png"));
        QTRY_COMPARE(saved.count(), 3);
        QVERIFY(keep(QStringLiteral("reference-source-time.png")));
        const QString hugeServer = QStringLiteral("极长服务器名字").repeated(12);
        card->setProperty("gameIdentity", QStringLiteral("冒险者@") + hugeServer);
        QTRY_VERIFY(server->width() >= 100);
        QCOMPARE(server->property("text").toString(), QStringLiteral("@") + hugeServer);
        QTRY_VERIFY(sourceTime->mapRectToItem(card, sourceTime->boundingRect()).bottom()
                    <= job->mapRectToItem(card, job->boundingRect()).top());
        QVERIFY(server->mapRectToItem(heading, server->boundingRect()).right() <= heading->width() + 1);
        card->setProperty("gameIdentity", QStringLiteral("赤色熊喵@龙巢神殿"));
        verifyReferenceCollection(run, controller, card, window, output, saved, evidence);
        if (QTest::currentTestFailed()) return;

        QVERIFY2(scene.warnings.isEmpty(), scene.warnings.isEmpty() ? "" : qPrintable(scene.warnings.first().toString()));
    }
    void identityWrappingAndReadableNames() {
        mr::AppSettings settings;
        const QString oldIdentity = settings.shareGameIdentity();
        const auto restore = qScopeGuard([&] { settings.setShareGameIdentity(oldIdentity); });
        settings.setShareGameIdentity(QStringLiteral("测试冒险者@白银乡"));
        {
            mr::AppSettings reopened;
            QCOMPARE(reopened.shareGameIdentity(), QStringLiteral("测试冒险者@白银乡"));
        }
        ShareCardScene scene;
        auto &controller = scene.controller;
        scene.context()->setContextProperty(QStringLiteral("Settings"), &settings);
        scene.context()->setContextProperty(QStringLiteral("ReflectionShare"), &controller);
        scene.context()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow { visible: true; width: 1100; height: 900
    ReflectionShareDialog { objectName: "dialog"; anchors.centerIn: Overlay.overlay }
})"), qPrintable(scene.errors));
        auto *window = scene.window();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *dialog = scene.root->findChild<QObject *>(QStringLiteral("dialog"));
        const QVariantMap run{{QStringLiteral("run_id"), QStringLiteral("readable-a")},
            {QStringLiteral("duty_name"), QStringLiteral("休养胜地布雷福洛克斯野营地")},
            {QStringLiteral("matched_at_utc"), QStringLiteral("2026-10-16T06:28:00Z")},
            {QStringLiteral("job_id"), 21}, {QStringLiteral("job_name"), QStringLiteral("战士")},
            {QStringLiteral("result"), QStringLiteral("COMPLETED")},
            {QStringLiteral("reflection"), QVariantMap{{QStringLiteral("text"), QStringLiteral("是芽芽！还有初见！同事的铭牌也是非常可爱的！")},
                                                       {QStringLiteral("mood"), QStringLiteral("good")}}}};
        QVariantMap other = run;
        other.insert(QStringLiteral("run_id"), QStringLiteral("readable-b"));
        QVERIFY(openShareRuns(dialog, {run, other}));
        QTRY_VERIFY(dialog->property("visible").toBool());
        auto *input = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareIdentityInput"));
        auto *option = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareIdentityOption"));
        auto *mode = findVisualItem(window->contentItem(), QStringLiteral("reflectionImageOutputMode"));
        QVERIFY(input && option && mode);
        QCOMPARE(input->property("text").toString(), settings.shareGameIdentity());
        QCOMPARE(option->property("checked").toBool(), true);
        QTRY_VERIFY(mode->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(option->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(option->property("checked").toBool(), false);
        QTest::keyClick(window, Qt::Key_Space);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(input->hasActiveFocus());
        const auto cards = completeCards(window->contentItem());
        QQuickItem *individual = nullptr;
        for (auto *card : cards) if (card->isVisible()) { individual = card; break; }
        QVERIFY(individual);
        const QString expectedTime = QDateTime::fromString(QStringLiteral("2026-10-16T06:28:00Z"), Qt::ISODate)
            .toLocalTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm-ss"));
        const QString baseName = QStringLiteral("导随心得_%1_休养胜地布雷福洛克斯野营地.png").arg(expectedTime);
        QCOMPARE(controller.suggestedFileName(individual), baseName);
        auto *identity = findVisualItem(individual, QStringLiteral("reflectionShareGameIdentity"));
        QVERIFY(identity && identity->isVisible());
        const QString evidence = qEnvironmentVariable("MR_REFLECTION_SHARE_SCREENSHOT_DIR");
        QTemporaryDir output;
        QSignalSpy saved(&controller, &mr::ReflectionShareController::saved);
        IdentityStage stage{controller, settings, run, baseName, evidence, output, saved};
        stage.window = window;
        stage.dialog = dialog;
        stage.input = input;
        stage.option = option;
        stage.mode = mode;
        stage.individual = individual;
        stage.identity = identity;
        stage.verifyIdentityVisibilityAndWrapping();
        if (QTest::currentTestFailed()) return;

        stage.verifyIdentityCombinedAndKeyboard();
        if (QTest::currentTestFailed()) return;

        stage.verifyReadableFileNamesAndCollisionSuffixes();
        if (QTest::currentTestFailed()) return;

        QVERIFY2(scene.warnings.isEmpty(), scene.warnings.isEmpty() ? "" : qPrintable(scene.warnings.first().toString()));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ReflectionShareCard) {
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
    ReflectionShareCardTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "ReflectionShareCardTests.moc"
