// components/StyledComboBox.qml: the popup lists each option once (a box
// without a sectionRole gets no section headers) and is wide enough for the
// longest option, however narrow the closed field is - an 86 px filter box must
// neither truncate an option to 讨伐歼… nor give every row a heading of its own.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "JobCatalog.h"
#include "RoleCatalog.h"
#include "QmlRuntime.h"
#include <QQmlContext>
#include <QSignalSpy>
#include <QGuiApplication>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTest>
#include <algorithm>

namespace {

struct Scene : mrtest::QmlComponentScene
{
    QSignalSpy warnings{&engine, &QQmlEngine::warnings};
    bool create(const QByteArray &qml)
    {
        // The engine owns these catalogues until after its QML root is destroyed.
        engine.rootContext()->setContextProperty(QStringLiteral("Jobs"), new mr::JobCatalog(&engine));
        engine.rootContext()->setContextProperty(QStringLiteral("Roles"), new mr::RoleCatalog(&engine));
        return QmlComponentScene::create(qml, QStringLiteral("/components/ComboProbe.qml"));
    }

};

// A MotionSelectionSlide (the gliding plate of card 02) anywhere under `item`.
bool holdsGlidingPlate(const QQuickItem *item)
{
    if (!item)
        return false;
    if (item->property("leadT").isValid() && item->property("trailT").isValid())
        return true;
    const auto children = item->childItems();
    return std::ranges::any_of(children, [](const QQuickItem *child) { return holdsGlidingPlate(child); });
}

} // namespace

namespace {
class StyledComboBoxTests final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();

    void aBoxWithoutSectionsListsEachOptionOnce();
    void thePopupGrowsToTheLongestOption();
    void aBoxWithASectionRoleStillGetsItsHeaders();
    void dropdownRowPlatesFadeInPlace();
    void theListOpensOnTheSideWithRoom();
    void aMinimisedWindowIsNotSeen();
    void theOptionsAreMeasuredOncePerList();
};
} // namespace

void StyledComboBoxTests::initTestCase()
{
    QVERIFY(mrtest::registerSourceQmlComponents());
}

void StyledComboBoxTests::aBoxWithoutSectionsListsEachOptionOnce()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window {
    width: 480; height: 400; visible: true
    StyledComboBox { objectName: "box"; x: 20; y: 20; width: 86
                     model: ["类型", "四人迷宫", "讨伐歼灭战", "大型任务", "行会令"] }
})"), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    QQuickItem *box = scene.root->findChild<QQuickItem *>(QStringLiteral("box"));
    QVERIFY(box);
    QCOMPARE(box->property("sectionRole").toString(), QString());

    QVERIFY(QMetaObject::invokeMethod(box->property("popup").value<QObject *>(), "open"));
    QTRY_VERIFY(box->property("popup").value<QObject *>()->property("visible").toBool());
    QObject *popup = box->property("popup").value<QObject *>();
    QQuickItem *list = popup->property("contentItem").value<QQuickItem *>();
    QVERIFY(list);
    // Five rows, and no section header anywhere in the list.
    QTRY_COMPARE(list->property("count").toInt(), 5);
    QCOMPARE(mrtest::findVisualItems(list, QStringLiteral("comboSectionHeader")).size(), 0);
    QVERIFY(list->property("section").value<QObject *>()->property("delegate").isNull()
            || !list->property("section").value<QObject *>()->property("delegate").value<QObject *>());
    QCOMPARE(scene.warnings.count(), 0);
}

void StyledComboBoxTests::thePopupGrowsToTheLongestOption()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window {
    width: 480; height: 400; visible: true
    StyledComboBox { objectName: "box"; x: 20; y: 20; width: 86
                     model: ["类型", "一个特别特别长的副本种类名称"] }
})"), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    QQuickItem *box = scene.root->findChild<QQuickItem *>(QStringLiteral("box"));
    QVERIFY(box);
    QVERIFY(QMetaObject::invokeMethod(box->property("popup").value<QObject *>(), "open"));
    QObject *popup = box->property("popup").value<QObject *>();
    QTRY_VERIFY(popup->property("visible").toBool());
    // Wider than the 86 px field, and at least as wide as the text needs.
    QVERIFY(popup->property("width").toReal() > 86);
    QVERIFY(popup->property("widestOption").toReal() > 86);
    QCOMPARE(popup->property("width").toReal(), popup->property("widestOption").toReal());
    QCOMPARE(scene.warnings.count(), 0);
}

void StyledComboBoxTests::aBoxWithASectionRoleStillGetsItsHeaders()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window {
    width: 480; height: 400; visible: true
    StyledComboBox { objectName: "box"; x: 20; y: 20; width: 160
                     textRole: "name"; sectionRole: "group"
                     showJobIcons: true
                     model: [{ name: "骑士", group: "坦克", job_id: 19 }, { name: "战士", group: "坦克", job_id: 21 },
                             { name: "白魔法师", group: "治疗", job_id: 24 }] }
})"), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    QQuickItem *box = scene.root->findChild<QQuickItem *>(QStringLiteral("box"));
    QVERIFY(box);
    QVERIFY(QMetaObject::invokeMethod(box->property("popup").value<QObject *>(), "open"));
    QObject *popup = box->property("popup").value<QObject *>();
    QTRY_VERIFY(popup->property("visible").toBool());
    QQuickItem *list = popup->property("contentItem").value<QQuickItem *>();
    QVERIFY(list);
    QTRY_COMPARE(list->property("count").toInt(), 3);
    // Two groups, two headers.
    QTRY_COMPARE(mrtest::findVisualItems(list, QStringLiteral("comboSectionHeader")).size(), 2);
    const auto jobs = [list] { return mrtest::findVisualItems(list, QStringLiteral("comboJobIcon")); };
    const auto roles = [list] { return mrtest::findVisualItems(list, QStringLiteral("comboRoleIcon")); };
    QTRY_COMPARE(jobs().size(), 3);
    QTRY_COMPARE(roles().size(), 3);
    const int expectedJobs[] = {19, 21, 24};
    for (int index = 0; index < 3; ++index) {
        QQuickItem *row = nullptr;
        QVERIFY(QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, index)));
        QVERIFY(row);
        const auto job = mrtest::findVisualItems(row, QStringLiteral("comboJobIcon"));
        const auto role = mrtest::findVisualItems(row, QStringLiteral("comboRoleIcon"));
        QCOMPARE(job.size(), 1);
        QCOMPARE(role.size(), 1);
        QVERIFY(job.first()->isVisible() && role.first()->isVisible());
        QCOMPARE(job.first()->size(), QSizeF(20, 20));
        QCOMPARE(role.first()->size(), QSizeF(18, 18));
        QCOMPARE(job.first()->property("jobId").toInt(), expectedJobs[index]);
        QCOMPARE(role.first()->property("role").toString(), index == 2 ? QStringLiteral("治疗") : QStringLiteral("坦克"));
    }
    QVERIFY(box->setProperty("showJobIcons", false));
    QTRY_VERIFY(jobs().isEmpty() && roles().isEmpty());
    QCOMPARE(scene.warnings.count(), 0);
}

// Card 32 (Dropdown): each row of the list has its own plate. When the highlight moves to
// another row, that row's plate fades in while the old row's fades out, each in its place, so
// for a moment both rows carry a plate; no plate glides between the rows (owner, 2026-12-02).
// Without motion the plates switch at once.
void StyledComboBoxTests::dropdownRowPlatesFadeInPlace()
{
    // A text-only list must not touch either job or role catalogues.
    mrtest::QmlComponentScene scene;
    QSignalSpy warnings(&scene.engine, &QQmlEngine::warnings);
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 320; height: 320; visible: true
    StyledComboBox { objectName: "box"; x: 20; y: 20; width: 160; model: ["Newest", "Popular", "Price"] }
})", QStringLiteral("/components/ComboProbe.qml")), qPrintable(scene.errors));
    auto *window = scene.window();
    QVERIFY(QTest::qWaitForWindowExposed(window));
    auto *box = scene.root->findChild<QQuickItem *>(QStringLiteral("box"));
    QVERIFY(box);
    auto *popup = box->property("popup").value<QObject *>();
    QVERIFY(popup);
    box->forceActiveFocus(Qt::TabFocusReason);
    QVERIFY(QMetaObject::invokeMethod(popup, "open"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QTRY_VERIFY(!box->property("rowsRevealing").toBool());
    auto *list = popup->property("contentItem").value<QQuickItem *>();
    QVERIFY(list);
    QVERIFY(!holdsGlidingPlate(list));
    QVERIFY(!holdsGlidingPlate(popup->property("background").value<QQuickItem *>()));
    const auto plateOf = [list](int index) -> QQuickItem * {
        QQuickItem *row = nullptr;
        QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, index));
        auto *plate = row ? row->property("background").value<QQuickItem *>() : nullptr;
        return plate && plate->objectName() == QLatin1String("comboRowHighlight") ? plate : nullptr;
    };
    auto *first = plateOf(0);
    auto *second = plateOf(1);
    QVERIFY(first && second);
    const auto level = [](const QQuickItem *plate) { return plate->property("level").toReal(); };
    QCOMPARE(box->property("highlightedIndex").toInt(), 0);
    QTRY_COMPARE(level(first), 1.0);
    QCOMPARE(level(second), 0.0);
    QVERIFY(!second->isVisible());

    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(box->property("highlightedIndex").toInt(), 1);
    QVERIFY(first->property("fading").toBool());
    QVERIFY(second->property("fading").toBool());
    bool bothCarryAPlate = false;
    for (int step = 0; step < 100 && (first->property("fading").toBool() || second->property("fading").toBool()); ++step) {
        bothCarryAPlate = bothCarryAPlate
            || (first->isVisible() && second->isVisible() && level(first) > 0 && level(first) < 1
                && level(second) > 0 && level(second) < 1);
        QTest::qWait(10);
    }
    QVERIFY(bothCarryAPlate);
    QTRY_VERIFY(!first->isVisible());
    QCOMPARE(level(second), 1.0);
    // Each plate stays on its own row.
    QCOMPARE(first->x(), 0.0);
    QCOMPARE(second->x(), 0.0);
    QVERIFY(!holdsGlidingPlate(list));

    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    QTest::keyClick(window, Qt::Key_Up);
    QCOMPARE(box->property("highlightedIndex").toInt(), 0);
    QCOMPARE(level(first), 1.0);
    QCOMPARE(level(second), 0.0);
    QVERIFY(!second->isVisible());
    QCOMPARE(warnings.count(), 0);
}

// The list opens below its field; when it does not fit there it opens on the side with more
// room, keeps 16 px from the window's edge and scrolls inside that height. Decided at each
// opening (the placement used to be computed once, when the box was created, and never again).
void StyledComboBoxTests::theListOpensOnTheSideWithRoom()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window {
    width: 480; height: 400; visible: true
    StyledComboBox { objectName: "box"; x: 20; y: 20; width: 160; model: 30 }
})"), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    QQuickItem *box = scene.root->findChild<QQuickItem *>(QStringLiteral("box"));
    QVERIFY(box);
    QObject *popup = box->property("popup").value<QObject *>();
    QVERIFY(popup);

    // Near the top: below the field, cut to the room that side has.
    QVERIFY(QMetaObject::invokeMethod(popup, "open"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QVERIFY(!popup->property("above").toBool());
    QVERIFY(popup->property("y").toReal() > 0);
    const qreal bottom = box->y() + popup->property("y").toReal() + popup->property("height").toReal();
    QVERIFY2(bottom <= 400 - 16 + 0.5, qPrintable(QStringLiteral("list ends at %1").arg(bottom)));
    QVERIFY(QMetaObject::invokeMethod(popup, "close"));
    QTRY_VERIFY(!popup->property("visible").toBool());

    // Moved to the bottom of the window: the same box now opens upward.
    box->setY(400 - 20 - box->height());
    QVERIFY(QMetaObject::invokeMethod(popup, "open"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QVERIFY(popup->property("above").toBool());
    const qreal top = box->y() + popup->property("y").toReal();
    QVERIFY2(top >= 16 - 0.5 && top + popup->property("height").toReal() <= box->y(),
             qPrintable(QStringLiteral("list starts at %1").arg(top)));
    QVERIFY(QMetaObject::invokeMethod(popup, "close"));
    QTRY_VERIFY(!popup->property("visible").toBool());

    // About 100 px below and 230 px above: the 30 rows (340 px) do not fit below, so the list
    // opens upward. The side is chosen from the rows the list will hold, not from the list as
    // it is before its rows are made (then 8 px, which "fits" anywhere with 8 px below).
    box->setY(250);
    QVERIFY(QMetaObject::invokeMethod(popup, "open"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QVERIFY(popup->property("wantedHeight").toReal() > 300);
    QVERIFY(popup->property("above").toBool());
    QVERIFY(popup->property("height").toReal() > 150);
    QCOMPARE(scene.warnings.count(), 0);
}

// Review RV-QML-6: the chevron, and the result bar beside it on the overview, animate only on
// screen; a minimised window is as unseen as a hidden one, as for StatusPulse and OverlayBar.
void StyledComboBoxTests::aMinimisedWindowIsNotSeen()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window {
    width: 480; height: 400; visible: true
    StyledComboBox { objectName: "box"; x: 20; y: 20; width: 120; model: ["类型", "四人迷宫"] }
    StackedResultBar { objectName: "bar"; x: 20; y: 80; width: 200 }
})"), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    QObject *box = scene.root->findChild<QObject *>(QStringLiteral("box"));
    QObject *bar = scene.root->findChild<QObject *>(QStringLiteral("bar"));
    QVERIFY(box && bar);
    QVERIFY(box->property("feedbackVisible").toBool());
    QVERIFY(bar->property("feedbackVisible").toBool());
    scene.window()->showMinimized();
    if (!QTest::qWaitFor([&scene] { return scene.window()->visibility() == QWindow::Minimized; }))
        QSKIP("This platform plugin does not report a minimised window.");
    QTRY_VERIFY(!box->property("feedbackVisible").toBool());
    QVERIFY(!bar->property("feedbackVisible").toBool());
    scene.window()->showNormal();
    QTRY_VERIFY(box->property("feedbackVisible").toBool());
    QVERIFY(bar->property("feedbackVisible").toBool());
    QCOMPARE(scene.warnings.count(), 0);
}

// Review 2026-12-16: DateField's year box (9900 years) laid every option out again, to measure
// its width, each time it opened. The list is measured once; another list is measured again.
void StyledComboBoxTests::theOptionsAreMeasuredOncePerList()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window {
    width: 480; height: 400; visible: true
    StyledComboBox { objectName: "box"; x: 20; y: 20; width: 86
                     model: Array.from({length: 2000}, (_, i) => String(i + 100)) }
})"), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    QQuickItem *box = scene.root->findChild<QQuickItem *>(QStringLiteral("box"));
    QVERIFY(box);
    QObject *popup = box->property("popup").value<QObject *>();
    QVERIFY(popup);
    QObject *metrics = nullptr;
    const auto children = popup->findChildren<QObject *>();
    for (QObject *child : children) {
        if (QByteArray(child->metaObject()->className()).startsWith("QQuickTextMetrics"))
            metrics = child;
    }
    QVERIFY(metrics);
    QSignalSpy measured(metrics, SIGNAL(textChanged()));
    QVERIFY(QMetaObject::invokeMethod(popup, "open"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QVERIFY(measured.count() > 0);
    const qreal widest = popup->property("widestOption").toReal();
    QVERIFY(widest > 0);
    QVERIFY(QMetaObject::invokeMethod(popup, "close"));
    QTRY_VERIFY(!popup->property("visible").toBool());

    measured.clear();
    QVERIFY(QMetaObject::invokeMethod(popup, "open"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QCOMPARE(measured.count(), 0);
    QCOMPARE(popup->property("widestOption").toReal(), widest);
    QVERIFY(QMetaObject::invokeMethod(popup, "close"));
    QTRY_VERIFY(!popup->property("visible").toBool());

    // Other options are measured when the list next opens.
    QVERIFY(box->setProperty("model", QStringList{QStringLiteral("类型"), QStringLiteral("一个特别特别长的副本种类名称")}));
    QVERIFY(QMetaObject::invokeMethod(popup, "open"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QVERIFY(measured.count() > 0);
    QVERIFY(popup->property("widestOption").toReal() > widest);
    QCOMPARE(scene.warnings.count(), 0);
}

MR_DESKTOP_TEST_SUITE(StyledComboBox)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR", "C:/Windows/Fonts");
    QGuiApplication app(argc, argv);
    StyledComboBoxTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "StyledComboBoxTests.moc"
