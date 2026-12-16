// 设置 › 语音 (SettingsPage.qml) on source QML: the voice combo and 试听, the online speech panel that
// exists only for an online voice, a key field that is never filled, the one-time confirmation, and
// when the 结束待确认 line is spoken. Split from HistoryPageTests.cpp; the other tabs are
// SettingsPageTests.cpp.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "SettingsPageFixture.h"
#include "TestCollectorGuard.h"
#include "TestFonts.h"
#include "AppController.h"

#include <QGuiApplication>
#include <QJsonObject>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTest>

#include <algorithm>
#include <functional>

namespace {
class SettingsSpeechTabTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void voiceComboListsTheVoicesAndSelectsOne();
    void onlinePanelAppearsOnlyForOnlineVoices();
    void onlineKeyFieldIsNeverFilledAndEmptiesOnSave();
    void onlineConfirmationIsAskedOnceAndCancelKeepsTheVoice();
    void theConfirmationTemplateSaysWhenItIsSpoken();
};
} // namespace

void SettingsSpeechTabTests::initTestCase()
{
    QVERIFY(mrtest::registerShippingQml());
}

void SettingsSpeechTabTests::voiceComboListsTheVoicesAndSelectsOne()
{
    SettingsFixture fixture;
    const QVariantList voices{
        voiceRow(QStringLiteral("Microsoft Huihui Desktop"),
                 QString::fromUtf8("Microsoft Huihui Desktop（中文 · 女声）"), QStringLiteral("zh-CN")),
        voiceRow(QStringLiteral("Microsoft Zira Desktop"),
                 QString::fromUtf8("Microsoft Zira Desktop（英语 · 女声）"), QStringLiteral("en-US"))};
    fixture.tts.setVoices(voices, QStringLiteral("local:Microsoft Zira Desktop"));
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(fixture.selectTab(QStringLiteral("tts")));

    QQuickItem *combo = fixture.item(QStringLiteral("ttsVoiceCombo"));
    QVERIFY(combo);
    QVERIFY(combo->isVisible());
    QVERIFY(combo->isEnabled());
    QCOMPARE(combo->property("count").toInt(), 2);
    QCOMPARE(combo->property("currentIndex").toInt(), 1);
    QCOMPARE(combo->property("displayText").toString(),
             QString::fromUtf8("Microsoft Zira Desktop（英语 · 女声）"));

    QVERIFY(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, 0)));
    QCOMPARE(fixture.tts.requestedVoices,
             QStringList{QStringLiteral("local:Microsoft Huihui Desktop")});
    // The box follows what the service reports, including a change made elsewhere.
    QCOMPARE(combo->property("currentIndex").toInt(), 0);
    fixture.tts.setVoices(voices, QStringLiteral("local:Microsoft Zira Desktop"));
    QCOMPARE(combo->property("currentIndex").toInt(), 1);

    // 试听 plays the 通关 line: a cleared duty is announced with it.
    QVERIFY(QMetaObject::invokeMethod(fixture.item(QStringLiteral("ttsPreviewButton")), "clicked"));
    QCOMPARE(fixture.tts.previews, QStringList{QStringLiteral("completed")});
}

// 在线语音 (docs/ui-design.md §4.5): the panel exists only while an online
// voice is selected, and the header says where the sentence goes.
void SettingsSpeechTabTests::onlinePanelAppearsOnlyForOnlineVoices()
{
    SettingsFixture fixture;
    fixture.backend.answers.insert(QStringLiteral("GetSpeechSettings"), speechSettingsAnswer(true));
    // The controller already asked once while the fixture was being built.
    fixture.controller.speech()->refresh();
    fixture.tts.setVoices(speechVoiceRows(), QStringLiteral("local:Microsoft Huihui Desktop"));
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(fixture.selectTab(QStringLiteral("tts")));
    QTRY_COMPARE(fixture.controller.speech()->provider(), QStringLiteral("azure"));

    QQuickItem *slot = fixture.item(QStringLiteral("onlineSpeechSlot"));
    QQuickItem *header = fixture.item(QStringLiteral("speechHeaderRow"));
    QVERIFY(slot);
    QVERIFY(header);
    QVERIFY(!slot->isVisible());
    QVERIFY(!fixture.item(QStringLiteral("onlineSpeechCard")));
    QCOMPARE(header->property("description").toString(), QString::fromUtf8("使用本机语音，无需联网"));
    QCOMPARE(header->property("label").toString(), QString::fromUtf8("本地语音播报"));

    fixture.tts.setVoices(speechVoiceRows(), QStringLiteral("azure:zh-CN-XiaoxiaoNeural"));
    QTRY_VERIFY(slot->isVisible());
    QQuickItem *card = fixture.item(QStringLiteral("onlineSpeechCard"));
    QVERIFY(card);
    QVERIFY(card->isVisible());
    QVERIFY(card->height() > 100);
    QCOMPARE(header->property("description").toString(),
             QString::fromUtf8("播报文字会发送到 eastasia.azure-speech.invalid"));
    QCOMPARE(header->property("label").toString(), QString::fromUtf8("语音播报"));
    QVERIFY(fixture.item(QStringLiteral("onlineSpeechRegionField"))->isVisible());
    QVERIFY(!fixture.item(QStringLiteral("onlineSpeechUrlField"))->isVisible());
    QCOMPARE(fixture.item(QStringLiteral("onlineSpeechRegionField"))->property("text").toString(),
             QStringLiteral("eastasia"));
    QCOMPARE(fixture.item(QStringLiteral("onlineSpeechNote"))->property("text").toString(),
             QString::fromUtf8("在线播报需要时会发送文字到 eastasia.azure-speech.invalid。对方能看到你的 IP，并按自己的隐私政策处理文字。密钥由 Windows 加密保存在本机。更改服务、区域或地址时，请重新填写密钥。要停用，在「语音引擎」选回本机语音；密钥会保留。"));
    QVERIFY(fixture.item(QStringLiteral("onlineSpeechTestButton"))->isEnabled());

    // 测试 goes through TtsService, which answers for the button.
    QVERIFY(QMetaObject::invokeMethod(fixture.item(QStringLiteral("onlineSpeechTestButton")), "clicked"));
    QTRY_VERIFY(!fixture.controller.speech()->busy());
    QVERIFY(!fixture.item(QStringLiteral("onlineSpeechResultText"))->property("text").toString().isEmpty());

    // An OpenAI voice while the Collector has Azure: a draft, not configured.
    fixture.tts.setVoices(speechVoiceRows(), QStringLiteral("openai:alloy"));
    QTRY_VERIFY(fixture.item(QStringLiteral("onlineSpeechUrlField"))->isVisible());
    QVERIFY(!fixture.item(QStringLiteral("onlineSpeechRegionField"))->isVisible());
    QVERIFY(fixture.item(QStringLiteral("onlineSpeechModelField"))->isVisible());
    QCOMPARE(fixture.item(QStringLiteral("onlineSpeechVoiceField"))->property("text").toString(),
             QStringLiteral("alloy"));
    QCOMPARE(header->property("description").toString(), QString::fromUtf8("在线语音 · 尚未配置"));
    QVERIFY(!fixture.item(QStringLiteral("onlineSpeechTestButton"))->isEnabled());
    QVERIFY(fixture.item(QStringLiteral("onlineSpeechRebindHint"))->isVisible());

    // Back to a local voice: the panel goes away again.
    fixture.tts.setVoices(speechVoiceRows(), QStringLiteral("local:Microsoft Huihui Desktop"));
    QTRY_VERIFY(!slot->isVisible());
    QCOMPARE(header->property("description").toString(), QString::fromUtf8("使用本机语音，无需联网"));

    // An older Collector: no online panel even for an online id.
    SettingsFixture older;
    older.backend.failures.insert(QStringLiteral("GetSpeechSettings"), QLatin1String(WorkflowBackend::kUnknownType));
    older.controller.speech()->refresh();
    older.tts.setVoices(speechVoiceRows(), QStringLiteral("azure:zh-CN-XiaoxiaoNeural"));
    QVERIFY2(older.create(), qPrintable(older.errors));
    QVERIFY(older.selectTab(QStringLiteral("tts")));
    QTRY_VERIFY(older.controller.speech()->loaded());
    QVERIFY(!older.controller.speech()->supported());
    QVERIFY(!older.item(QStringLiteral("onlineSpeechSlot"))->isVisible());
}

void SettingsSpeechTabTests::onlineKeyFieldIsNeverFilledAndEmptiesOnSave()
{
    SettingsFixture fixture;
    fixture.backend.answers.insert(QStringLiteral("GetSpeechSettings"), speechSettingsAnswer(true));
    fixture.backend.answers.insert(QStringLiteral("UpdateSpeechSettings"), speechSettingsAnswer(true));
    fixture.controller.speech()->refresh();
    fixture.tts.setVoices(speechVoiceRows(), QStringLiteral("azure:zh-CN-XiaoxiaoNeural"));
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(fixture.selectTab(QStringLiteral("tts")));
    QTRY_VERIFY(fixture.item(QStringLiteral("onlineSpeechCard")));

    QQuickItem *key = fixture.item(QStringLiteral("onlineSpeechKeyField"));
    QVERIFY(key);
    // has_key is true, and still nothing is shown: the key never comes back.
    QCOMPARE(key->property("text").toString(), QString());
    QCOMPARE(key->property("echoMode").toInt(), 2); // TextInput.Password
    QTRY_VERIFY(fixture.item(QStringLiteral("onlineSpeechClearKeyButton"))->isEnabled());
    QCOMPARE(key->property("text").toString(), QString());

    // Changing the region drops the draft for eastasia. Only the key typed for westus may be sent.
    key->setProperty("text", QStringLiteral("eastasia-only"));
    fixture.item(QStringLiteral("onlineSpeechRegionField"))->setProperty("text", QStringLiteral("westus"));
    QCOMPARE(key->property("text").toString(), QString());
    key->setProperty("text", QStringLiteral("typed-secret-1"));
    QVERIFY(QMetaObject::invokeMethod(fixture.item(QStringLiteral("onlineSpeechSaveButton")), "clicked"));
    // Emptied at once, before the Collector has answered.
    QCOMPARE(key->property("text").toString(), QString());
    const QJsonObject sent = fixture.backend.lastPayloads.value(QStringLiteral("UpdateSpeechSettings"));
    QCOMPARE(sent.value(QStringLiteral("api_key")).toString(), QStringLiteral("typed-secret-1"));
    QCOMPARE(sent.value(QStringLiteral("provider")).toString(), QStringLiteral("azure"));
    QCOMPARE(sent.value(QStringLiteral("azure_region")).toString(), QStringLiteral("westus"));
    QCOMPARE(sent.value(QStringLiteral("voice")).toString(), QStringLiteral("zh-CN-XiaoxiaoNeural"));
    QTRY_VERIFY(!fixture.controller.speech()->busy());
    QCOMPARE(fixture.tts.requestedVoices, QStringList{QStringLiteral("azure:zh-CN-XiaoxiaoNeural")});
    QCOMPARE(key->property("text").toString(), QString());
    QCOMPARE(fixture.item(QStringLiteral("onlineSpeechResultText"))->property("text").toString(),
             QString::fromUtf8("已保存"));

    // Saving without typing a key sends none.
    QVERIFY(QMetaObject::invokeMethod(fixture.item(QStringLiteral("onlineSpeechSaveButton")), "clicked"));
    QVERIFY(!fixture.backend.lastPayloads.value(QStringLiteral("UpdateSpeechSettings"))
                 .contains(QStringLiteral("api_key")));
    QTRY_VERIFY(!fixture.controller.speech()->busy());

    // 清除 sends an empty key and nothing else.
    QVERIFY(QMetaObject::invokeMethod(fixture.item(QStringLiteral("onlineSpeechClearKeyButton")), "clicked"));
    QCOMPARE(fixture.backend.lastPayloads.value(QStringLiteral("UpdateSpeechSettings")),
             QJsonObject({{QStringLiteral("api_key"), QString()}}));
    QTRY_VERIFY(!fixture.controller.speech()->busy());

    // A refused save keeps the typed fields but not the key.
    fixture.backend.failures.insert(QStringLiteral("UpdateSpeechSettings"), QStringLiteral("ERR_BAD_REQUEST"));
    fixture.item(QStringLiteral("onlineSpeechRegionField"))->setProperty("text", QStringLiteral("bad region!"));
    key->setProperty("text", QStringLiteral("typed-secret-2"));
    QVERIFY(QMetaObject::invokeMethod(fixture.item(QStringLiteral("onlineSpeechSaveButton")), "clicked"));
    QTRY_VERIFY(!fixture.controller.speech()->busy());
    QCOMPARE(fixture.backend.lastPayloads.value(QStringLiteral("UpdateSpeechSettings"))
                 .value(QStringLiteral("api_key")).toString(), QStringLiteral("typed-secret-2"));
    QCOMPARE(key->property("text").toString(), QString());
    QCOMPARE(fixture.item(QStringLiteral("onlineSpeechRegionField"))->property("text").toString(),
             QStringLiteral("bad region!"));
    QCOMPARE(fixture.item(QStringLiteral("onlineSpeechResultText"))->property("text").toString(),
             QString::fromUtf8("保存没有成功：fixture refusal"));
}

void SettingsSpeechTabTests::onlineConfirmationIsAskedOnceAndCancelKeepsTheVoice()
{
    SettingsFixture fixture;
    const bool confirmedBefore = fixture.settings.ttsOnlineConfirmed();
    const auto restore = qScopeGuard([&fixture, confirmedBefore] {
        fixture.settings.setTtsOnlineConfirmed(confirmedBefore);
    });
    fixture.settings.setTtsOnlineConfirmed(false);
    fixture.backend.answers.insert(QStringLiteral("GetSpeechSettings"), speechSettingsAnswer(true));
    fixture.controller.speech()->refresh();
    const QString local = QStringLiteral("local:Microsoft Huihui Desktop");
    const QString azure = QStringLiteral("azure:zh-CN-XiaoxiaoNeural");
    fixture.tts.setVoices(speechVoiceRows(), local);
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(fixture.selectTab(QStringLiteral("tts")));
    QTRY_VERIFY(fixture.controller.speech()->loaded());

    QQuickItem *combo = fixture.item(QStringLiteral("ttsVoiceCombo"));
    QObject *dialog = fixture.root->findChild<QObject *>(QStringLiteral("onlineSpeechConfirmDialog"));
    QVERIFY(combo);
    QVERIFY(dialog);
    QCOMPARE(combo->property("count").toInt(), 3);
    QCOMPARE(combo->property("currentIndex").toInt(), 0);
    QVERIFY(!dialog->property("visible").toBool());

    // The popup shows the two groups under their own headers.
    QCOMPARE(combo->property("sectionRole").toString(), QStringLiteral("group"));
    auto *popup = combo->property("popup").value<QObject *>();
    QVERIFY(popup);
    QVERIFY(popup->setProperty("visible", true));
    const auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    QVERIFY(window);
    const std::function<bool(QQuickItem *, const QString &)> shows =
        [&shows](QQuickItem *item, const QString &text) {
            if (!item)
                return false;
            if (item->isVisible() && item->property("text").toString() == text)
                return true;
            const auto children = item->childItems();
            return std::ranges::any_of(children,
                               [&](QQuickItem *child) { return shows(child, text); });
        };
    QQuickItem *scene = window->contentItem()->parentItem() ? window->contentItem()->parentItem()
                                                            : window->contentItem();
    QTRY_VERIFY(shows(scene, QString::fromUtf8("在线语音 · 需配置密钥")));
    QVERIFY(shows(scene, QString::fromUtf8("本机语音 · 已安装 · Windows 自带")));
    QVERIFY(popup->setProperty("visible", false));
    QTRY_VERIFY(!popup->property("visible").toBool());

    // First online choice: asked, nothing chosen yet.
    combo->setProperty("currentIndex", 1);
    QVERIFY(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, 1)));
    QTRY_VERIFY(dialog->property("visible").toBool());
    QVERIFY(fixture.tts.requestedVoices.isEmpty());
    QCOMPARE(dialog->property("voiceId").toString(), azure);

    // 取消: the box goes back to the voice in use; nothing is remembered.
    QObject *cancel = dialog->findChild<QObject *>(QStringLiteral("onlineSpeechConfirmCancel"));
    QVERIFY(cancel);
    QVERIFY(QMetaObject::invokeMethod(cancel, "clicked"));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QTRY_COMPARE(combo->property("currentIndex").toInt(), 0);
    QVERIFY(fixture.tts.requestedVoices.isEmpty());
    QVERIFY(!fixture.settings.ttsOnlineConfirmed());
    QVERIFY(!fixture.item(QStringLiteral("onlineSpeechSlot"))->isVisible());

    // Asked again, and this time confirmed.
    combo->setProperty("currentIndex", 1);
    QVERIFY(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, 1)));
    QTRY_VERIFY(dialog->property("visible").toBool());
    QObject *accept = dialog->findChild<QObject *>(QStringLiteral("onlineSpeechConfirmAccept"));
    QVERIFY(accept);
    QVERIFY(QMetaObject::invokeMethod(accept, "clicked"));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QCOMPARE(fixture.tts.requestedVoices, QStringList{azure});
    QVERIFY(fixture.settings.ttsOnlineConfirmed());
    QTRY_VERIFY(fixture.item(QStringLiteral("onlineSpeechSlot"))->isVisible());

    // Confirmed once per machine: back to local and online again, no question.
    QVERIFY(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, 0)));
    QVERIFY(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, 2)));
    QVERIFY(!dialog->property("visible").toBool());
    QCOMPARE(fixture.tts.requestedVoices,
             (QStringList{azure, local, QStringLiteral("openai:alloy")}));
}

// A CN duty cleared in the duty is recorded as 通关 by itself
// (docs/protocol-profile-format.md §12). The note under 「结束待确认」 says when that
// line is still spoken, and the 通关 template stays, because that line is spoken now.
void SettingsSpeechTabTests::theConfirmationTemplateSaysWhenItIsSpoken()
{
    SettingsFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(fixture.selectTab(QStringLiteral("tts")));
    QQuickItem *scene = qobject_cast<QQuickWindow *>(fixture.root.get())->contentItem();

    QQuickItem *finished = findWithProperty(scene, "label", QString::fromUtf8("结束待确认"));
    QVERIFY(finished);
    QCOMPARE(finished->property("note").toString(),
             QString::fromUtf8("收到通关结算时，记录记为「通关」，播报上面的「通关」；未收到结算就离开副本时，记录为「待确认」，播报这一条。"));

    QQuickItem *completed = findWithProperty(scene, "label", QString::fromUtf8("通关"));
    QVERIFY(completed);
    QVERIFY(completed->isVisible());
}

MR_DESKTOP_TEST_SUITE(SettingsSpeechTab)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR", "C:/Windows/Fonts");
    QGuiApplication app(argc, argv);
    mrtest::useScreenshotFontStack();
    SettingsSpeechTabTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "SettingsSpeechTabTests.moc"
