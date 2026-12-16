#pragma once

// The scripted shell the Main.qml dialog suites (ShellDialog, ReleaseNotesDialog,
// BaselineGuide) drive: a scripted backend, the shipping window and refusal helpers.

#include "CollectorRefusalTestSupport.h"
#include "TestFonts.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "ReleaseNotesController.h"
#include "LanguageManager.h"
#include "Formatters.h"
#include "IBackend.h"
#include "JobCatalog.h"
#include "RoleCatalog.h"
#include "RunFormValidator.h"

#include <QDateTime>
#include <QDir>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <functional>
#include <memory>
#include <utility>

namespace {

/// Reads finish on the next turn of the event loop; the message types in
/// `holdTypes` wait until the test settles them, so "late" is reproducible.
class ShellBackend final : public mr::IBackend
{
public:
    struct Call {
        QString type;
        QJsonObject payload;
        QString requestId;
        QPointer<mr::BackendReply> reply;
    };

    QString backendName() const override { return QStringLiteral("mock"); }
    bool isConnected() const override { return connected; }

    /// Drops or restores the pipe the way IpcClient reports it.
    void setConnected(bool value)
    {
        connected = value;
        Q_EMIT connectionChanged();
    }

    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        return requestWithId(type, payload, QString());
    }

    mr::BackendReply *requestWithId(const QString &type, const QJsonObject &payload,
                                    const QString &requestId) override
    {
        auto *reply = new mr::BackendReply(QString::number(++serial), type, this);
        // As IpcBackend does: the caller's id, or a fresh one.
        const QString id = requestId.isEmpty() ? QUuid::createUuid().toString(QUuid::WithoutBraces)
                                               : requestId;
        calls.append({.type=type, .payload=payload, .requestId=id, .reply=reply});
        if (unsentTypes.contains(type)) {
            // As IpcClient does with a pipe that is down: refused inside the call,
            // before anything is written.
            reply->failUnsent(QStringLiteral("ERR_INTERNAL"), QString::fromUtf8("后台服务尚未连接。"));
            return reply;
        }
        if (holdTypes.contains(type))
            return reply;
        const QJsonObject answer = answers.value(type);
        QTimer::singleShot(0, reply, [reply, answer] { reply->succeed(answer); });
        return reply;
    }

    QList<Call> callsOf(const QString &type) const
    {
        QList<Call> out;
        for (const Call &call : calls) {
            if (call.type == type)
                out.append(call);
        }
        return out;
    }

    /// The oldest unanswered call of \a type.
    mr::BackendReply *held(const QString &type) const
    {
        for (const Call &call : calls) {
            if (call.type == type && call.reply && !call.reply->isFinished())
                return call.reply.data();
        }
        return nullptr;
    }

    QStringList holdTypes;
    /// Message types refused the way IpcClient refuses a request it never sent.
    QStringList unsentTypes;
    QHash<QString, QJsonObject> answers;
    QList<Call> calls;
    int serial = 0;
    bool connected = true;
};

using mrtest::findVisualItem;

void collectVisibleText(QQuickItem *item, QStringList &texts)
{
    if (!item || !item->isVisible())
        return;
    const QVariant text = item->property("text");
    if (text.isValid() && !text.toString().isEmpty())
        texts.append(text.toString());
    const auto children = item->childItems();
    for (QQuickItem *child : children)
        collectVisibleText(child, texts);
}

QJsonObject dashboard(int goal, int baseline)
{
    return {{QStringLiteral("goal_count"), goal},
            {QStringLiteral("baseline_completed_count"), baseline},
            {QStringLiteral("achievement_progress"), baseline},
            {QStringLiteral("remaining"), qMax(0, goal - baseline)}};
}

QVariantMap selectedRun(const QString &id)
{
    return {{QStringLiteral("run_id"), id},
            {QStringLiteral("revision"), 3},
            {QStringLiteral("duty_name"), QString::fromUtf8("水晶塔")},
            {QStringLiteral("result"), QStringLiteral("COMPLETED")},
            {QStringLiteral("pending_review"), true}};
}

/// The shipping window, onboarding suppressed, on a scripted backend, with a desktop.ini of
/// its own that starts as a new user's.
struct Shell {
    QTemporaryDir directory;
    mr::AppSettings settings{directory.filePath(QStringLiteral("desktop.ini")), nullptr};
    ShellBackend backend;
    std::unique_ptr<mr::AppController> controller;
    mr::Formatters formatters;
    mr::JobCatalog jobs;
    mr::RoleCatalog roles;
    mr::RunFormValidator validator;
    std::unique_ptr<QQmlEngine> engine;
    std::unique_ptr<QObject> root;
    QString errors;
    /// Start the way the program starts for a new user: the controller reads
    /// `settings` and nothing suppresses what a first start shows.
    bool firstStart = false;
    mr::ReleaseNotesController *releaseNotes = nullptr;
    bool suppressReleaseNotes = false;
    bool enableLanguage = false;
    std::unique_ptr<mr::LanguageManager> language;

    ~Shell()
    {
        root.reset();
        engine.reset();
        controller.reset();
    }

    void reportDatabase()
    {
        backend.answers[QStringLiteral("GetStatus")].insert(QStringLiteral("database_path"),
                                                            directory.filePath(QStringLiteral("records.sqlite")));
    }

    bool create()
    {
        if (!backend.answers.contains(QStringLiteral("GetDashboardStats")))
            backend.answers.insert(QStringLiteral("GetDashboardStats"), dashboard(2000, 0));
        controller = std::make_unique<mr::AppController>(&backend, firstStart ? &settings : nullptr);
        engine = std::make_unique<QQmlEngine>();
        QQmlContext *context = engine->rootContext();
        context->setContextProperty(QStringLiteral("App"), controller.get());
        context->setContextProperty(QStringLiteral("Fmt"), &formatters);
        context->setContextProperty(QStringLiteral("Jobs"), &jobs);
        context->setContextProperty(QStringLiteral("Roles"), &roles);
        context->setContextProperty(QStringLiteral("RunForm"), &validator);
        context->setContextProperty(QStringLiteral("Settings"), &settings);
        if (enableLanguage) {
            language = std::make_unique<mr::LanguageManager>(&settings);
            language->initialize(QStringLiteral("zh-CN"));
            language->attachEngine(engine.get());
            context->setContextProperty(QStringLiteral("Lang"), language.get());
        }
        if (releaseNotes)
            context->setContextProperty(QStringLiteral("ReleaseNotes"), releaseNotes);
        context->setContextProperty(QStringLiteral("SuppressReleaseNotes"), suppressReleaseNotes);
        context->setContextProperty(QStringLiteral("SuppressOnboarding"), !firstStart);
        context->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QQmlComponent component(engine.get(), QUrl::fromLocalFile(
            QString::fromUtf8(MR_DESKTOP_QML_DIR) + QStringLiteral("/Main.qml")));
        root.reset(component.create());
        const auto componentErrors = component.errors();
        for (const auto &error : componentErrors)
            errors += error.toString() + QLatin1Char('\n');
        return root != nullptr;
    }

    QQuickWindow *window() const { return qobject_cast<QQuickWindow *>(root.get()); }
    QObject *named(const QString &name) const { return root->findChild<QObject *>(name); }
    /// 设置, at its tab \a id ("goal", "about", ...).
    bool openSettingsTab(const QString &id) const
    {
        controller->navigate(5);
        QQuickItem *tab = item(QStringLiteral("settingsTab_") + id);
        return tab && QMetaObject::invokeMethod(tab, "clicked");
    }
    /// Popups and Repeater delegates live in the visual tree only; the popups'
    /// overlay is a child of the window's root item.
    QQuickItem *item(const QString &name) const
    {
        if (auto *visible = mrtest::findShownVisualItem(window()->contentItem(), name))
            return visible;
        return findVisualItem(window()->contentItem(), name);
    }
    bool manualWorkspaceActive(QObject *editor) const
    {
        auto *page = item(QStringLiteral("recordWorkspacePage"));
        auto *body = item(QStringLiteral("manualRecordPageContent"));
        return editor->property("inlineActive").toBool()
            && !editor->property("visible").toBool() && controller->currentPage() == 8
            && page && page->isVisible() && body && body->isVisible();
    }
    /// The visible item whose `text` is \a text (a button the shell names only in words).
    QQuickItem *itemWithText(const QString &text) const
    {
        std::function<QQuickItem *(QQuickItem *)> walk = [&](QQuickItem *at) -> QQuickItem * {
            if (!at || !at->isVisible())
                return nullptr;
            if (at->property("text").toString() == text)
                return at;
            const auto children = at->childItems();
            for (QQuickItem *child : children) {
                if (QQuickItem *found = walk(child))
                    return found;
            }
            return nullptr;
        };
        return walk(window()->contentItem());
    }
    bool call(const char *function, const QVariant &argument = QVariant()) const
    {
        if (!argument.isValid())
            return QMetaObject::invokeMethod(root.get(), function);
        return QMetaObject::invokeMethod(root.get(), function, Q_ARG(QVariant, argument));
    }
    bool click(const QString &name) const
    {
        if (!QTest::qWaitForWindowExposed(window()))
            return false;
        // Let a popup that just opened finish its layout first.
        QTest::qWait(50);
        QQuickItem *button = item(name);
        if (!button || !button->isVisible() || !button->isEnabled())
            return false;
        const QPointF centre = button->mapToScene(QPointF(button->width() / 2, button->height() / 2));
        QTest::mouseClick(window(), Qt::LeftButton, Qt::NoModifier, centre.toPoint());
        return true;
    }
    QStringList visibleTexts() const
    {
        QStringList texts;
        collectVisibleText(window()->contentItem(), texts);
        return texts;
    }
};

/// The release notes dialog of a created \a shell listing \a entries (a stand-in for
/// presentation.json) while it acknowledges through \a notes. The dialog gets \a notes back
/// when this goes, before the stand-in does.
struct NotesPresentation {
    std::unique_ptr<QObject> proxy;
    QPointer<QObject> dialog;
    mr::ReleaseNotesController *notes = nullptr;
    /// Empty when the dialog shows the stand-in.
    QString error;

    NotesPresentation(const Shell &shell, mr::ReleaseNotesController &source, const QVariantList &entries)
        : dialog(shell.named(QStringLiteral("releaseNotesDialog"))), notes(&source)
    {
        QQmlComponent presentation(shell.engine.get());
        presentation.setData(R"(import QtQml
            QtObject {
                required property var source
                required property var entries
                readonly property string version: source.version
                readonly property bool prerelease: source.prerelease
                readonly property var counts: source.counts
                function acknowledge() { source.acknowledge() }
            })", QUrl());
        proxy.reset(presentation.createWithInitialProperties({
            {QStringLiteral("source"), QVariant::fromValue(&source)},
            {QStringLiteral("entries"), entries}}));
        if (!proxy)
            error = presentation.errorString();
        else if (!dialog)
            error = QStringLiteral("The shell has no release notes dialog.");
        else if (!dialog->setProperty("notesController", QVariant::fromValue(proxy.get())))
            error = QStringLiteral("The release notes dialog took no notesController.");
    }
    ~NotesPresentation()
    {
        if (dialog)
            dialog->setProperty("notesController", QVariant::fromValue(notes));
    }
    Q_DISABLE_COPY_MOVE(NotesPresentation)
};

/// One refusal, as the place that explains it receives it.
struct Refusal {
    const char *place;
    const char *code;
    const char *sentence;
};

/// Every place that explains a refusal, and the refusal each one gets below: the Collector's
/// sentence, or the form's own check.
const Refusal kRefusals[] = {
    {.place="reason", .code="ERR_REVISION_CONFLICT", .sentence="该记录已被修改，请刷新后重试。"},
    {.place="wizardCheck", .code="ERR_REASON_REQUIRED", .sentence="请先填写新增原因，再保存。"},
    {.place="wizard", .code="ERR_TIME_ORDER", .sentence="匹配时间不能晚于进入副本的时间。"},
    {.place="guide", .code="ERR_BAD_REQUEST", .sentence="基数必须是大于等于 0 的整数。"},
    {.place="cardCheck", .code="ERR_REASON_REQUIRED", .sentence="请填写「修改原因」后再点「保存」。"},
    {.place="card", .code="ERR_DB_BUSY", .sentence="本地数据库正忙，请稍后重试。"},
    {.place="result", .code="ERR_NOT_FOUND", .sentence="找不到该记录，请刷新列表后重试。"},
    {.place="note", .code="ERR_DB_BUSY", .sentence="本地数据库正忙，笔记没有保存。"},
};

QString refusalSentence(const char *place)
{
    for (const Refusal &refusal : kRefusals) {
        if (qstrcmp(refusal.place, place) == 0)
            return QString::fromUtf8(refusal.sentence);
    }
    return {};
}

/// Refuses the unanswered request of \a type the way \a place expects; false when none is out.
bool refuse(ShellBackend &backend, const QString &type, const char *place)
{
    mr::BackendReply *reply = backend.held(type);
    if (!reply)
        return false;
    const auto *const refusal = std::ranges::find_if(kRefusals, [place](const Refusal &candidate) {
        return qstrcmp(candidate.place, place) == 0;
    });
    if (refusal == std::ranges::end(kRefusals))
        return false;
    reply->fail(QString::fromLatin1(refusal->code), QString::fromUtf8(refusal->sentence));
    return true;
}

void refuseRecordChanges(Shell &shell, QHash<QString, QString> &shown)
{
    // 原因: a 软删除 the Collector refuses.
    shell.controller->selectRun(selectedRun(QStringLiteral("run-a")));
    QVERIFY(shell.call("openReasonDialog", QStringLiteral("delete")));
    auto *reason = shell.named(QStringLiteral("reasonDialog"));
    QVERIFY(reason);
    QTRY_VERIFY(reason->property("visible").toBool());
    shell.item(QStringLiteral("reasonField"))->setProperty("text", QString::fromUtf8("重复记录"));
    QVERIFY(shell.click(QStringLiteral("reasonConfirmButton")));
    QVERIFY(refuse(shell.backend, QStringLiteral("SoftDeleteRun"), "reason"));
    QTRY_VERIFY(!shell.root->property("reasonSubmitting").toBool());
    shown.insert(QStringLiteral("reason"), shell.root->property("reasonDialogError").toString());
    QVERIFY(QMetaObject::invokeMethod(reason, "close"));
    QTRY_VERIFY(!reason->property("visible").toBool());

    // 新增遗漏记录: refused by its own check, then by the Collector.
    auto *wizard = shell.named(QStringLiteral("editRunDialog"));
    QVERIFY(wizard);
    QVERIFY(shell.call("openCreateDialog"));
    QTRY_VERIFY(shell.manualWorkspaceActive(wizard));
    wizard->setProperty("matchedTime", QStringLiteral("20:00:00"));
    wizard->setProperty("enteredTime", QStringLiteral("20:01:00"));
    wizard->setProperty("endedTime", QStringLiteral("20:20:00"));
    wizard->setProperty("reasonText", QString());
    QVERIFY(QMetaObject::invokeMethod(wizard, "submit"));
    QCOMPARE(wizard->property("errorCode").toString(), QStringLiteral("ERR_REASON_REQUIRED"));
    shown.insert(QStringLiteral("wizardCheck"), wizard->property("errorText").toString());
    wizard->setProperty("reasonText", QString::fromUtf8("补录"));
    QVERIFY(QMetaObject::invokeMethod(wizard, "submit"));
    QCOMPARE(shell.backend.callsOf(QStringLiteral("CreateManualRun")).size(), 1);
    QVERIFY(refuse(shell.backend, QStringLiteral("CreateManualRun"), "wizard"));
    QTRY_VERIFY(!wizard->property("submitting").toBool());
    shown.insert(QStringLiteral("wizard"), wizard->property("errorText").toString());
    QVERIFY(QMetaObject::invokeMethod(wizard, "closeEditor"));
    QTRY_VERIFY(!wizard->property("editingActive").toBool());
}

void refuseBaselineChanges(Shell &shell, QHash<QString, QString> &shown)
{
    // The first-run guide, reopened: its save is refused.
    auto *guide = shell.named(QStringLiteral("baselineDialog"));
    QVERIFY(guide);
    QVERIFY(QMetaObject::invokeMethod(guide, "openDialog", Q_ARG(QVariant, true)));
    QTRY_VERIFY(guide->property("visible").toBool());
    QVERIFY(shell.click(QStringLiteral("baselineSaveButton")));
    QVERIFY(refuse(shell.backend, QStringLiteral("UpdateAchievementBaseline"), "guide"));
    QTRY_VERIFY(!guide->property("saving").toBool());
    shown.insert(QStringLiteral("guide"), guide->property("errorText").toString());
    QVERIFY(shell.click(QStringLiteral("baselineCancelButton")));
    QTRY_VERIFY(!guide->property("visible").toBool());

    // 设置 · 成就: refused by its own check (no reason), then by the Collector.
    QVERIFY(shell.openSettingsTab(QStringLiteral("goal")));
    QTRY_VERIFY(shell.item(QStringLiteral("baselineErrorText")));
    QQuickItem *line = shell.item(QStringLiteral("baselineErrorText"));
    QVERIFY(shell.click(QStringLiteral("saveAchievementButton")));
    QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 1);
    shown.insert(QStringLiteral("cardCheck"), line->property("text").toString());
    shell.item(QStringLiteral("baselineReasonField"))->setProperty("text", QString::fromUtf8("核对"));
    QVERIFY(shell.click(QStringLiteral("saveAchievementButton")));
    QVERIFY(refuse(shell.backend, QStringLiteral("UpdateAchievementBaseline"), "card"));
    QTRY_VERIFY(!shell.controller->baselineSaving());
    shown.insert(QStringLiteral("card"), line->property("text").toString());
}

void refuseReflectionChanges(Shell &shell, QHash<QString, QString> &shown)
{
    // 本次导随结果: the 通关 answer is refused, then the note.
    auto *result = shell.named(QStringLiteral("reflectionDialog"));
    QVERIFY(result);
    QVariantMap runB = selectedRun(QStringLiteral("run-b"));
    runB.insert(QStringLiteral("job_id"), 24);
    QVERIFY(QMetaObject::invokeMethod(result, "openForResult", Q_ARG(QVariant, runB)));
    QTRY_VERIFY(result->property("visible").toBool());
    QVERIFY(QMetaObject::invokeMethod(result, "resolveWith",
                                      Q_ARG(QVariant, QStringLiteral("COMPLETED")),
                                      Q_ARG(QVariant, QString::fromUtf8("用户确认通关"))));
    QTRY_COMPARE(shell.backend.callsOf(QStringLiteral("CorrectRun")).size(), 1);
    QVERIFY(refuse(shell.backend, QStringLiteral("CorrectRun"), "result"));
    QTRY_VERIFY(!result->property("resolving").toBool());
    shown.insert(QStringLiteral("result"), result->property("errorText").toString());
    QVERIFY(QMetaObject::invokeMethod(result, "close"));
    QTRY_VERIFY(!result->property("visible").toBool());

    QVERIFY(QMetaObject::invokeMethod(result, "openForRun", Q_ARG(QVariant, runB),
                                      Q_ARG(QVariant, QString())));
    QTRY_VERIFY(result->property("visible").toBool());
    QVERIFY(shell.click(QStringLiteral("saveReflectionButton")));
    QTRY_COMPARE(shell.backend.callsOf(QStringLiteral("SetRunReflection")).size(), 1);
    QVERIFY(refuse(shell.backend, QStringLiteral("SetRunReflection"), "note"));
    QTRY_VERIFY(!result->property("submitting").toBool());
    shown.insert(QStringLiteral("note"), result->property("errorText").toString());
}

/// Refuses each place of kRefusals once on the shipping window - the 原因 dialog, the
/// record wizard (its own check, then the Collector), the first-run guide, the 成就 card
/// (its own check, then the Collector) and 本次导随结果 (the result, then the note) - and
/// collects what each one shows.
void refuseEverywhere(bool maintainer, QHash<QString, QString> &shown)
{
    Shell shell;
    shell.reportDatabase();
    shell.backend.holdTypes << QStringLiteral("SoftDeleteRun") << QStringLiteral("CreateManualRun")
                            << QStringLiteral("UpdateAchievementBaseline") << QStringLiteral("CorrectRun")
                            << QStringLiteral("SetRunReflection");
    QVERIFY2(shell.create(), qPrintable(shell.errors));
    QTRY_VERIFY(!shell.controller->recovery()->databaseKey().isEmpty());
    shell.controller->setMaintainerToolsVisible(maintainer);
    QTRY_VERIFY(shell.controller->achievementSettingsLoaded());

    refuseRecordChanges(shell, shown);
    if (QTest::currentTestFailed())
        return;
    refuseBaselineChanges(shell, shown);
    if (QTest::currentTestFailed())
        return;
    refuseReflectionChanges(shell, shown);
}

} // namespace
