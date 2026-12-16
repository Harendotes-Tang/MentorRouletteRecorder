// Loads the production import dialog to check row review, editing and accessible controls.
#include "DesktopTestRunner.h"
#include "ImportRecordsController.h"
#include "QmlComponentTestSupport.h"
#include "RecordingBackend.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTest>
#include <algorithm>
#include <memory>

namespace {
class LightImportTheme final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool dark READ dark CONSTANT)

public:
    bool dark() const { return false; }
};

QPoint itemCenter(QQuickItem *item)
{
    return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
}

class ImportRecordsDialogTests final : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
    }

    void selectingAnotherRowPreservesScrollPosition_data()
    {
        QTest::addColumn<bool>("unselected");
        QTest::newRow("all") << false;
        QTest::newRow("unselected") << true;
    }

    void selectingAnotherRowPreservesScrollPosition()
    {
        mrtest::RecordingBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\t职业\n合成副本\t骑士"));
        QJsonArray rows;
        for (int i = 1; i <= 10; ++i) {
            const QJsonObject candidate{{"duty_name", QStringLiteral("副本%1").arg(i)}, {"job_id", 19}};
            rows.append(QJsonObject{{"row_number", i}, {"status", "new"}, {"can_import", true}, {"candidate", candidate}});
        }
        backend.last().reply->succeed({{"preview_id", "scroll-preview"}, {"rows", rows},
                                       {"summary", QJsonObject{{"total", 10}, {"new", 10}}}});
        controller.setAllImportableSelected(false);
        controller.setCurrentRow(5);
        LightImportTheme theme;
        mrtest::QmlComponentScene scene;
        scene.engine.rootContext()->setContextProperty(QStringLiteral("App"), &theme);
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ImportRecords"), &controller);
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 1080; height: 750; visible: true
    ImportRecordsDialog { Component.onCompleted: open() }
})", QStringLiteral("/dialogs/ScrollSelection.qml")), qPrintable(scene.errors));
        auto *window = scene.window();
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        auto *list = scene.root->findChild<QQuickItem *>(QStringLiteral("importCandidates"));
        QVERIFY(list);
        QFETCH(bool, unselected);
        if (unselected) {
            auto *filter = scene.root->findChild<QQuickItem *>(QStringLiteral("importFilterUnselected"));
            QVERIFY(filter);
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(filter));
        }
        QTRY_COMPARE(list->property("currentIndex").toInt(), 6);
        QTest::qWait(100);
        QVERIFY(QMetaObject::invokeMethod(list, "positionViewAtEnd"));
        QTest::qWait(50);
        const auto y = list->property("contentY").toReal();
        QVERIFY2(y > list->property("originY").toReal(), qPrintable(QStringLiteral("scroll %1 origin %2 height %3 total %4").arg(y).arg(list->property("originY").toReal()).arg(list->height()).arg(list->property("contentHeight").toReal())));
        auto *check = mrtest::findVisualItem(list, QStringLiteral("importRowCheck7"));
        QVERIFY(check);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(check));
        QTRY_COMPARE(controller.selectedCount(), 1);
        QTest::qWait(100);
        QCOMPARE(controller.currentRow(), 5);
        if (unselected) {
            QCOMPARE(list->property("count").toInt(), 10);
            QVERIFY(list->property("atYEnd").toBool());
            QVERIFY(list->property("contentY").toReal() > list->property("originY").toReal());
        } else {
            QCOMPARE(list->property("contentY").toReal(), y);
        }
        QVERIFY(controller.rows().at(7).toMap().value("selected").toBool());
    }

    void emptyReviewFilterCannotChangeAHiddenRow()
    {
        mrtest::RecordingBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\t职业\n合成副本\t骑士"));
        const QJsonObject candidate{{"duty_name", QStringLiteral("合成副本")},
                                    {"job_id", 19}, {"job_name", QStringLiteral("骑士")}};
        const QJsonObject row{{"row_number", 1}, {"status", "new"}, {"can_import", true},
                              {"incomplete", true}, {"candidate", candidate}};
        backend.last().reply->succeed({{"preview_id", "single-preview"}, {"rows", QJsonArray{row}},
                                       {"summary", QJsonObject{{"total", 1}, {"new", 1}, {"incomplete", 1}}}});
        QCOMPARE(controller.currentRow(), 0);
        const QVariantMap original = controller.currentCandidate();
        controller.setRowSelected(0, true);
        QCOMPARE(controller.selectedCount(), 1);

        LightImportTheme theme;
        QStringList warnings;
        mrtest::QmlComponentScene scene;
        scene.engine.rootContext()->setContextProperty(QStringLiteral("App"), &theme);
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ImportRecords"), &controller);
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QObject::connect(&scene.engine, &QQmlEngine::warnings, &scene.engine, [&warnings](const QList<QQmlError> &entries) {
            for (const auto &entry : entries)
                warnings.append(entry.toString());
        });
        QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 980; height: 640; visible: true
    ImportRecordsDialog { Component.onCompleted: open() }
})", QStringLiteral("/dialogs/EmptyReviewFilter.qml")), qPrintable(scene.errors));
        auto *window = scene.window();
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        const auto find = [&scene](const char *name) {
            return scene.root->findChild<QQuickItem *>(QLatin1String(name));
        };
        auto *dialog = scene.root->findChild<QObject *>(QStringLiteral("importRecordsDialog"));
        auto *list = find("importCandidates");
        auto *unknown = find("importFilterUnknownJob");
        auto *all = find("importFilterAll");
        auto *unselected = find("importFilterUnselected");
        auto *fields = find("importFieldsPane");
        auto *reflection = find("importReflectionText");
        QVERIFY(dialog && list && unknown && all && unselected && fields && reflection);
        QTRY_VERIFY(fields->isVisible());
        QTRY_VERIFY(unknown->width() > 0);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(unknown));
        QTRY_COMPARE(controller.currentRow(), -1);
        QVERIFY(list->hasActiveFocus());
        QCOMPARE(list->property("currentIndex").toInt(), -1);
        QVERIFY(!fields->isVisible() && !reflection->isEnabled());
        QTest::keyClick(window, Qt::Key_Space);
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(QMetaObject::invokeMethod(dialog, "edit", Q_ARG(QVariant, QStringLiteral("duty_name")),
                                         Q_ARG(QVariant, QStringLiteral("隐藏行"))));
        QCOMPARE(controller.selectedCount(), 1);
        QVERIFY(controller.previewValid());

        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(all));
        QTRY_COMPARE(controller.currentRow(), 0);
        QTRY_VERIFY(reflection->isEnabled());
        QCOMPARE(controller.currentCandidate(), original);
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(controller.selectedCount(), 0);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenter(unselected));
        QTRY_COMPARE(controller.currentRow(), 0);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(controller.currentRow(), -1);
        QCOMPARE(controller.selectedCount(), 1);
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(controller.selectedCount(), 1);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
    }

    // Review 2026-12-16: Enter on a row the preview cannot import (a duplicate) said 内容有修改，
    // 请先重新校验 - nothing had changed. It says why that row cannot be ticked.
    void enterOnARowThatCannotBeImportedSaysWhy()
    {
        mrtest::RecordingBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\t职业\n合成副本\t骑士"));
        const QJsonObject candidate{{"duty_name", QStringLiteral("合成副本")},
                                    {"job_id", 19}, {"job_name", QStringLiteral("骑士")}};
        const QJsonObject row{{"row_number", 1}, {"status", "duplicate"}, {"can_import", false},
                              {"candidate", candidate}};
        backend.last().reply->succeed({{"preview_id", "duplicate-preview"}, {"rows", QJsonArray{row}},
                                       {"summary", QJsonObject{{"total", 1}, {"duplicate", 1}}}});
        QCOMPARE(controller.currentRow(), 0);
        QVERIFY(controller.previewValid());

        LightImportTheme theme;
        mrtest::QmlComponentScene scene;
        scene.engine.rootContext()->setContextProperty(QStringLiteral("App"), &theme);
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ImportRecords"), &controller);
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 980; height: 640; visible: true
    ImportRecordsDialog { Component.onCompleted: open() }
})", QStringLiteral("/dialogs/DuplicateRowEnter.qml")), qPrintable(scene.errors));
        auto *window = scene.window();
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        auto *dialog = scene.root->findChild<QObject *>(QStringLiteral("importRecordsDialog"));
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(dialog, "checkAndNext"));
        QCOMPARE(controller.selectedCount(), 0);
        const QString hint = dialog->property("navigationHint").toString();
        QVERIFY2(!hint.contains(QString::fromUtf8("内容有修改")), qPrintable(hint));
        QVERIFY2(hint.contains(QString::fromUtf8("重复，跳过")), qPrintable(hint));
    }

    // The list and the record under review call a row by the same number: the row of the original
    // sheet, which can skip numbers, not its place in the preview - and a sheet row is a 行
    // (review 2026-12-14, #34).
    void theListAndTheReviewNumberARowAlike()
    {
        mrtest::RecordingBackend backend;
        mr::ImportRecordsController controller;
        controller.setBackend(&backend);
        controller.importText(QStringLiteral("副本\t职业\n合成副本\t骑士\n\n\n第二副本\t骑士"));
        const QJsonObject candidate{{"duty_name", QStringLiteral("合成副本")},
                                    {"job_id", 19}, {"job_name", QStringLiteral("骑士")}};
        const QJsonObject first{{"row_number", 3}, {"status", "new"}, {"can_import", true}, {"candidate", candidate}};
        const QJsonObject second{{"row_number", 7}, {"status", "new"}, {"can_import", true}, {"candidate", candidate}};
        backend.last().reply->succeed({{"preview_id", "gapped-preview"}, {"rows", QJsonArray{first, second}},
                                       {"summary", QJsonObject{{"total", 2}, {"new", 2}}}});
        QCOMPARE(controller.rows().at(1).toMap().value(QStringLiteral("source_row_number")).toInt(), 7);

        LightImportTheme theme;
        mrtest::QmlComponentScene scene;
        scene.engine.rootContext()->setContextProperty(QStringLiteral("App"), &theme);
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ImportRecords"), &controller);
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 980; height: 640; visible: true
    ImportRecordsDialog { Component.onCompleted: open() }
})", QStringLiteral("/dialogs/RowNumberProbe.qml")), qPrintable(scene.errors));
        auto *window = scene.window();
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        auto *number = scene.root->findChild<QQuickItem *>(QStringLiteral("importRowNumber"));
        QVERIFY(number);
        QTRY_COMPARE(controller.currentRow(), 0);
        QTRY_COMPARE(number->property("text").toString(), QString::fromUtf8("第 3 行"));
        controller.setCurrentRow(1);
        QTRY_COMPARE(number->property("text").toString(), QString::fromUtf8("第 7 行"));
        // The list says the same number before the duty.
        QQuickItem *row = mrtest::findVisualItem(window->contentItem(), QStringLiteral("importRecordRow1"));
        QVERIFY(row);
        const auto texts = [](auto &&self, QQuickItem *item, QStringList &out) -> void {
            if (item->inherits("QQuickText"))
                out << item->property("text").toString();
            const auto children = item->childItems();
            for (auto *child : children)
                self(self, child, out);
        };
        QStringList shown;
        texts(texts, row, shown);
        QVERIFY2(std::ranges::any_of(shown, [](const QString &text) { return text.startsWith(QStringLiteral("7. ")); }),
                 qPrintable(shown.join(QLatin1Char('|'))));
    }

    // 「第 %1 条」 and 「已勾选 %1 条」 are whole sentences: one plain text that elides, not a
    // rolling figure that clips mid-glyph and rolls the words beside the number
    // (audit 2026-12-02, L2-3).
    void rowAndSelectionSentencesAreOneElidingText()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 120; height: 160; visible: true
    ImportRecordsDialog { controller: null }
})", QUrl::fromLocalFile(QString::fromUtf8(MR_DESKTOP_QML_DIR) + "/dialogs/SentenceProbe.qml"));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root != nullptr, qPrintable(component.errorString()));
        for (const char *name : {"importRowNumber", "importSelectedCount"}) {
            auto *text = root->findChild<QQuickItem *>(QString::fromLatin1(name));
            QVERIFY2(text && text->inherits("QQuickText"), name);
            QCOMPARE(text->property("elide").toInt(), int(Qt::ElideRight));
            QCOMPARE(text->property("textFormat").toInt(), 0); // Text.PlainText
        }
        QCOMPARE(root->findChild<QQuickItem *>(QStringLiteral("importSelectedCount"))->property("text").toString(),
                 QString::fromUtf8("还没有勾选记录"));
    }
    // 耗时（毫秒）: digits, thousands separators allowed, are read as the number; anything else is
    // kept as typed, so the Collector refuses the row instead of the duration silently becoming
    // empty, as Number() made it (audit 2026-12-06, L2-1).
    void aTypedDurationIsReadOrRefusedNeverErased()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 120; height: 160; visible: true
    ImportRecordsDialog { controller: null }
})", QUrl::fromLocalFile(QString::fromUtf8(MR_DESKTOP_QML_DIR) + "/dialogs/DurationProbe.qml"));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root != nullptr, qPrintable(component.errorString()));
        QObject *dialog = root->findChild<QObject *>(QStringLiteral("importRecordsDialog"));
        QVERIFY(dialog);
        const auto read = [dialog](const QString &typed) {
            QVariant returned;
            QMetaObject::invokeMethod(dialog, "durationValue", Q_RETURN_ARG(QVariant, returned), Q_ARG(QVariant, typed));
            return returned;
        };
        QCOMPARE(read(QStringLiteral("1200000")).toDouble(), 1200000.0);
        QCOMPARE(read(QStringLiteral(" 1,200,000 ")).toDouble(), 1200000.0);
        QCOMPARE(read(QString::fromUtf8("1，200 000")).toDouble(), 1200000.0);
        for (const char *typed : {"20分钟", "20:00", "20 min"}) {
            const QVariant kept = read(QString::fromUtf8(typed));
            QCOMPARE(kept.typeId(), int(QMetaType::QString));
            QCOMPARE(kept.toString(), QString::fromUtf8(typed));
        }
        QVERIFY(read(QStringLiteral("  ")).isNull());
    }
    // The four filters are buttons without `text`: a screen reader is told each one's label and
    // count (audit 2026-12-06, L2-3).
    void theRecordFiltersAreNamedForScreenReaders()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 120; height: 160; visible: true
    ImportRecordsDialog { controller: null }
})", QUrl::fromLocalFile(QString::fromUtf8(MR_DESKTOP_QML_DIR) + "/dialogs/FilterNameProbe.qml"));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root != nullptr, qPrintable(component.errorString()));
        const QList<QPair<const char *, const char *>> filters{
            {"importFilterAll", "全部"}, {"importFilterAttention", "需处理"},
            {"importFilterUnknownJob", "职业未知"}, {"importFilterUnselected", "未勾选"}};
        for (const auto &[name, label] : filters) {
            auto *button = root->findChild<QQuickItem *>(QString::fromLatin1(name));
            QVERIFY2(button, name);
            QQmlExpression spoken(qmlContext(button), button, QStringLiteral("Accessible.name"));
            const QString text = spoken.evaluate().toString();
            QVERIFY2(!spoken.hasError(), qPrintable(spoken.error().toString()));
            QCOMPARE(text, QString::fromUtf8(label) + QStringLiteral(" 0"));
        }
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ImportRecordsDialog)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    ImportRecordsDialogTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "ImportRecordsDialogTests.moc"
