// The 导随心得 share dialog and its PNG output: sizes, batch and combined export, scroll materials and
// examples. The fonts and the card pictures are in ReflectionShareTests.cpp and ReflectionShareCardTests.cpp.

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
bool paperJoinsAreContinuous(const QImage &png, QQuickItem *card, qreal ratio)
{
    // 长图宽度未必是模板的整数比例；顶片、底片交界都不得出现整行黑色或透明空隙。
    for (const auto &name : {QStringLiteral("reflectionShareHeader"), QStringLiteral("reflectionShareFooter")}) {
        auto *cap = findVisualItem(card, name);
        if (!cap)
            return false;
        const QRectF bounds = cap->mapRectToItem(card, cap->boundingRect());
        const qreal join = (name.endsWith(QStringLiteral("Header")) ? bounds.bottom() : bounds.top()) * ratio;
        for (int y = qFloor(join) - 2; y <= qCeil(join) + 2; ++y) {
            bool paperPixel = false;
            for (int x = png.width() / 3; x < png.width() * 2 / 3; ++x) {
                const QColor pixel = png.pixelColor(x, y);
                if (pixel.alpha() == 255 && pixel.red() > 140 && pixel.green() > 120 && pixel.blue() > 100) {
                    paperPixel = true;
                    break;
                }
            }
            if (!paperPixel) {
                qWarning() << "paper join" << name << "row" << y << "pixel" << png.pixelColor(png.width() / 2, y);
                return false;
            }
        }
    }
    return true;
}

/// The share dialog in a 720x560 window, which the tests then resize.
constexpr auto kResizableDialogQml = R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    visible: true; width: 720; height: 560
    ReflectionShareDialog { objectName: "dialog"; anchors.centerIn: Overlay.overlay }
})";
class ReflectionShareDialogTests : public QObject
{
    Q_OBJECT
private:
    static void verifyActualDialogClosing(QQuickWindow *window, QObject *dialog, QQuickItem *closeButton,
                                          QQuickItem *attribution, const QVariantMap &run)
    {
        // 从当前保存按钮经真实 Tab 遍历到右上角关闭，再用 Enter 激活。
        QTest::keyClick(window, Qt::Key_Tab);
        for (int step = 0; step < 20 && !closeButton->hasActiveFocus(); ++step)
            QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(closeButton->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(dialog, "openForRun", Q_ARG(QVariant, QVariant(run))));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QTRY_VERIFY(attribution->property("checked").toBool());
        QTRY_VERIFY(findVisualItem(window->contentItem(), QStringLiteral("reflectionShareCard"))->property("showAttribution").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(dialog, "openForRun", Q_ARG(QVariant, QVariant(run))));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          closeButton->mapToScene(closeButton->boundingRect().center()).toPoint());
        QTRY_VERIFY(!dialog->property("visible").toBool());
    }

    static void verifyBatchPreviewScrolling(QQuickWindow *window, QQuickItem *preview, QQuickItem *individuals,
                                            QQuickItem *save, QQuickItem *mode, QObject *flickable,
                                            const QList<QQuickItem *> &cards)
    {
        QTRY_COMPARE(flickable->property("contentHeight").toReal(), individuals->height());
        QVERIFY(flickable->property("contentHeight").toReal() > preview->height());
        const QPointF savePosition = save->mapToScene(QPointF());
        const QPointF modePosition = mode->mapToScene(QPointF());
        const QPointF wheelPosition = preview->mapToScene(QPointF(preview->width() / 2, preview->height() / 2));
        QWheelEvent wheel(wheelPosition, window->mapToGlobal(wheelPosition.toPoint()), QPoint(), QPoint(0, -120),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(window, &wheel);
        QTRY_VERIFY(flickable->property("contentY").toReal() > 0);
        // 到达末尾后仍能看到最后一张卡片，顶部输出方式和底部保存按钮保持固定。
        flickable->setProperty("contentY", individuals->height() - preview->height());
        const QPointF lastBottom = cards.last()->mapToItem(preview, QPointF(0, cards.last()->height()));
        QVERIFY(qAbs(lastBottom.y() - preview->height()) < 2);
        QCOMPARE(save->mapToScene(QPointF()), savePosition);
        QCOMPARE(mode->mapToScene(QPointF()), modePosition);
        flickable->setProperty("contentY", 0);
    }

    static void verifyIndividualPngs(const mr::ReflectionShareController &controller,
                                     const QList<QQuickItem *> &cards, QQuickItem *firstBody, QQuickItem *secondBody,
                                     qreal ratio, const QString &evidence, const QString &themeName)
    {
        QStringList paths;
        for (int index = 0; index < cards.size(); ++index) {
            const QString path = controller.batchResults().at(index).toMap().value(QStringLiteral("path")).toString();
            paths.append(path);
            const QImage png(path);
            QVERIFY(!png.isNull());
            if (!evidence.isEmpty())
                QVERIFY(png.save(QDir(evidence).filePath(QStringLiteral("individual-%1-%2.png").arg(index + 1).arg(themeName))));
            QVERIFY2(paperJoinsAreContinuous(png, cards.at(index), ratio), "长图顶底拼接处出现整行黑线或透明空隙");
            QCOMPARE(png.pixelColor(0, 0).alpha(), 255);
            QCOMPARE(png.pixelColor(png.width() - 1, png.height() - 1).alpha(), 255);
            QCOMPARE(png.size(), QSize(qCeil(cards.at(index)->width()), qCeil(cards.at(index)->height())) * ratio);
            QVERIFY(finalTextHasInk(png, index == 0 ? firstBody : secondBody, cards.at(index), ratio));

        }
        QVERIFY(paths[0] != paths[1]);
        QCOMPARE(QFileInfo(paths[0]).fileName(), QStringLiteral("导随心得_时间未知_副本 first.png"));
    }

private Q_SLOTS:
    void initTestCase() {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
    }
    void actualShareDialogAtSmallAndLargeSizes_data() {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<bool>("dark");
        QTest::newRow("small-light") << QSize(720, 560) << false;
        QTest::newRow("large-dark") << QSize(1100, 900) << true;
    }
    void actualShareDialogAtSmallAndLargeSizes() {
        QFETCH(QSize, size);
        QFETCH(bool, dark);
        ShareCardScene scene;
        auto &controller = scene.controller;
        scene.theme.dark = dark;
        scene.context()->setContextProperty(QStringLiteral("ReflectionShare"), &controller);
        scene.context()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QVERIFY2(scene.create(kResizableDialogQml), qPrintable(scene.errors));
        auto *window = scene.window();
        window->resize(size);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        const QString fullText = QStringLiteral("中文心得完整段落：长内容必须全部保留。\n").repeated(75).trimmed();
        QVariantMap run{{QStringLiteral("run_id"), QStringLiteral("internal-marker-not-for-share")},
            {QStringLiteral("duty_name"), QStringLiteral("很长的中文副本名称用于测试完整换行")},
            {QStringLiteral("job_name"), QStringLiteral("白魔法师")},
            {QStringLiteral("job_id"), 24}, {QStringLiteral("result"), QStringLiteral("UNKNOWN")},
            {QStringLiteral("reflection"), QVariantMap{{QStringLiteral("text"), fullText}, {QStringLiteral("mood"), QStringLiteral("unknown")}}},
            {QStringLiteral("import_metadata"), QVariantMap{{QStringLiteral("source_recorded_at"), QStringLiteral("2026-10-08 18:44:29")}, {QStringLiteral("incomplete"), true}}}};
        QObject *dialog = scene.root->findChild<QObject *>(QStringLiteral("dialog"));
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "openForRun", Q_ARG(QVariant, QVariant(run))));
        QTRY_VERIFY(dialog->property("visible").toBool());
        auto *closeButton = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareCloseButton"));
        auto *dialogContent = dialog->property("contentItem").value<QQuickItem *>();
        QVERIFY(closeButton && dialogContent);
        QTRY_VERIFY(qAbs(closeButton->mapRectToItem(dialogContent, closeButton->boundingRect()).top()) < 1);
        QTRY_VERIFY(qAbs(closeButton->mapRectToItem(dialogContent, closeButton->boundingRect()).right()
                        - dialogContent->width()) < 1);
        QCOMPARE(closeButton->property("iconName").toString(), QStringLiteral("x"));
        auto *card = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareCard"));
        auto *body = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareFullText"));
        QVERIFY(card && body);
        QTRY_VERIFY(card->height() > size.height());
        QCOMPARE(body->property("text").toString(), fullText);
        QVERIFY(body->mapRectToItem(card, body->boundingRect()).bottom() <= card->height());
        QString rendered;
        const auto collectText = [&rendered](auto &&self, QQuickItem *item) -> void {
            rendered += item->property("text").toString() + QLatin1Char('\n');
            const auto children = item->childItems();
            for (auto *child : children) self(self, child);
        };
        collectText(collectText, card);
        QVERIFY(rendered.contains(QStringLiteral("未记录心情")));
        QVERIFY(rendered.contains(QStringLiteral("原站记录时间：2026-10-08 18:44:29")));
        QVERIFY(!rendered.contains(QStringLiteral("internal-marker")));
        auto *attribution = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareAttributionOption"));
        QVERIFY(attribution);
        QVERIFY(attribution->property("checked").toBool());
        QVERIFY(card->property("showAttribution").toBool());
        attribution->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(!attribution->property("checked").toBool());
        QTRY_VERIFY(!card->property("showAttribution").toBool());
        QTemporaryDir target;
        const QString path = target.filePath(QStringLiteral("actual-dialog.png"));
        QSignalSpy saved(&controller, &mr::ReflectionShareController::saved);
        controller.saveTo(card, path);
        QTRY_COMPARE(saved.count(), 1);
        const QImage png(path);
        const qreal ratio = window->effectiveDevicePixelRatio();
        QCOMPARE(png.size(), QSize(qCeil(card->width()), qCeil(card->height())) * ratio);
        // ScrollView 的视口优化也不能省略图片底部的文字节点。
        QVERIFY2(finalTextHasInk(png, body, card, ratio), "PNG 最后一段文字缺失或不可读");
        QCOMPARE(dialog->property("runData").toMap(), run);
        verifyActualDialogClosing(window, dialog, closeButton, attribution, run);
    }
    void selectedBatchIndividualAndCombinedCompletePng_data() {
        actualShareDialogAtSmallAndLargeSizes_data();
    }
    void selectedBatchIndividualAndCombinedCompletePng() {
        QFETCH(QSize, size);
        QFETCH(bool, dark);
        ShareCardScene scene;
        auto &controller = scene.controller;
        scene.theme.dark = dark;
        scene.context()->setContextProperty(QStringLiteral("ReflectionShare"), &controller);
        scene.context()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QVERIFY2(scene.create(kResizableDialogQml), qPrintable(scene.errors));
        auto *window = scene.window();
        window->resize(size);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *dialog = scene.root->findChild<QObject *>(QStringLiteral("dialog"));
        QVERIFY(dialog);
        const QString firstText = QStringLiteral("第一条完整中文心得 <b>不是 HTML</b>\n").repeated(40).trimmed();
        const QString secondText = QStringLiteral("第二条长文必须保留最后一行。\n").repeated(55).trimmed();
        const auto run = [](const QString &id, const QString &text) {
            return QVariantMap{{QStringLiteral("run_id"), id},
                {QStringLiteral("duty_name"), QStringLiteral("副本 %1").arg(id)},
                {QStringLiteral("job_name"), QStringLiteral("白魔法师")}, {QStringLiteral("job_id"), 24},
                {QStringLiteral("result"), QStringLiteral("COMPLETED")},
                {QStringLiteral("reflection"), QVariantMap{{QStringLiteral("text"), text}}},
                {QStringLiteral("import_metadata"), QVariantMap{{QStringLiteral("source_recorded_at"), QStringLiteral("2024-09-24 08:00:00")}}}};
        };
        const QVariantList runs{run(QStringLiteral("first"), firstText), run(QStringLiteral("second"), secondText)};
        QVERIFY(QMetaObject::invokeMethod(dialog, "openForRuns", Q_ARG(QVariant, QVariant(runs))));
        QTRY_VERIFY(dialog->property("visible").toBool());
        auto *combined = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareCombinedCard"));
        QVERIFY(combined);
        auto *individuals = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareIndividualCards"));
        QVERIFY(individuals);
        QTRY_COMPARE(completeCards(individuals).size(), 2);
        const auto cards = completeCards(individuals);
        auto *firstBody = findVisualItem(cards.at(0), QStringLiteral("reflectionShareFullText"));
        auto *secondBody = findVisualItem(cards.at(1), QStringLiteral("reflectionShareFullText"));
        QVERIFY(firstBody && secondBody);
        QTRY_VERIFY(individuals->height() > size.height());
        auto *preview = findVisualItem(window->contentItem(), QStringLiteral("reflectionSharePreview"));
        auto *save = findVisualItem(window->contentItem(), QStringLiteral("saveReflectionImageButton"));
        auto *mode = findVisualItem(window->contentItem(), QStringLiteral("reflectionImageOutputMode"));
        QVERIFY(preview && save && mode);
        auto *flickable = qvariant_cast<QObject *>(preview->property("contentItem"));
        QVERIFY(flickable);
        verifyBatchPreviewScrolling(window, preview, individuals, save, mode, flickable, cards);
        if (QTest::currentTestFailed()) return;

        QCOMPARE(firstBody->property("text").toString(), firstText);
        QCOMPARE(secondBody->property("text").toString(), secondText);
        QVERIFY(cards.at(1)->y() >= cards.at(0)->height());
        const QString evidence = qEnvironmentVariable("MR_REFLECTION_SHARE_SCREENSHOT_DIR");
        const QString themeName = dark ? QStringLiteral("dark-large") : QStringLiteral("light-small");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            QTest::qWait(180);
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(QStringLiteral("batch-preview-%1.png").arg(themeName))));
        }
        const qreal ratio = window->effectiveDevicePixelRatio();
        QTemporaryDir target;
        QSignalSpy saved(&controller, &mr::ReflectionShareController::saved);
        QVariantList entries;
        for (int index = 0; index < cards.size(); ++index)
            entries.append(QVariantMap{{QStringLiteral("run_id"), runs[index].toMap().value(QStringLiteral("run_id"))},
                {QStringLiteral("label"), QStringLiteral("同名/副本")},
                {QStringLiteral("item"), QVariant::fromValue<QObject *>(cards.at(index))}});
        auto *attribution = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareAttributionOption"));
        QVERIFY(attribution);
        attribution->setProperty("checked", false);
        for (auto *card : cards)
            QTRY_VERIFY(!card->property("showAttribution").toBool());
        controller.saveBatchTo(entries, target.path());
        QVERIFY(!attribution->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(!controller.busy(), 20000);
        QVERIFY(attribution->isEnabled());
        QCOMPARE(saved.count(), 2);
        QCOMPARE(controller.successfulCount(), 2);
        QCOMPARE(controller.failedCount(), 0);
        QCOMPARE(controller.batchResults().size(), 2);
        verifyIndividualPngs(controller, cards, firstBody, secondBody, ratio, evidence, themeName);
        if (QTest::currentTestFailed()) return;

        auto *dialogContent = qvariant_cast<QQuickItem *>(dialog->property("contentItem"));
        QVERIFY(dialogContent);
        QTest::qWait(80);
        QVERIFY(save->mapRectToItem(dialogContent, save->boundingRect()).bottom() <= dialogContent->height());
        if (!evidence.isEmpty()) {
            QTest::qWait(80);
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(QStringLiteral("batch-results-%1.png").arg(themeName))));
        }
        const QString combinedPath = target.filePath(QStringLiteral("combined.png"));
        mode->setProperty("currentIndex", 1);
        QTRY_VERIFY(combined->isVisible());
        QTRY_COMPARE(flickable->property("contentHeight").toReal(), combined->height());
        const auto timelineEntries = visibleEntries(combined);
        QCOMPARE(timelineEntries.size(), 2);
        auto *timelineFirstBody = findVisualItem(timelineEntries[0], QStringLiteral("reflectionShareFullText"));
        auto *timelineSecondBody = findVisualItem(timelineEntries[1], QStringLiteral("reflectionShareFullText"));
        QVERIFY(timelineFirstBody && timelineSecondBody);
        QCOMPARE(timelineFirstBody->property("text").toString(), firstText);
        QCOMPARE(timelineSecondBody->property("text").toString(), secondText);
        controller.saveTo(combined, combinedPath);
        QTRY_VERIFY_WITH_TIMEOUT(!controller.busy(), 20000);
        QCOMPARE(saved.count(), 3);
        const QImage png(combinedPath);
        QCOMPARE(png.size(), QSize(qCeil(combined->width()), qCeil(combined->height())) * ratio);
        QVERIFY(finalTextHasInk(png, timelineFirstBody, combined, ratio));
        QVERIFY(finalTextHasInk(png, timelineSecondBody, combined, ratio));
        // 长卷条目间是一张连续的纸，而非独立卡片之间的透明间隔。
        const QPointF gap = timelineEntries[1]->mapToItem(combined, QPointF(570, -38));
        QCOMPARE(png.pixelColor(qRound(gap.x() * ratio), qRound(gap.y() * ratio)).alpha(), 255);
        if (!evidence.isEmpty())
            QVERIFY(png.save(QDir(evidence).filePath(QStringLiteral("combined-%1.png").arg(themeName))));
        // 逐条卡片只在逐条输出时存在；此时预览的是长卷。
        QCOMPARE(timelineFirstBody->property("text").toString(), firstText);
        QCOMPARE(timelineSecondBody->property("text").toString(), secondText);
        // 真正的 Qt 键盘操作：批量窗口打开先聚焦输出方式，Tab 可到关闭，Escape 关闭。
        auto *output = findVisualItem(window->contentItem(), QStringLiteral("reflectionImageOutputMode"));
        QVERIFY(output);
        output->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Tab);
        QVERIFY(window->activeFocusItem());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
    }
    void scrollMaterialsAndResultBoundaries_data() {
        QTest::addColumn<QString>("result");
        QTest::addColumn<bool>("stamped");
        for (const auto &code : {"COMPLETED", "LEFT_OR_ABANDONED", "CANCELLED_BEFORE_ENTRY",
                                "DISCONNECTED", "INTERRUPTED", "UNKNOWN", "FAILED", ""})
            QTest::newRow(*code ? code : "missing") << QString::fromLatin1(code)
                                                   << (QString::fromLatin1(code) == QStringLiteral("COMPLETED"));
    }
    void scrollMaterialsAndResultBoundaries() {
        QFETCH(QString, result);
        QFETCH(bool, stamped);
        const QString asset = QStringLiteral(":/resources/reflection-share/duty-notes-scroll-v1.4.1/");
        for (const auto &name : {"paper_tile.png", "frame_9slice.png", "header_art.png", "header_rule.png",
                                "end_ornament.png", "side_gem.png", "stamp_complete_1.png",
                                "stamp_complete_2.png", "stamp_complete_3.png", "icon_tile.png", "rail_node.png"})
            QVERIFY2(!QImage(asset + QString::fromLatin1(name)).isNull(), name);
        ShareCardScene scene;
        auto &controller = scene.controller;
        scene.context()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        const QVariantMap run{{QStringLiteral("run_id"), QStringLiteral("private-id-not-for-png")},
            {QStringLiteral("duty_name"), QStringLiteral("黑风海底阿尼德罗追忆馆")},
            {QStringLiteral("job_name"), QStringLiteral("白魔法师")}, {QStringLiteral("job_id"), 24},
            {QStringLiteral("result"), result},
            {QStringLiteral("reflection"), QVariantMap{{QStringLiteral("text"), QStringLiteral("心得正文 <b>保留纯文本</b>\n最后一行必须完整可见。")},
                                                       {QStringLiteral("mood"), QStringLiteral("unknown")}}},
            {QStringLiteral("import_metadata"), QVariantMap{{QStringLiteral("source_recorded_at"), QStringLiteral("2026-10-08 18:44:29")}}}};
        scene.context()->setContextProperty(QStringLiteral("ShareRun"), run);
        // The card prints the day in the 显示时区 (audit 2026-11-26, I4-2).
        const auto displayToday = [] { return QDateTime::currentDateTimeUtc().toTimeZone(mr::DisplayTimeZone::current()).date(); };
        const QDate createdOn = displayToday();
        QVERIFY2(scene.create(R"(import QtQuick
import MentorRecorder
Window {
    visible: true; width: 820; height: 650
    ReflectionShareCard { width: 768; runData: ShareRun }
})"), qPrintable(scene.errors));
        auto *window = scene.window();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *card = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareCard"));
        auto *stamp = findVisualItem(card, QStringLiteral("reflectionShareResultStamp"));
        auto *brand = findVisualItem(card, QStringLiteral("reflectionShareBrand"));
        auto *body = findVisualItem(card, QStringLiteral("reflectionShareFullText"));
        auto *job = findVisualItem(card, QStringLiteral("reflectionShareJobIcon"));
        QVERIFY(card && stamp && brand && body && job);
        QCOMPARE(stamp->isVisible(), stamped);
        QCOMPARE(stamp->opacity(), 1.0);
        QCOMPARE(stamp->rotation(), 0.0);
        QCOMPARE(job->property("jobId").toInt(), 24);
        auto *gameJob = findVisualItem(job, QStringLiteral("reflectionShareGameJobImage"));
        QVERIFY(gameJob);
        QCOMPARE(gameJob->property("source").toUrl().toString(), scene.jobs.framedIcon(24));
        QCOMPARE(findVisualItem(card, QStringLiteral("reflectionShareEyebrow"))->property("text").toString(), QStringLiteral("导随记录"));
        auto *date = findVisualItem(card, QStringLiteral("reflectionShareExportDate"));
        QVERIFY(date);
        // The day it was read: the day just before the card was made or saved, or the day just after -
        // the same day unless the test crossed midnight; never a day earlier (review R5 L8, CR DB11).
        const auto exportedOn = [date, displayToday](QDate before) {
            const QString text = date->property("text").toString();
            const auto stamp = [](QDate day) { return QStringLiteral("导出于 ") + day.toString(QStringLiteral("yyyy.MM.dd")); };
            return text == stamp(before) || text == stamp(displayToday());
        };
        QVERIFY2(exportedOn(createdOn), qPrintable(date->property("text").toString()));
        QCOMPARE(findVisualItem(card, QStringLiteral("reflectionShareResultText"))->property("text").toString(),
                 QStringLiteral("白魔法师 · ") + scene.formatters.resultLabel(result));
        QVERIFY(findVisualItem(card, QStringLiteral("reflectionShareTimeText"))->property("text").toString()
                    .contains(QStringLiteral("游玩时间未知")));
        QTemporaryDir output;
        QSignalSpy saved(&controller, &mr::ReflectionShareController::saved);
        const QString withBrand = output.filePath(QStringLiteral("brand.png"));
        // 模拟用户在跨午夜前打开了预览；实际抓图不能沿用过期日期。
        card->setProperty("exportDate", QStringLiteral("2001.01.01"));
        const QDate savedOn = displayToday();
        controller.saveTo(card, withBrand);
        QTRY_COMPARE(saved.count(), 1);
        QVERIFY2(exportedOn(savedOn), qPrintable(date->property("text").toString()));
        const QImage first(withBrand);
        QVERIFY(!first.isNull());
        const qreal ratio = window->effectiveDevicePixelRatio();
        for (const QPoint &corner : {QPoint(0, 0), QPoint(first.width() - 1, 0),
                                   QPoint(0, first.height() - 1), QPoint(first.width() - 1, first.height() - 1)})
            QCOMPARE(first.pixelColor(corner).alpha(), 255);
        QCOMPARE(first.pixelColor(first.width() / 2, first.height() / 2).alpha(), 255);
        // 正文留白与底片交界不能因缩放取整出现黑线；此范围远离角饰、正文和署名。
        auto *footer = findVisualItem(card, QStringLiteral("reflectionShareFooter"));
        QVERIFY(footer);
        const qreal footerY = footer->mapRectToItem(card, footer->boundingRect()).top() * ratio;
        for (int y = qFloor(footerY) - 2; y <= qCeil(footerY) + 2; ++y)
            for (int x = first.width() / 3; x < first.width() * 2 / 3; ++x) {
                const QColor pixel = first.pixelColor(x, y);
                QVERIFY2(pixel.alpha() == 255,
                         "正文与底片拼接处出现黑色接缝");
            }
        QVERIFY(finalTextHasInk(first, body, card, ratio));
        card->setProperty("showAttribution", false);
        QTRY_VERIFY(!brand->isVisible());
        const QString dateBefore = date->property("text").toString();
        const QString withoutBrand = output.filePath(QStringLiteral("no-brand.png"));
        controller.saveTo(card, withoutBrand);
        QTRY_COMPARE(saved.count(), 2);
        const QImage second(withoutBrand);
        QCOMPARE(date->property("text").toString(), dateBefore);
        QCOMPARE(first.size(), second.size());
        const QRectF brandBounds = brand->mapRectToItem(card, brand->boundingRect());
        const QRect brandPixels(qFloor(brandBounds.x() * ratio), qFloor(brandBounds.y() * ratio),
                               qCeil(brandBounds.width() * ratio), qCeil(brandBounds.height() * ratio));
        QVERIFY(first.copy(brandPixels) != second.copy(brandPixels));
        QCOMPARE(first.copy(0, 0, first.width(), brandPixels.top()),
                 second.copy(0, 0, second.width(), brandPixels.top()));
        const QString evidence = qEnvironmentVariable("MR_REFLECTION_SHARE_SCREENSHOT_DIR");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            const QString name = result.isEmpty() ? QStringLiteral("missing") : result;
            QVERIFY(first.save(QDir(evidence).filePath(QStringLiteral("scroll-%1.png").arg(name))));
            if (stamped)
                QVERIFY(second.save(QDir(evidence).filePath(QStringLiteral("scroll-no-brand.png"))));
        }
        QVariantMap longRun = run;
        longRun.insert(QStringLiteral("duty_name"), QStringLiteral("非常长的副本名称需要完整换行").repeated(12));
        longRun.insert(QStringLiteral("job_id"), 99999);
        card->setProperty("runData", longRun);
        QTRY_COMPARE(job->property("jobId").toInt(), 99999);
        QCOMPARE(gameJob->property("source").toUrl().toString(), QString());
        QVERIFY(findVisualItem(job, QStringLiteral("reflectionShareJobFallback"))->isVisible());
        auto *title = findVisualItem(card, QStringLiteral("reflectionShareDutyTitle"));
        auto *metadata = findVisualItem(card, QStringLiteral("reflectionShareResultText"));
        QTRY_VERIFY(title->property("lineCount").toInt() > 2);
        QVERIFY(!title->property("truncated").toBool());
        QVERIFY(metadata->y() >= title->y() + title->height());
        const QRectF bodyBounds = body->mapRectToItem(card, body->boundingRect());
        QVERIFY(bodyBounds.bottom() + (134 * card->property("templateScale").toReal()) <= card->height());
        const QString longPath = output.filePath(QStringLiteral("wrapped-title.png"));
        controller.saveTo(card, longPath);
        QTRY_COMPARE(saved.count(), 3);
        QVERIFY(finalTextHasInk(QImage(longPath), body, card, ratio));
        if (stamped && !evidence.isEmpty())
            QVERIFY(QImage(longPath).save(QDir(evidence).filePath(QStringLiteral("scroll-wrapped-title.png"))));
        QCOMPARE(card->property("runData").toMap(), longRun);
        QVERIFY2(scene.warnings.isEmpty(), scene.warnings.isEmpty() ? "" : qPrintable(scene.warnings.first().toString()));
    }
    void scrollExamplesKeepOrderAndUnknownFacts() {
        ShareCardScene scene;
        auto &controller = scene.controller;
        QVERIFY2(scene.create(R"(import QtQuick
import MentorRecorder
Window { visible: true; width: 1180; height: 900
    ReflectionShareCard { width: 1140 }
})"), qPrintable(scene.errors));
        auto *window = scene.window();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *card = findVisualItem(window->contentItem(), QStringLiteral("reflectionShareCard"));
        QVERIFY(card);
        QVariantList runs = exampleCollection({{QStringLiteral("result"), QStringLiteral("COMPLETED")}},
                                              QStringLiteral("06:40:14"));
        card->setProperty("runsData", runs);
        QTRY_COMPARE(visibleEntries(card).size(), 3);
        const auto entries = visibleEntries(card);
        QCOMPARE(entries.first()->mapToItem(card, QPointF()).y(), 292.0);
        for (int i = 0; i < entries.size(); ++i) {
            auto *title = findVisualItem(entries[i], QStringLiteral("reflectionShareDutyTitle"));
            auto *body = findVisualItem(entries[i], QStringLiteral("reflectionShareFullText"));
            auto *stamp = findVisualItem(entries[i], QStringLiteral("reflectionShareResultStamp"));
            QVERIFY(title && body && stamp);
            const QVariantMap run = runs[i].toMap();
            QCOMPARE(title->property("text").toString(), run.value(QStringLiteral("duty_name")).toString());
            QCOMPARE(body->property("text").toString(),
                     run.value(QStringLiteral("reflection")).toMap().value(QStringLiteral("text")).toString());
            // 用户 HTML 标注的相对基线：35 / 69 / 128，正文行距 48。
            QCOMPARE(title->y() + title->baselineOffset(), 35.0);
            auto *metadata = findVisualItem(entries[i], QStringLiteral("reflectionShareResultText"));
            QCOMPARE(metadata->y() + metadata->baselineOffset(), 69.0);
            // 系统回退字体的属性排版框可能更高，正文必须允许向下避让。
            QVERIFY(body->y() + body->baselineOffset() >= 128.0);
            auto *mood = findVisualItem(entries[i], QStringLiteral("reflectionShareMoodTag"));
            QVERIFY(mood);
            const qreal metadataBottom = qMax(metadata->y() + metadata->height(),
                                               mood->isVisible() ? mood->y() + mood->height() : 0.0);
            QCOMPARE(body->y() + body->baselineOffset(), qMax(128.0, metadataBottom + 51.0));
            QVERIFY(body->y() + body->baselineOffset() - 36 >= metadata->y() + metadata->height() + 15);
            QVERIFY(title->x() + title->width() <= stamp->x());
            QVERIFY(body->y() + body->baselineOffset() - body->property("font").value<QFont>().pixelSize() >= stamp->y() + stamp->height());
        }
        const QString evidence = qEnvironmentVariable("MR_REFLECTION_SHARE_SCREENSHOT_DIR");
        QTemporaryDir output;
        QSignalSpy saved(&controller, &mr::ReflectionShareController::saved);
        const QString scroll = output.filePath(QStringLiteral("scroll.png"));
        controller.saveTo(card, scroll);
        QTRY_COMPARE(saved.count(), 1);
        QVERIFY(finalTextHasInk(QImage(scroll), findVisualItem(entries.last(), QStringLiteral("reflectionShareFullText")), card, window->effectiveDevicePixelRatio()));
        if (!evidence.isEmpty())
            QVERIFY(QImage(scroll).save(QDir(evidence).filePath(QStringLiteral("example-scroll.png"))));
        card->setProperty("runsData", QVariantList{runs.first()});
        QTRY_COMPARE(visibleEntries(card).size(), 1);
        auto *singleEntry = visibleEntries(card).constFirst();
        QCOMPARE(card->height(), 506.0);
        QCOMPARE(singleEntry->property("dividerY").toReal(), 238.0);
        for (const auto &[name, baseline] : {std::pair{"reflectionShareDutyTitle", 156.0},
                                           std::pair{"reflectionShareResultText", 192.0},
                                           std::pair{"reflectionShareFullText", 304.0}}) {
            auto *text = findVisualItem(singleEntry, QString::fromLatin1(name));
            QVERIFY(text);
            QCOMPARE(text->y() + text->baselineOffset(), baseline);
        }
        const QString single = output.filePath(QStringLiteral("single.png"));
        controller.saveTo(card, single);
        QTRY_COMPARE(saved.count(), 2);
        if (!evidence.isEmpty())
            QVERIFY(QImage(single).save(QDir(evidence).filePath(QStringLiteral("example-single.png"))));
        QVariantMap twoLineRun = runs.first().toMap();
        twoLineRun.insert(QStringLiteral("duty_name"), QStringLiteral("很长的副本名称").repeated(3));
        card->setProperty("runsData", QVariantList{twoLineRun});
        auto *twoLineTitle = findVisualItem(singleEntry, QStringLiteral("reflectionShareDutyTitle"));
        QTRY_COMPARE(twoLineTitle->property("lineCount").toInt(), 2);
        QCOMPARE(twoLineTitle->y() + twoLineTitle->baselineOffset(), 138.0);
        auto *twoLineMeta = findVisualItem(singleEntry, QStringLiteral("reflectionShareResultText"));
        QVERIFY(twoLineMeta->y() + twoLineMeta->baselineOffset() >= 210.0);
        QVERIFY(twoLineMeta->y() >= twoLineTitle->y() + twoLineTitle->height());
        QVERIFY(singleEntry->property("dividerY").toReal() >= 238.0);
        const QString twoLine = output.filePath(QStringLiteral("two-lines.png"));
        controller.saveTo(card, twoLine);
        QTRY_COMPARE(saved.count(), 3);
        if (!evidence.isEmpty())
            QVERIFY(QImage(twoLine).save(QDir(evidence).filePath(QStringLiteral("example-single-two-lines.png"))));
        QVariantMap imported = runs.last().toMap();
        imported.remove(QStringLiteral("matched_at_utc"));
        imported.insert(QStringLiteral("result"), QStringLiteral("UNKNOWN"));
        imported.insert(QStringLiteral("import_metadata"), QVariantMap{{QStringLiteral("source_recorded_at"), QStringLiteral("1999-01-01 00:00:00")}});
        runs[2] = imported;
        card->setProperty("runsData", runs);
        QTRY_COMPARE(visibleEntries(card).size(), 3);
        const auto unknownEntries = visibleEntries(card);
        QVERIFY(!findVisualItem(unknownEntries.last(), QStringLiteral("reflectionShareResultStamp"))->isVisible());
        auto *meta = findVisualItem(card, QStringLiteral("reflectionShareCollectionMeta"));
        QVERIFY(meta);
        QVERIFY(!meta->property("dateLabel").toString().contains(QStringLiteral("1999")));
        QVERIFY(meta->property("dateLabel").toString().contains(QStringLiteral("1 条游玩时间未知")));
        QVERIFY(findVisualItem(unknownEntries.last(), QStringLiteral("reflectionShareTimeText"))->property("text").toString().contains(QStringLiteral("1999-01-01 00:00:00 · 游玩时间未知")));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ReflectionShareDialog) {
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
    ReflectionShareDialogTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "ReflectionShareDialogTests.moc"
