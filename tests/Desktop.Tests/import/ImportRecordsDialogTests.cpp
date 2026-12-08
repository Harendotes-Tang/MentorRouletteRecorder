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
