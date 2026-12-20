#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "IBackend.h"
#include "ReflectionLibraryController.h"
#include "RunListModel.h"
#include "Formatters.h"
#include "JobCatalog.h"

#include <QGuiApplication>
#include <QFont>
#include <QFontDatabase>
#include <QDir>
#include <QJsonArray>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QScopeGuard>
#include <QTranslator>
#include <memory>
#include <functional>
#include <utility>

namespace {
class QueryBackend final : public mr::IBackend
{
public:
    QString backendName() const override { return QStringLiteral("test"); }
    bool isConnected() const override { return true; }
    QList<QJsonObject> queries;
    bool reject = false;
    mr::BackendReply *request(const QString &type, const QJsonObject &payload) override {
        queries.append(payload);
        auto *reply = new mr::BackendReply(QStringLiteral("test"), type, this);
        const bool rejected = reject;
        const int page = payload.value(QStringLiteral("page")).toInt(1);
        QJsonArray ids = payload.value(QStringLiteral("filter")).toObject().value(QStringLiteral("run_id")).toArray();
        if (ids.isEmpty()) ids.append(QStringLiteral("page-%1").arg(page));
        QTimer::singleShot(0, reply, [reply, rejected, page, ids] {
            if (rejected) {
                reply->fail(QStringLiteral("ERR_QUERY"), QStringLiteral("数据库暂不可读"));
                return;
            }
            QJsonArray items;
            for (const auto &id : ids)
                items.append(QJsonObject{{QStringLiteral("run_id"), id},
                {QStringLiteral("duty_name"), QStringLiteral("长中文副本名称用于选择验证")},
                {QStringLiteral("job_id"), 24}, {QStringLiteral("job_name"), QStringLiteral("白魔法师")},
                {QStringLiteral("result"), QStringLiteral("COMPLETED")},
                {QStringLiteral("reflection"), QJsonObject{{QStringLiteral("text"), QStringLiteral("完整心得")}}}});
            reply->succeed({{QStringLiteral("items"), items}, {QStringLiteral("page_info"),
                QJsonObject{{QStringLiteral("page"), page}, {QStringLiteral("total"), 31}}}});
        });
        return reply;
    }
};
/// Runs kept in memory and queried the way the Collector does: soft-deleted runs
/// and runs without reflection text are left out, run_id narrows, pages slice.
class StoreBackend final : public mr::IBackend
{
public:
    QString backendName() const override { return QStringLiteral("store"); }
    bool isConnected() const override { return connected; }
    QList<QJsonObject> runs;
    bool reject = false;
    bool connected = true;
    bool holdSelection = false;
    int failingSelectionChunk = -1;
    QList<std::function<void()>> pendingSelections;
    void completeSelection(qsizetype index = 0) { pendingSelections.takeAt(index)(); }
    void setConnected(bool value) { connected = value; Q_EMIT connectionChanged(); }
    void add(const QString &id, const QString &text) {
        runs.append({{QStringLiteral("run_id"), id}, {QStringLiteral("duty_name"), QStringLiteral("心得副本")},
                     {QStringLiteral("result"), QStringLiteral("COMPLETED")},
                     {QStringLiteral("reflection"), QJsonObject{{QStringLiteral("text"), text}}}});
    }
    void update(const QString &id, const QString &key, const QJsonValue &value) {
        for (QJsonObject &run : runs)
            if (run.value(QStringLiteral("run_id")).toString() == id)
                run.insert(key, value);
    }
    mr::BackendReply *request(const QString &type, const QJsonObject &payload) override {
        auto *reply = new mr::BackendReply(QStringLiteral("store"), type, this);
        const QJsonObject filter = payload.value(QStringLiteral("filter")).toObject();
        QStringList ids;
        const QJsonArray runIds = filter.value(QStringLiteral("run_id")).toArray();
        for (const auto &id : runIds)
            ids.append(id.toString());
        QJsonArray matching;
        for (const QJsonObject &run : std::as_const(runs)) {
            if (run.value(QStringLiteral("soft_deleted")).toBool())
                continue;
            if (filter.value(QStringLiteral("with_reflection")).toBool()
                && run.value(QStringLiteral("reflection")).toObject().value(QStringLiteral("text")).toString().isEmpty())
                continue;
            if (filter.contains(QStringLiteral("run_id")) && !ids.contains(run.value(QStringLiteral("run_id")).toString()))
                continue;
            // text over duty, job and note, OR reflection_text over the note's body
            // (RunFilter, case-insensitive substrings).
            const QString text = filter.value(QStringLiteral("text")).toString();
            const QString body = filter.value(QStringLiteral("reflection_text")).toString();
            if (!text.isEmpty() || !body.isEmpty()) {
                const auto has = [](const QJsonValue &value, const QString &part) {
                    return !part.isEmpty() && value.toString().contains(part, Qt::CaseInsensitive);
                };
                const bool found = has(run.value(QStringLiteral("duty_name")), text)
                    || has(run.value(QStringLiteral("job_name")), text) || has(run.value(QStringLiteral("note")), text)
                    || has(run.value(QStringLiteral("reflection")).toObject().value(QStringLiteral("text")), body);
                if (!found)
                    continue;
            }
            matching.append(run);
        }
        const int page = payload.value(QStringLiteral("page")).toInt(1);
        const int size = payload.value(QStringLiteral("page_size")).toInt(10);
        QJsonArray items;
        for (int index = (page - 1) * size; index < qMin(static_cast<int>(matching.size()), page * size); ++index)
            items.append(matching.at(index));
        const int total = static_cast<int>(matching.size());
        const bool rejected = reject || !connected
            || (holdSelection && filter.contains(QStringLiteral("run_id"))
                && pendingSelections.size() == failingSelectionChunk);
        const auto complete = [reply, rejected, items, page, total] {
            if (rejected) {
                reply->fail(QStringLiteral("ERR_QUERY"), QStringLiteral("数据库暂不可读"));
                return;
            }
            reply->succeed({{QStringLiteral("items"), items}, {QStringLiteral("page_info"),
                QJsonObject{{QStringLiteral("page"), page}, {QStringLiteral("total"), total}}}});
        };
        if (holdSelection && filter.contains(QStringLiteral("run_id")))
            pendingSelections.append(complete);
        else
            QTimer::singleShot(0, reply, complete);
        return reply;
    }
};
using mrtest::findVisualItem;
}

namespace {
class LibraryThemeState : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool dark MEMBER dark NOTIFY changed)
    Q_PROPERTY(QVariantList battleJobOptions MEMBER jobs CONSTANT)
    Q_PROPERTY(QVariantList categoryOptions MEMBER categories CONSTANT)
public:
    bool dark = false;
    QVariantList jobs, categories;
Q_SIGNALS:
    void changed();
};

/// The 心得库 search page at 1100x560, as the search tests open it.
constexpr auto kSearchPageQml = R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    visible: true; width: 1100; height: 560
    ReflectionsPage { objectName: "page"; anchors.fill: parent }
})";

/// ReflectionsPage over a library, with the context the page reads. Declare the
/// library before the scene, so the engine goes first.
struct LibraryPageScene {
    LibraryThemeState theme;
    mr::Formatters formatters;
    mr::JobCatalog jobs;
    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QString errors;

    /// ForceUiStyle is set only when \a style is given.
    bool create(mr::ReflectionLibraryController &library, const QByteArray &qml, const QString &style = {})
    {
        auto *context = engine.rootContext();
        if (!style.isEmpty())
            context->setContextProperty(QStringLiteral("ForceUiStyle"), style);
        context->setContextProperty(QStringLiteral("App"), &theme);
        context->setContextProperty(QStringLiteral("Fmt"), &formatters);
        context->setContextProperty(QStringLiteral("Jobs"), &jobs);
        context->setContextProperty(QStringLiteral("Reflections"), &library);
        context->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QQmlComponent component(&engine);
        component.setData(qml, QUrl());
        root.reset(component.create());
        errors = component.errorString();
        return root != nullptr;
    }
};
} // namespace

namespace {
class ReflectionLibraryTests : public QObject
{
    Q_OBJECT
private:
    static void exerciseLibraryPaging(QQuickWindow *window, mr::ReflectionLibraryController &library,
                                      QQuickItem *select)
    {
        auto *next = findVisualItem(window->contentItem(), QStringLiteral("reflectionNextPage"));
        QVERIFY(next);
        next->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(library.runs()->page(), 2);
        QTRY_VERIFY(!library.runs()->isLoading());
        QTRY_VERIFY(!select->property("checked").toBool());
        select->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(library.selectedCount(), 2);
        auto *jump = findVisualItem(window->contentItem(), QStringLiteral("reflectionPageJump"));
        QVERIFY(jump);
        auto *number = findVisualItem(jump, QStringLiteral("pageNumberField"));
        auto *jumpButton = findVisualItem(jump, QStringLiteral("pageNumberJumpButton"));
        QVERIFY(number && jumpButton);
        const auto filterBeforeJump = library.filter();
        number->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_1);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(library.runs()->page(), 1);
        QTRY_VERIFY(!library.runs()->isLoading());
        QCOMPARE(library.selectedCount(), 2);
        QCOMPARE(library.filter(), filterBeforeJump);
        number->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_2);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          jumpButton->mapToScene(QPointF(jumpButton->width() / 2, jumpButton->height() / 2)).toPoint());
        QTRY_COMPARE(library.runs()->page(), 2);
        QTRY_VERIFY(!library.runs()->isLoading());
        QCOMPARE(library.selectedCount(), 2);
    }

    static void exerciseLibrarySharing(QQuickWindow *window, QObject *page,
                                       mr::ReflectionLibraryController &library, QueryBackend &backend)
    {
        QSignalSpy share(page, SIGNAL(shareBatchRequested(QVariant)));
        QVERIFY(share.isValid());
        auto *generate = findVisualItem(window->contentItem(), QStringLiteral("shareSelectedReflections"));
        QVERIFY(generate && generate->isEnabled());
        generate->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(share.count(), 1);
        backend.reject = true;
        library.reload();
        QVERIFY(!generate->isEnabled());
        QTRY_VERIFY(!library.runs()->loadError().isEmpty());
        QVERIFY(!generate->isEnabled());
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(share.count(), 1);
        QCOMPARE(library.selectedCount(), 2);
        backend.reject = false;
        library.reload();
        QTRY_VERIFY(generate->isEnabled());
        QTRY_VERIFY(!library.runs()->isLoading());
    }

    static void cancelLibraryFilterAndClearSelection(QQuickWindow *window, QObject *root, const mr::ReflectionLibraryController &library, QQuickItem *search, const QStringList &warnings)
    {
        search->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_N);
        QTest::keyClick(window, Qt::Key_Return);
        QObject *confirmation = root->findChild<QObject *>(QStringLiteral("reflectionFilterConfirmation"));
        QVERIFY(confirmation);
        QTRY_VERIFY(confirmation->property("visible").toBool());
        QCOMPARE(library.selectedCount(), 2);
        QVERIFY(!library.filter().contains(QStringLiteral("text")));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!confirmation->property("visible").toBool());
        QTRY_COMPARE(search->property("text").toString(), QString());
        QCOMPARE(library.selectedCount(), 2);
        auto *clear = findVisualItem(window->contentItem(), QStringLiteral("clearReflectionSelection"));
        QVERIFY(clear);
        clear->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(library.selectedCount(), 0);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
    }

private Q_SLOTS:
    void initTestCase() {
        QVERIFY(mrtest::registerSourceQml({"components", "pages"}));
        qmlRegisterUncreatableType<mr::RunListModel>("MentorRecorder", 1, 0, "RunListModel", "Provided by controller");
    }
    void independentFiltersAndPaging() {
        QueryBackend backend;
        mr::RunListModel history;
        history.setBackend(&backend);
        history.setFilter({{QStringLiteral("text"), QStringLiteral("历史筛选")}});
        QTRY_VERIFY(!history.isLoading());
        mr::ReflectionLibraryController library(&backend);
        QCOMPARE(backend.queries.size(), 1);
        library.setActive(true);
        QTRY_VERIFY(!library.runs()->isLoading());
        QVERIFY(backend.queries.last().value(QStringLiteral("filter")).toObject().value(QStringLiteral("with_reflection")).toBool());
        library.runs()->nextPage();
        QTRY_VERIFY(!library.runs()->isLoading());
        QCOMPARE(library.runs()->page(), 2);
        QCOMPARE(history.page(), 1);
        QCOMPARE(history.runAt(0).value(QStringLiteral("run_id")).toString(), QStringLiteral("page-1"));
        library.setFilter({{QStringLiteral("text"), QStringLiteral("  心得副本  ")},
            {QStringLiteral("include_deleted"), true}, {QStringLiteral("with_reflection"), false}});
        QTRY_VERIFY(!library.runs()->isLoading());
        QCOMPARE(library.runs()->page(), 1);
        const auto filter = backend.queries.last().value(QStringLiteral("filter")).toObject();
        QCOMPARE(filter.value(QStringLiteral("text")).toString(), QStringLiteral("心得副本"));
        // The same words search the reflection bodies; the history page never sends this.
        QCOMPARE(filter.value(QStringLiteral("reflection_text")).toString(), QStringLiteral("心得副本"));
        QVERIFY(filter.value(QStringLiteral("with_reflection")).toBool());
        QVERIFY(!filter.contains(QStringLiteral("include_deleted")));
        library.setFilter({{QStringLiteral("text"), QStringLiteral("   ")}});
        QTRY_VERIFY(!library.runs()->isLoading());
        const auto blank = backend.queries.last().value(QStringLiteral("filter")).toObject();
        QVERIFY(!blank.contains(QStringLiteral("text")));
        QVERIFY(!blank.contains(QStringLiteral("reflection_text")));
        history.reload();
        QTRY_VERIFY(!history.isLoading());
        QCOMPARE(backend.queries.last().value(QStringLiteral("filter")).toObject().value(QStringLiteral("text")).toString(), QStringLiteral("历史筛选"));
    }
    void dateRangeFilter() {
        QueryBackend backend;
        mr::ReflectionLibraryController library(&backend);
        library.setActive(true);
        QTRY_VERIFY(!library.runs()->isLoading());
        // Both UTC bounds and the typed local days go out; a blank endpoint is open.
        library.setFilter({{QStringLiteral("from_utc"), QStringLiteral("2026-08-31T16:00:00.000Z")},
                           {QStringLiteral("history_from_day"), QStringLiteral(" 2026-09-01 ")},
                           {QStringLiteral("to_utc"), QStringLiteral("   ")},
                           {QStringLiteral("history_to_day"), QString()}});
        QTRY_VERIFY(!library.runs()->isLoading());
        const auto dated = backend.queries.last().value(QStringLiteral("filter")).toObject();
        QCOMPARE(dated.value(QStringLiteral("from_utc")).toString(), QStringLiteral("2026-08-31T16:00:00.000Z"));
        QCOMPARE(dated.value(QStringLiteral("history_from_day")).toString(), QStringLiteral("2026-09-01"));
        QCOMPARE(dated.value(QStringLiteral("date_field")).toString(), QStringLiteral("history_date"));
        QVERIFY(!dated.contains(QStringLiteral("to_utc")));
        QVERIFY(!dated.contains(QStringLiteral("history_to_day")));
        QVERIFY(dated.value(QStringLiteral("with_reflection")).toBool());
        library.setFilter({});
        QTRY_VERIFY(!library.runs()->isLoading());
        const auto cleared = backend.queries.last().value(QStringLiteral("filter")).toObject();
        QVERIFY(!cleared.contains(QStringLiteral("from_utc")));
        QVERIFY(!cleared.contains(QStringLiteral("date_field")));
    }
    void failureIsNotAnEmptyResultAndRetryWorks() {
        QueryBackend backend;
        backend.reject = true;
        mr::ReflectionLibraryController library(&backend);
        library.setActive(true);
        QTRY_VERIFY(!library.runs()->isLoading());
        QCOMPARE(library.runs()->rowCount(), 0);
        QVERIFY(!library.runs()->loadError().isEmpty());
        backend.reject = false;
        library.reload();
        QTRY_VERIFY(!library.runs()->isLoading());
        QCOMPARE(library.runs()->total(), 31);
        QVERIFY(library.runs()->loadError().isEmpty());
    }
    void stableSelectionAcrossPagesAndFilterConfirmation() {
        QueryBackend backend;
        mr::ReflectionLibraryController library(&backend);
        QSignalSpy confirm(&library, &mr::ReflectionLibraryController::filterChangeNeedsConfirmation);
        library.setActive(true);
        QTRY_VERIFY(!library.runs()->isLoading());
        library.setPageSelected(true);
        QCOMPARE(library.selectedCount(), 1);
        QVERIFY(library.currentPageSelected());
        library.runs()->nextPage();
        QTRY_VERIFY(!library.runs()->isLoading());
        QVERIFY(!library.currentPageSelected());
        library.setPageSelected(true);
        QCOMPARE(library.selectedIds(), QStringList({QStringLiteral("page-1"), QStringLiteral("page-2")}));
        QCOMPARE(library.selectedRuns().at(0).toMap().value(QStringLiteral("reflection")).toMap()
                    .value(QStringLiteral("text")).toString(), QStringLiteral("完整心得"));
        library.runs()->previousPage();
        QTRY_VERIFY(!library.runs()->isLoading());
        QVERIFY(library.currentPageSelected());
        library.setPageSelected(false);
        QCOMPARE(library.selectedIds(), QStringList({QStringLiteral("page-2")}));
        library.setFilter({{QStringLiteral("text"), QStringLiteral("新条件")}});
        QCOMPARE(confirm.count(), 1);
        QCOMPARE(library.selectedCount(), 1);
        QVERIFY(!library.filter().contains(QStringLiteral("text")));
        library.cancelFilterChange();
        library.confirmFilterChange();
        QCOMPARE(library.selectedCount(), 1);
        QVERIFY(!library.filter().contains(QStringLiteral("text")));
        library.setFilter({{QStringLiteral("text"), QStringLiteral("新条件")}});
        library.confirmFilterChange();
        QTRY_VERIFY(!library.runs()->isLoading());
        QCOMPARE(library.selectedCount(), 0);
        QCOMPARE(library.runs()->page(), 1);
        QCOMPARE(library.filter().value(QStringLiteral("text")).toString(), QStringLiteral("新条件"));
    }
    // The search field keeps what the player typed, the trailing space included:
    // the filter the page hands over is trimmed, the field is not (review K1-4).
    void searchKeepsTheSpaceJustTyped() {
        QueryBackend backend;
        mr::ReflectionLibraryController library(&backend);
        LibraryPageScene scene;
        QVERIFY2(scene.create(library, kSearchPageQml), qPrintable(scene.errors));
        QObject *page = scene.root->findChild<QObject *>(QStringLiteral("page"));
        QObject *search = scene.root->findChild<QObject *>(QStringLiteral("reflectionSearchField"));
        QVERIFY(page && search);
        search->setProperty("text", QStringLiteral("The Aurum "));
        // What the 300 ms debounce runs.
        QVERIFY(QMetaObject::invokeMethod(page, "applyFilter"));
        QCOMPARE(library.filter().value(QStringLiteral("text")).toString(), QStringLiteral("The Aurum"));
        QCOMPARE(search->property("text").toString(), QStringLiteral("The Aurum "));
        // The field, translated-name match and body query must use the same prefix.
        const QString prefix(200, QChar(0x5fc3));
        search->setProperty("text", prefix + QLatin1Char('x'));
        QCOMPARE(search->property("text").toString(), prefix);
        QVERIFY(QMetaObject::invokeMethod(page, "applyFilter"));
        QCOMPARE(library.filter().value(QStringLiteral("text")).toString(), prefix);
        // A filter set from elsewhere is still mirrored into the field.
        library.setFilter({{QStringLiteral("text"), QStringLiteral("Vale")}});
        QCOMPARE(search->property("text").toString(), QStringLiteral("Vale"));
    }

    // A note that is only a mood's word is shown as that mood's label in the
    // interface language ("Rough" for 糟心). Searching the label on screen finds
    // it: the page asks for the stored word, as name_exact does for names (RV6-3).
    void searchingTheShownMoodLabelFindsTheStoredWord() {
        QTranslator english;
        QVERIFY(english.load(QStringLiteral(":/i18n/mentor_recorder_en.qm")));
        QCoreApplication::installTranslator(&english);
        const auto removeTranslator = qScopeGuard([&english] { QCoreApplication::removeTranslator(&english); });
        StoreBackend backend;
        backend.add(QStringLiteral("rough"), QString::fromUtf8("糟心"));
        backend.add(QStringLiteral("smooth"), QString::fromUtf8("顺利"));
        backend.add(QStringLiteral("other"), QStringLiteral("held the boss well"));
        mr::ReflectionLibraryController library(&backend);
        LibraryPageScene scene;
        QVERIFY2(scene.create(library, kSearchPageQml), qPrintable(scene.errors));
        QObject *page = scene.root->findChild<QObject *>(QStringLiteral("page"));
        QObject *search = scene.root->findChild<QObject *>(QStringLiteral("reflectionSearchField"));
        QVERIFY(page && search);
        library.setActive(true);
        QTRY_COMPARE(library.runs()->total(), 3);
        search->setProperty("text", QStringLiteral("rough"));
        QVERIFY(QMetaObject::invokeMethod(page, "applyFilter"));
        // The typed words still look in duty, job and note; the body is asked for the stored word.
        QCOMPARE(library.filter().value(QStringLiteral("text")).toString(), QStringLiteral("rough"));
        QCOMPARE(library.filter().value(QStringLiteral("reflection_text")).toString(), QString::fromUtf8("糟心"));
        QTRY_COMPARE(library.runs()->total(), 1);
        QCOMPARE(library.runs()->runAt(0).value(QStringLiteral("run_id")).toString(), QStringLiteral("rough"));
        // Any other words go to the body as typed.
        search->setProperty("text", QStringLiteral("boss"));
        QVERIFY(QMetaObject::invokeMethod(page, "applyFilter"));
        QCOMPARE(library.filter().value(QStringLiteral("reflection_text")).toString(), QStringLiteral("boss"));
        QTRY_COMPARE(library.runs()->runAt(0).value(QStringLiteral("run_id")).toString(), QStringLiteral("other"));
        QCOMPARE(library.runs()->total(), 1);
    }

    // A half-picked mouse range and a range typed the wrong way round are not queried: the
    // list keeps its last answer, the field turns red, and no 「清空选择后再应用新筛选？」 asks
    // about a filter the player has not finished, as on the history page (review 2026-12-14, #11).
    void unfinishedOrInvertedDateRangeKeepsTheAppliedFilter() {
        QueryBackend backend;
        mr::ReflectionLibraryController library(&backend);
        LibraryPageScene scene;
        QVERIFY2(scene.create(library, kSearchPageQml), qPrintable(scene.errors));
        QObject *page = scene.root->findChild<QObject *>(QStringLiteral("page"));
        QObject *range = scene.root->findChild<QObject *>(QStringLiteral("reflectionDateRange"));
        QVERIFY(page && range);
        library.setActive(true);
        QTRY_VERIFY(!library.runs()->isLoading());
        range->setProperty("startText", QStringLiteral("2026-09-01"));
        range->setProperty("endText", QStringLiteral("2026-09-10"));
        QVERIFY(QMetaObject::invokeMethod(page, "applyFilter"));
        QCOMPARE(library.filter().value(QStringLiteral("history_from_day")).toString(), QStringLiteral("2026-09-01"));
        QCOMPARE(library.filter().value(QStringLiteral("history_to_day")).toString(), QStringLiteral("2026-09-10"));
        QTRY_VERIFY(!library.runs()->isLoading());
        const QVariantMap applied = library.filter();

        // The first day of a new mouse range: nothing is sent until the second.
        range->setProperty("selectionPending", true);
        range->setProperty("startText", QStringLiteral("2026-09-20"));
        range->setProperty("endText", QString());
        QVERIFY(QMetaObject::invokeMethod(page, "applyFilter"));
        QCOMPARE(library.filter(), applied);

        // With a selection, an inverted range asks nothing either: it is not a filter yet.
        range->setProperty("selectionPending", false);
        range->setProperty("startText", QStringLiteral("2026-09-01"));
        range->setProperty("endText", QStringLiteral("2026-09-10"));
        QVERIFY(range->property("valid").toBool());
        library.setPageSelected(true);
        QCOMPARE(library.selectedCount(), 1);
        QSignalSpy confirm(&library, &mr::ReflectionLibraryController::filterChangeNeedsConfirmation);
        range->setProperty("startText", QStringLiteral("2026-09-20"));
        QVERIFY(!range->property("valid").toBool());
        QVERIFY(QMetaObject::invokeMethod(page, "applyFilter"));
        QCOMPARE(confirm.count(), 0);
        QCOMPARE(library.filter(), applied);
        // Nor does the debounce the edits started.
        QTest::qWait(400);
        QCOMPARE(confirm.count(), 0);
        QCOMPARE(library.filter(), applied);
    }

    // 「导入记录 · 待补充」 follows the history page's rule: an imported record without
    // import_metadata (an older Collector) is judged by its result and times, so the two pages
    // mark the same records (review 2026-12-14, maintainability A).
    void importedRecordsAwaitingDetailsAreMarkedAsInHistory() {
        StoreBackend backend;
        backend.add(QStringLiteral("legacy"), QStringLiteral("旧导入"));
        backend.update(QStringLiteral("legacy"), QStringLiteral("source"), QStringLiteral("IMPORT"));
        backend.update(QStringLiteral("legacy"), QStringLiteral("result"), QStringLiteral("UNKNOWN"));
        backend.add(QStringLiteral("incomplete"), QStringLiteral("缺时间"));
        backend.update(QStringLiteral("incomplete"), QStringLiteral("source"), QStringLiteral("IMPORT"));
        backend.update(QStringLiteral("incomplete"), QStringLiteral("import_metadata"),
                       QJsonObject{{QStringLiteral("incomplete"), true}});
        backend.add(QStringLiteral("complete"), QStringLiteral("已补全"));
        backend.update(QStringLiteral("complete"), QStringLiteral("source"), QStringLiteral("IMPORT"));
        backend.update(QStringLiteral("complete"), QStringLiteral("import_metadata"),
                       QJsonObject{{QStringLiteral("incomplete"), false}});
        backend.add(QStringLiteral("recorded"), QStringLiteral("自动记录"));
        backend.update(QStringLiteral("recorded"), QStringLiteral("source"), QStringLiteral("AUTO_NETWORK"));
        mr::ReflectionLibraryController library(&backend);
        LibraryPageScene scene;
        QVERIFY2(scene.create(library, kSearchPageQml), qPrintable(scene.errors));
        auto *window = qobject_cast<QQuickWindow *>(scene.root.get());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        library.setActive(true);
        QTRY_COMPARE(library.runs()->total(), 4);
        // One line per entry: the legacy import and the one its metadata calls incomplete.
        const auto marked = [window] {
            int count = 0;
            const auto visit = [&count](auto &&self, QQuickItem *item) -> void {
                if (item->objectName() == QLatin1String("reflectionImportIncomplete") && item->isVisible())
                    ++count;
                const auto children = item->childItems();
                for (auto *child : children)
                    self(self, child);
            };
            visit(visit, window->contentItem());
            return count;
        };
        QTRY_COMPARE(marked(), 2);
        QTest::qWait(50);
        QCOMPARE(marked(), 2);
    }

    void realLibraryKeyboardSelectionAndFilterCancel_data() {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<bool>("dark");
        QTest::addColumn<QString>("style");
        QTest::newRow("classic-small-light") << QSize(720, 560) << false << QStringLiteral("classic");
        QTest::newRow("classic-large-dark") << QSize(1100, 900) << true << QStringLiteral("classic");
        QTest::newRow("harendotes-small-light") << QSize(720, 560) << false << QStringLiteral("harendotes");
        QTest::newRow("harendotes-large-dark") << QSize(1100, 900) << true << QStringLiteral("harendotes");
    }
    void realLibraryKeyboardSelectionAndFilterCancel() {
        QFETCH(QSize, size);
        QFETCH(bool, dark);
        QFETCH(QString, style);
        QueryBackend backend;
        mr::ReflectionLibraryController library(&backend);
        QStringList warnings;
        LibraryPageScene scene;
        scene.theme.dark = dark;
        connect(&scene.engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const auto &error : errors) warnings.append(error.toString());
        });
        QVERIFY2(scene.create(library, R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    visible: true; width: 720; height: 560
    color: Theme.contentBackground
    ReflectionsPage { objectName: "page"; anchors.fill: parent; anchors.margins: 24 }
})", style), qPrintable(scene.errors));
        auto *window = qobject_cast<QQuickWindow *>(scene.root.get());
        window->resize(size);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        library.setActive(true);
        QTRY_VERIFY(!library.runs()->isLoading());
        auto *select = findVisualItem(window->contentItem(), QStringLiteral("selectCurrentReflectionPage"));
        QVERIFY(select);
        auto *toolbar = findVisualItem(window->contentItem(), QStringLiteral("reflectionToolbar"));
        QVERIFY(toolbar);
        auto *search = findVisualItem(window->contentItem(), QStringLiteral("reflectionSearchField"));
        QVERIFY(search);
        QCOMPARE(select->parentItem(), toolbar);
        QCOMPARE(select->property("text").toString(), QString());
        QVERIFY(!findVisualItem(window->contentItem(), QStringLiteral("reflectionSelectionHeader")));
        QVERIFY(!findVisualItem(window->contentItem(), QStringLiteral("reflectionSelectionHint")));
        QTRY_VERIFY(qAbs(select->mapToScene(QPointF(0, select->height() / 2)).y()
                          - search->mapToScene(QPointF(0, search->height() / 2)).y()) < 1);
        QCOMPARE(select->x(), qreal(0));
        QVERIFY(select->x() + select->width() <= search->x());
        // 宽窗口所有操作同排，窄窗口完整控件换行且不越过工具栏边界。
        const auto controls = toolbar->childItems();
        for (auto *control : controls) {
            QVERIFY(control->x() >= 0);
            QVERIFY(control->x() + control->width() <= toolbar->width() + 1);
            if (size.width() >= 1100)
                QCOMPARE(control->y(), qreal(0));
        }
        QObject *page = scene.root->findChild<QObject *>(QStringLiteral("page"));
        QSignalSpy detail(page, SIGNAL(openRunRequested(QVariant)));
        QVERIFY(detail.isValid());
        select->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(search->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Backtab);
        QTRY_VERIFY(select->hasActiveFocus());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          select->mapToScene(QPointF(select->width() / 2, select->height() / 2)).toPoint());
        QTRY_COMPARE(library.selectedCount(), 1);
        QVERIFY(select->property("checked").toBool());
        QCOMPARE(detail.count(), 0);
        select->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(library.selectedCount(), 0);
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(library.selectedCount(), 1);
        exerciseLibraryPaging(window, library, select);
        QVERIFY(!QTest::currentTestFailed());
        exerciseLibrarySharing(window, page, library, backend);
        QVERIFY(!QTest::currentTestFailed());
        const QString evidence = qEnvironmentVariable("MR_REFLECTION_SHARE_SCREENSHOT_DIR");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            QTest::qWait(80);
            QVERIFY(window->grabWindow().save(QDir(evidence).filePath(QStringLiteral("library-%1-%2-%3.png")
                .arg(style, dark ? QStringLiteral("dark") : QStringLiteral("light"))
                .arg(size.width()))));
        }
        cancelLibraryFilterAndClearSelection(window, scene.root.get(), library, search, warnings);
        QVERIFY(!QTest::currentTestFailed());
    }
    // 审查 I4-1：勾选保存的是记录的副本。心得被清空、记录被删除，或在别的页上改过
    // 心得之后，勾选必须跟着记录走：删掉的不再交给「生成分享图片」，改过的用新文字；
    // 读取失败时什么也不动。
    void selectionFollowsTheRecordsItWasTakenFrom() {
        StoreBackend backend;
        backend.add(QStringLiteral("a"), QStringLiteral("甲的心得"));
        backend.add(QStringLiteral("b"), QStringLiteral("乙的心得"));
        backend.add(QStringLiteral("c"), QStringLiteral("丙的心得"));
        backend.add(QStringLiteral("d"), QStringLiteral("丁的心得"));
        mr::ReflectionLibraryController library(&backend);
        library.runs()->setPageSize(1);
        library.setActive(true);
        QTRY_VERIFY(!library.runs()->isLoading());
        for (int page = 1; page <= 3; ++page) {
            QTRY_COMPARE(library.runs()->page(), page);
            QTRY_VERIFY(!library.runs()->isLoading());
            library.setPageSelected(true);
            if (page < 3)
                library.runs()->nextPage();
        }
        QCOMPARE(library.selectedIds(), QStringList({QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}));

        // 甲's reflection cleared, 乙's edited while it sits on another page, 丙's run
        // deleted in a batch - which only says "re-query".
        backend.update(QStringLiteral("a"), QStringLiteral("reflection"), QJsonObject{{QStringLiteral("text"), QString()}});
        backend.update(QStringLiteral("b"), QStringLiteral("reflection"),
                       QJsonObject{{QStringLiteral("text"), QStringLiteral("乙改过的心得")}});
        backend.update(QStringLiteral("c"), QStringLiteral("soft_deleted"), true);
        Q_EMIT backend.liveEvent({{QStringLiteral("kind"), QStringLiteral("stats_invalidated")}});
        QTRY_COMPARE(library.selectedIds(), QStringList({QStringLiteral("b")}));
        QTRY_VERIFY(!library.runs()->isLoading());
        QVERIFY(library.runs()->runAt(0).value(QStringLiteral("run_id")).toString() != QStringLiteral("b"));
        QCOMPARE(library.selectedCount(), 1);
        QTRY_COMPARE(library.selectedRuns().at(0).toMap().value(QStringLiteral("reflection")).toMap()
                         .value(QStringLiteral("text")).toString(), QStringLiteral("乙改过的心得"));

        // A failed read is not a deletion.
        backend.reject = true;
        backend.update(QStringLiteral("b"), QStringLiteral("soft_deleted"), true);
        Q_EMIT backend.liveEvent({{QStringLiteral("kind"), QStringLiteral("run_updated")}});
        QTRY_VERIFY(!library.runs()->loadError().isEmpty());
        QTest::qWait(50);
        QCOMPARE(library.selectedIds(), QStringList({QStringLiteral("b")}));
    }
    void selectionSharingWaitsForEveryRefreshChunk() {
        StoreBackend backend;
        for (int i = 0; i < 201; ++i)
            backend.add(QString::number(i), QStringLiteral("旧心得"));
        mr::ReflectionLibraryController library(&backend);
        library.setActive(true);
        QTRY_VERIFY(!library.runs()->isLoading());
        for (const auto &run : std::as_const(backend.runs))
            library.toggleSelected(run.toVariantMap());
        QCOMPARE(library.selectedRuns().size(), 201);
        backend.update(QStringLiteral("0"), QStringLiteral("reflection"),
                       QJsonObject{{QStringLiteral("text"), QStringLiteral("新心得")}});
        backend.holdSelection = true;
        library.reload();
        QCOMPARE(backend.pendingSelections.size(), 2);
        QCOMPARE(library.selectedCount(), 201);
        QVERIFY(library.selectedRuns().isEmpty());
        QVERIFY(!library.property("canShareSelection").toBool());
        backend.completeSelection(1);
        QVERIFY(library.selectedRuns().isEmpty());
        backend.completeSelection();
        QVERIFY(library.property("canShareSelection").toBool());
        QCOMPARE(library.selectedRuns().size(), 201);
        QCOMPARE(library.selectedRuns().constFirst().toMap().value(QStringLiteral("reflection")).toMap()
                     .value(QStringLiteral("text")).toString(), QStringLiteral("新心得"));
        backend.failingSelectionChunk = 0;
        library.reload();
        backend.completeSelection();
        backend.completeSelection();
        QCOMPARE(library.selectedCount(), 201);
        QVERIFY(library.selectedRuns().isEmpty());
        backend.failingSelectionChunk = -1;
        library.reload();
        backend.completeSelection();
        QVERIFY(library.selectedRuns().isEmpty());
        backend.completeSelection();
        QVERIFY(library.property("canShareSelection").toBool());
    }
    void newSelectionDuringRefreshRequeriesOncePerPage() {
        StoreBackend backend;
        for (int i = 0; i < 10; ++i)
            backend.add(QString::number(i), QStringLiteral("旧心得"));
        mr::ReflectionLibraryController library(&backend);
        library.setActive(true);
        QTRY_VERIFY(!library.runs()->isLoading());
        library.toggleSelected(library.runs()->runAt(0));
        backend.holdSelection = true;
        library.reload();
        QTRY_VERIFY(!library.runs()->isLoading());
        backend.update(QStringLiteral("0"), QStringLiteral("reflection"),
                       QJsonObject{{QStringLiteral("text"), QStringLiteral("新心得")}});
        library.setPageSelected(true);
        QCOMPARE(backend.pendingSelections.size(), 2); // one old batch, one new page selection
        QCOMPARE(library.selectedCount(), 10);
        backend.completeSelection();
        QVERIFY(library.selectedRuns().isEmpty());
        backend.completeSelection();
        QCOMPARE(library.selectedRuns().size(), 10);
        QCOMPARE(library.selectedRuns().constFirst().toMap().value(QStringLiteral("reflection")).toMap()
                     .value(QStringLiteral("text")).toString(), QStringLiteral("新心得"));
    }
    void selectionFailureAndDisconnectKeepIdsButBlockSharing() {
        StoreBackend backend;
        backend.add(QStringLiteral("a"), QStringLiteral("心得"));
        mr::ReflectionLibraryController library(&backend);
        library.setActive(true);
        QTRY_VERIFY(!library.runs()->isLoading());
        library.setPageSelected(true);
        backend.holdSelection = true;
        backend.reject = true;
        library.reload();
        backend.completeSelection();
        QCOMPARE(library.selectedIds(), QStringList{QStringLiteral("a")});
        QVERIFY(library.selectedRuns().isEmpty());
        backend.reject = false;
        library.reload();
        backend.completeSelection();
        QVERIFY(library.property("canShareSelection").toBool());
        library.reload();
        backend.setConnected(false);
        while (!backend.pendingSelections.isEmpty())
            backend.completeSelection();
        QCOMPARE(library.selectedCount(), 1);
        QVERIFY(library.selectedRuns().isEmpty());
        backend.setConnected(true);
        backend.completeSelection();
        QVERIFY(library.property("canShareSelection").toBool());
        library.setActive(false);
        Q_EMIT backend.liveEvent({{QStringLiteral("kind"), QStringLiteral("run_updated")}});
        QVERIFY(library.selectedRuns().isEmpty());
        library.setActive(true);
        backend.completeSelection();
        QVERIFY(library.property("canShareSelection").toBool());
    }
    void clearingAndReselectingRejectsOlderSelectionReplies() {
        StoreBackend backend;
        backend.add(QStringLiteral("a"), QStringLiteral("旧心得"));
        mr::ReflectionLibraryController library(&backend);
        library.setActive(true);
        QTRY_VERIFY(!library.runs()->isLoading());
        library.setPageSelected(true);
        backend.holdSelection = true;
        library.reload();
        library.clearSelection();
        QVERIFY(library.selectedRuns().isEmpty());
        backend.update(QStringLiteral("a"), QStringLiteral("reflection"),
                       QJsonObject{{QStringLiteral("text"), QStringLiteral("新心得")}});
        library.toggleSelected(backend.runs.first().toVariantMap());
        library.reload();
        // The newest generation finishes first; old snapshots must not overwrite it.
        backend.completeSelection(backend.pendingSelections.size() - 1);
        QVERIFY(library.property("canShareSelection").toBool());
        while (!backend.pendingSelections.isEmpty())
            backend.completeSelection();
        QTRY_VERIFY(!library.runs()->isLoading());
        QCOMPARE(library.selectedRuns().constFirst().toMap().value(QStringLiteral("reflection")).toMap()
                     .value(QStringLiteral("text")).toString(), QStringLiteral("新心得"));
        library.clearSelection();
        QVERIFY(!library.property("canShareSelection").toBool());
    }
    void inactiveRefreshAndBackendLifetime() {
        auto *backend = new QueryBackend;
        mr::ReflectionLibraryController library(backend);
        library.setActive(true);
        QTRY_VERIFY(!library.runs()->isLoading());
        library.runs()->nextPage();
        QTRY_VERIFY(!library.runs()->isLoading());
        library.setActive(false);
        const qsizetype before = backend->queries.size();
        Q_EMIT backend->liveEvent({{QStringLiteral("kind"), QStringLiteral("run_updated")}});
        QCOMPARE(backend->queries.size(), before);
        library.setActive(true);
        QTRY_VERIFY(!library.runs()->isLoading());
        QCOMPARE(backend->queries.size(), before + 1);
        QCOMPARE(library.runs()->page(), 2);
        delete backend;
        library.reload();
        library.runs()->reload();
        QVERIFY(!library.runs()->isLoading());
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ReflectionLibrary) {
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
#ifdef Q_OS_WIN
    // offscreen 平台不枚举系统字体；测试截图显式注册中文字体，生产字体配置保持不变。
    const QDir windowsDir(qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows")));
    QStringList cjkFamilies;
    for (const char *file : {"Fonts/msyh.ttc", "Fonts/simhei.ttf", "Fonts/simsun.ttc"}) {
        const int id = QFontDatabase::addApplicationFont(windowsDir.filePath(QString::fromLatin1(file)));
        if (id >= 0)
            cjkFamilies.append(QFontDatabase::applicationFontFamilies(id));
    }
    if (cjkFamilies.isEmpty()) {
        qCritical("Cannot load a system CJK font for UI screenshot verification.");
        return 6;
    }
    QFont font = QGuiApplication::font();
    font.setFamilies(cjkFamilies);
    QGuiApplication::setFont(font);
    QFont::insertSubstitutions(QStringLiteral("Noto Serif SC"), {QStringLiteral("SimSun")});
#endif
    ReflectionLibraryTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "ReflectionLibraryTests.moc"
