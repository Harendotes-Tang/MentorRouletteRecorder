// ---------------------------------------------------------------------------
// tst_speech - 在线语音, desktop half.
//
//   * SpeechController against MockBackend: load, 保存 / 清除 / 测试, the key
//     binding rule, an older Collector, the Chinese reasons.
//   * TtsService routing with a scripted backend and a fake player: files play
//     in order, failures and timeouts fall back to the local voice with one
//     toast per code, only WAVs inside tts-cache\ are played, and no
//     announcement is ever dropped.
//   * TtsService routing and checkSpeechAudioFile are in SpeechRoutingTests.cpp.
//
// Nothing here makes a sound or a network request: the engine is off
// (TtsService::EngineMode::None) and the player is a recorder.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "SilentSpeechSupport.h"
#include "FileTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppSettings.h"
#include "IBackend.h"
#include "MockBackend.h"
#include "QmlComponentTestSupport.h"
#include "SpeechAudioFile.h"
#include "SpeechController.h"
#include "SpeechPlayer.h"
#include "TtsService.h"
#include "SpeechTestSupport.h"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTextToSpeech>
#include <QTimer>
#include <QtEndian>

#include <algorithm>
#include <functional>
#include <utility>

namespace {

/// SpeechController + TtsService on the shipping MockBackend.
struct MockFixture {
    mr::AppSettings settings;
    SettingsGuard guard{.settings=settings};
    QTemporaryDir data;
    mr::MockBackend backend;
    mr::SpeechController speech;
    mr::TtsService tts{&settings, nullptr, mr::TtsService::EngineMode::None};
    FakePlayer *player = new FakePlayer;

    explicit MockFixture(const QString &fixture)
    {
        backend.setDataDirectory(data.path());
        if (!fixture.isEmpty())
            backend.setSpeechFixture(fixture);
        settings.setTtsVoice(mr::MockBackend::speechFixtureVoiceId(fixture.isEmpty() ? QStringLiteral("azure") : fixture));
        speech.setBackend(&backend);
        tts.setBackend(&backend);
        tts.setSpeech(&speech);
        tts.setPlayer(player);
        tts.setCollectorDatabasePath(QDir::toNativeSeparators(data.filePath(QStringLiteral("mentor_recorder.db"))));
    }
    bool loaded() { return QTest::qWaitFor([this] { return speech.loaded(); }, 2000); }
    bool idle() { return QTest::qWaitFor([this] { return !speech.busy(); }, 3000); }
};

} // namespace

namespace {
class SpeechTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // -- IBackend wrappers -----------------------------------------------------
    void updateSpeechSettings_sendsOnlyTheKeysGiven();
    void synthesizeSpeech_clampsTheRate();

    // -- SpeechController on MockBackend --------------------------------------
    void controller_loadsTheMockSettingsWithoutAKey();
    void controller_saveStoresOnlyHasKey();
    void controller_changingTheServiceWithoutAKeyForgetsTheKey();
    void controller_clearKeyAndRefusals();
    void controller_testReportsSuccessAndFailure();
    void controller_olderCollectorHidesOnlineSpeech();
    void controller_retriesASettingsLoadTheCollectorCouldNotAnswer();
    void controller_errorReasons_data();
    void controller_errorReasons();
    void controller_syncsTheVoiceButNeverTheService();
    void controller_retriesAVoiceSyncTheCollectorCouldNotTake();
    void controller_describesTargetsWithoutGuessing();
    void controller_tellsWhetherADraftKeepsTheKey();
    void panel_aDraftForAnotherTargetDoesNotPromiseTheKey();
    void mock_writesASilentWaveIntoTtsCache();
};
} // namespace

// ---------------------------------------------------------------------------
// IBackend wrappers
// ---------------------------------------------------------------------------

void SpeechTests::updateSpeechSettings_sendsOnlyTheKeysGiven()
{
    ScriptedSpeechBackend backend;
    backend.updateSpeechSettings({{QStringLiteral("voice"), QStringLiteral("zh-CN-YunxiNeural")},
                                  {QStringLiteral("bogus"), 1}});
    QCOMPARE(backend.payloadsOf(QStringLiteral("UpdateSpeechSettings")).constLast(),
             QJsonObject({{QStringLiteral("voice"), QStringLiteral("zh-CN-YunxiNeural")}}));

    // "" deletes the key; a null field is sent as null (clear); a null
    // provider is never sent (it is an enum without null).
    backend.updateSpeechSettings({{QStringLiteral("api_key"), QString()},
                                  {QStringLiteral("azure_region"), QVariant()},
                                  {QStringLiteral("provider"), QVariant()}});
    const QJsonObject cleared = backend.payloadsOf(QStringLiteral("UpdateSpeechSettings")).constLast();
    QCOMPARE(cleared.value(QStringLiteral("api_key")), QJsonValue(QString()));
    QVERIFY(cleared.value(QStringLiteral("azure_region")).isNull());
    QVERIFY(cleared.contains(QStringLiteral("azure_region")));
    QVERIFY(!cleared.contains(QStringLiteral("provider")));
    QCOMPARE(cleared.size(), 2);
}

void SpeechTests::synthesizeSpeech_clampsTheRate()
{
    ScriptedSpeechBackend backend;
    backend.synthesizeSpeech(QStringLiteral("x"), 10, true);
    backend.synthesizeSpeech(QStringLiteral("y"), 900, false);
    const auto sent = backend.payloadsOf(QStringLiteral("SynthesizeSpeech"));
    QCOMPARE(sent.at(0), QJsonObject({{QStringLiteral("text"), QStringLiteral("x")},
                                      {QStringLiteral("rate_percent"), 50},
                                      {QStringLiteral("test"), true}}));
    QCOMPARE(sent.at(1).value(QStringLiteral("rate_percent")).toInt(), 200);
    QCOMPARE(sent.at(1).value(QStringLiteral("test")).toBool(), false);
}

// ---------------------------------------------------------------------------
// SpeechController on MockBackend
// ---------------------------------------------------------------------------

void SpeechTests::controller_loadsTheMockSettingsWithoutAKey()
{
    MockFixture fixture(QStringLiteral("azure"));
    QVERIFY(fixture.loaded());
    const mr::SpeechController &speech = fixture.speech;
    QVERIFY(speech.supported());
    QCOMPARE(speech.provider(), QStringLiteral("azure"));
    QCOMPARE(speech.azureRegion(), QStringLiteral("eastasia"));
    QCOMPARE(speech.voice(), QStringLiteral("zh-CN-XiaoxiaoNeural"));
    QVERIFY(speech.hasKey());
    QVERIFY(speech.configured());
    QCOMPARE(speech.targetHost(), QStringLiteral("eastasia.azure-speech.invalid"));
    QCOMPARE(speech.azureVoices().size(), 6);
    QCOMPARE(speech.openaiVoices().size(), 6);
    QCOMPARE(speech.azureVoices().constFirst().toMap().value(QStringLiteral("label")).toString(),
             QString::fromUtf8("晓晓（女声）"));
    QVERIFY(speech.configuredFor(QStringLiteral("azure:zh-CN-YunxiNeural")));
    QVERIFY(!speech.configuredFor(QStringLiteral("openai:alloy")));

    MockFixture openai(QStringLiteral("openai"));
    QVERIFY(openai.loaded());
    QCOMPARE(openai.speech.provider(), QStringLiteral("openai_compatible"));
    QCOMPARE(openai.speech.targetHost(), QStringLiteral("api.example.com"));
    QCOMPARE(openai.speech.openaiModel(), QStringLiteral("gpt-4o-mini-tts"));

    MockFixture none(QStringLiteral("unconfigured"));
    QVERIFY(none.loaded());
    QCOMPARE(none.speech.provider(), QStringLiteral("none"));
    QVERIFY(!none.speech.configured());
    QVERIFY(none.speech.targetHost().isEmpty());
}

void SpeechTests::controller_saveStoresOnlyHasKey()
{
    MockFixture fixture(QStringLiteral("unconfigured"));
    QVERIFY(fixture.loaded());
    QSignalSpy finished(&fixture.speech, &mr::SpeechController::saveFinished);
    const QString secret = QStringLiteral("secret-key-4242");
    fixture.speech.save({{QStringLiteral("provider"), QStringLiteral("azure")},
                         {QStringLiteral("azure_region"), QStringLiteral(" EastAsia ")},
                         {QStringLiteral("voice"), QStringLiteral("zh-CN-YunxiNeural")},
                         {QStringLiteral("api_key"), secret}});
    QVERIFY(fixture.speech.busy());
    QVERIFY(fixture.idle());
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.constFirst().constFirst().toBool(), true);
    QVERIFY(fixture.speech.hasKey());
    QVERIFY(fixture.speech.configured());
    QCOMPARE(fixture.speech.azureRegion(), QStringLiteral("eastasia"));
    QCOMPARE(fixture.speech.resultState(), QStringLiteral("ok"));
    QCOMPARE(fixture.speech.resultText(), QString::fromUtf8("已保存"));
    QVERIFY(fixture.speech.lastError().isEmpty());

    // The key is write-only: nothing the backend answers carries it.
    QByteArray settings;
    fixture.backend.getSpeechSettings()->whenDone(&fixture.backend,
        [&settings](bool, const QVariantMap &payload, const QString &, const QString &) {
            settings = QJsonDocument(QJsonObject::fromVariantMap(payload)).toJson();
        });
    QTRY_VERIFY(!settings.isEmpty());
    QVERIFY(settings.contains("has_key"));
    QVERIFY(!settings.contains(secret.toUtf8()));

    // An empty key field means "keep": no api_key goes out.
    fixture.speech.save({{QStringLiteral("voice"), QStringLiteral("zh-CN-XiaoyiNeural")},
                         {QStringLiteral("api_key"), QStringLiteral("   ")}});
    QVERIFY(fixture.idle());
    QVERIFY(fixture.speech.hasKey());
    QCOMPARE(fixture.speech.voice(), QStringLiteral("zh-CN-XiaoyiNeural"));
}

void SpeechTests::controller_changingTheServiceWithoutAKeyForgetsTheKey()
{
    MockFixture fixture(QStringLiteral("azure"));
    QVERIFY(fixture.loaded());
    QVERIFY(fixture.speech.hasKey());
    fixture.speech.save({{QStringLiteral("provider"), QStringLiteral("openai_compatible")},
                         {QStringLiteral("openai_base_url"), QStringLiteral("https://api.example.com/v1/")},
                         {QStringLiteral("openai_model"), QStringLiteral("gpt-4o-mini-tts")},
                         {QStringLiteral("voice"), QStringLiteral("nova")}});
    QVERIFY(fixture.idle());
    QCOMPARE(fixture.speech.provider(), QStringLiteral("openai_compatible"));
    QCOMPARE(fixture.speech.openaiBaseUrl(), QStringLiteral("https://api.example.com/v1"));
    QVERIFY(!fixture.speech.hasKey());
    QVERIFY(!fixture.speech.configured());
    QCOMPARE(fixture.speech.targetHost(), QStringLiteral("api.example.com"));
}

void SpeechTests::controller_clearKeyAndRefusals()
{
    MockFixture fixture(QStringLiteral("openai"));
    QVERIFY(fixture.loaded());
    fixture.speech.clearKey();
    QVERIFY(fixture.idle());
    QVERIFY(!fixture.speech.hasKey());
    QCOMPARE(fixture.speech.resultText(), QString::fromUtf8("已清除密钥"));

    QSignalSpy finished(&fixture.speech, &mr::SpeechController::saveFinished);
    fixture.speech.save({{QStringLiteral("openai_base_url"), QStringLiteral("http://api.example.com/v1")}});
    QVERIFY(fixture.idle());
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.constFirst().constFirst().toBool(), false);
    QCOMPARE(fixture.speech.resultState(), QStringLiteral("error"));
    // The Collector's sentence (speech.settings.endpoint_invalid), as the mock sends it.
    QVERIFY2(fixture.speech.lastError().startsWith(QString::fromUtf8("保存没有成功：接口地址必须以 https://")),
             qPrintable(fixture.speech.lastError()));
    // Nothing was written.
    QCOMPARE(fixture.speech.openaiBaseUrl(), QStringLiteral("https://api.example.com/v1"));

    // A key with no target is refused.
    MockFixture none(QStringLiteral("unconfigured"));
    QVERIFY(none.loaded());
    none.speech.save({{QStringLiteral("api_key"), QStringLiteral("k")}});
    QVERIFY(none.idle());
    QVERIFY(none.speech.lastError().contains(QString::fromUtf8("请先选择在线语音服务")));
    QVERIFY(!none.speech.hasKey());
}

void SpeechTests::controller_testReportsSuccessAndFailure()
{
    MockFixture fixture(QStringLiteral("azure"));
    QVERIFY(fixture.loaded());
    QTRY_VERIFY(fixture.speech.available());
    fixture.speech.test();
    QVERIFY(fixture.speech.busy());
    QCOMPARE(fixture.speech.resultText(), QString::fromUtf8("正在测试…"));
    QVERIFY(fixture.idle());
    QCOMPARE(fixture.speech.resultState(), QStringLiteral("ok"));
    QCOMPARE(fixture.player->played.size(), 1);
    QVERIFY(fixture.player->played.constFirst().contains(QStringLiteral("tts-cache")));
    QCOMPARE(fixture.backend.speechSynthesisCount(), 1);

    MockFixture failing(QStringLiteral("fail"));
    QVERIFY(failing.loaded());
    QSignalSpy toasts(&failing.tts, &mr::TtsService::toastRequested);
    failing.speech.test();
    QVERIFY(failing.idle());
    QCOMPARE(failing.speech.resultState(), QStringLiteral("error"));
    QCOMPARE(failing.speech.lastError(),
             QString::fromUtf8("在线语音测试失败：暂时无法使用语音服务。"));
    QVERIFY(failing.player->played.isEmpty());
    QCOMPARE(toasts.size(), 1);
    QCOMPARE(toasts.constFirst().constFirst().toString(),
             QString::fromUtf8("在线语音暂不可用（暂时无法使用语音服务），将尝试用本机语音播报"));

    // Nobody listening: the test ends at once instead of spinning forever.
    ScriptedSpeechBackend backend;
    mr::SpeechController lonely;
    lonely.setBackend(&backend);
    QTRY_VERIFY(lonely.loaded());
    lonely.test();
    QVERIFY(!lonely.busy());
    QCOMPARE(lonely.resultState(), QStringLiteral("error"));
}

void SpeechTests::controller_olderCollectorHidesOnlineSpeech()
{
    mr::AppSettings settings;
    SettingsGuard guard{.settings=settings};
    settings.setTtsVoice(QStringLiteral("azure:zh-CN-XiaoxiaoNeural"));
    // Refused as every Collector refuses a type it does not know (review R5 L11).
    const QJsonObject unknownType{{QStringLiteral("key"), QStringLiteral("ipc.unknown_message_type")}};
    ScriptedSpeechBackend backend;
    backend.settingsError = QStringLiteral("ERR_BAD_REQUEST");
    backend.settingsErrorRef = unknownType;
    mr::SpeechController speech;
    mr::TtsService tts(&settings, nullptr, mr::TtsService::EngineMode::None);
    auto *player = new FakePlayer;
    tts.setPlayer(player);
    tts.setBackend(&backend);
    tts.setSpeech(&speech);
    speech.setBackend(&backend);
    QTRY_VERIFY(speech.loaded());
    QVERIFY(!speech.supported());
    QVERIFY(!speech.available());
    QVERIFY(speech.voiceRows(settings.ttsVoice()).isEmpty());
    const QVariantList voices = tts.voices();
    for (const QVariant &row : voices)
        QVERIFY(row.toMap().value(QStringLiteral("group")).toString() != QLatin1String("online"));
    QVERIFY(!tts.voiceId().startsWith(QStringLiteral("azure:")));

    // The saved choice still speaks - locally, with one explanation.
    QSignalSpy toasts(&tts, &mr::TtsService::toastRequested);
    QSignalSpy via(&tts, &mr::TtsService::spokeVia);
    tts.announceText(QStringLiteral("entered"), QStringLiteral("a"));
    tts.announceText(QStringLiteral("entered"), QStringLiteral("b"));
    QTRY_COMPARE(via.size(), 2);
    QCOMPARE(via.at(1).at(2).toString(), QStringLiteral("local"));
    QCOMPARE(backend.countOf(QStringLiteral("SynthesizeSpeech")), 0);
    QCOMPARE(toasts.size(), 1);
    QVERIFY(toasts.constFirst().constFirst().toString().contains(QString::fromUtf8("当前后台服务版本不支持在线语音")));

    // A reconnect asks again: still refused, still unsupported.
    backend.connected = false;
    Q_EMIT backend.connectionChanged();
    backend.connected = true;
    Q_EMIT backend.connectionChanged();
    QTRY_VERIFY(speech.loaded());
    QVERIFY(!speech.supported());
    backend.settingsError.clear();
    backend.settingsErrorRef = {};
    backend.connected = false;
    Q_EMIT backend.connectionChanged();
    QVERIFY(!speech.loaded());
    backend.connected = true;
    Q_EMIT backend.connectionChanged();
    QTRY_VERIFY(speech.available());

    // Review 2026-12-16 M11: a Collector that knows the reading but refuses the
    // writing as a type it does not know has no online speech either.
    backend.settingsError = QStringLiteral("ERR_BAD_REQUEST");
    backend.settingsErrorRef = unknownType;
    speech.save({{QStringLiteral("voice"), QStringLiteral("zh-CN-YunxiNeural")}});
    QTRY_VERIFY(!speech.busy());
    QVERIFY(!speech.supported());

    // Any other ERR_BAD_REQUEST refuses the request, not its type: it is not an
    // older Collector, and the settings are asked for again.
    ScriptedSpeechBackend refusing;
    refusing.settingsError = QStringLiteral("ERR_BAD_REQUEST");
    mr::SpeechController asking;
    asking.setSettingsRetryDelayMs(20);
    asking.setBackend(&refusing);
    QTRY_VERIFY(refusing.countOf(QStringLiteral("GetSpeechSettings")) >= 2);
    QVERIFY(!asking.loaded());
    refusing.settingsError.clear();
    QTRY_VERIFY(asking.available());
}

// Review OJ-2: one GetSpeechSettings that timed out (the client's own
// ERR_INTERNAL) left the session without settings - no online panel, and every
// announcement spoken locally with a toast - until the next reconnect. A
// failure that is not a refusal is asked again, with a growing pause.
void SpeechTests::controller_retriesASettingsLoadTheCollectorCouldNotAnswer()
{
    ScriptedSpeechBackend backend;
    backend.settingsError = QStringLiteral("ERR_INTERNAL");
    mr::SpeechController speech;
    speech.setSettingsRetryDelayMs(20);
    speech.setBackend(&backend);
    const QString get = QStringLiteral("GetSpeechSettings");
    QTRY_VERIFY(backend.countOf(get) >= 2);
    QVERIFY(!speech.loaded());

    backend.settingsError.clear();
    QTRY_VERIFY(speech.available());
    // Answered: nothing more is asked.
    const int asked = backend.countOf(get);
    QTest::qWait(200);
    QCOMPARE(backend.countOf(get), asked);

    // A refusal of the message type is an answer, not a failure to answer: not asked again.
    ScriptedSpeechBackend older;
    older.settingsError = QStringLiteral("ERR_BAD_REQUEST");
    older.settingsErrorRef = {{QStringLiteral("key"), QStringLiteral("ipc.unknown_message_type")}};
    mr::SpeechController refused;
    refused.setSettingsRetryDelayMs(20);
    refused.setBackend(&older);
    QTRY_VERIFY(refused.loaded());
    QVERIFY(!refused.supported());
    QTest::qWait(200);
    QCOMPARE(older.countOf(get), 1);

    // Gone away: the retry stops with the connection, and a reconnect asks anew.
    ScriptedSpeechBackend dropped;
    dropped.settingsError = QStringLiteral("ERR_INTERNAL");
    mr::SpeechController offline;
    offline.setSettingsRetryDelayMs(20);
    offline.setBackend(&dropped);
    QTRY_VERIFY(dropped.countOf(get) >= 1);
    dropped.connected = false;
    Q_EMIT dropped.connectionChanged();
    const int beforeDrop = dropped.countOf(get);
    QTest::qWait(200);
    QCOMPARE(dropped.countOf(get), beforeDrop);
}

void SpeechTests::controller_errorReasons_data()
{
    QTest::addColumn<QString>("code");
    QTest::addColumn<QString>("reason");
    QTest::newRow("not configured") << "ERR_SPEECH_NOT_CONFIGURED" << QString::fromUtf8("在线语音尚未配置好");
    QTest::newRow("auth") << "ERR_SPEECH_AUTH" << QString::fromUtf8("密钥无效");
    QTest::newRow("quota") << "ERR_SPEECH_QUOTA" << QString::fromUtf8("服务额度不足或请求过于频繁");
    QTest::newRow("network") << "ERR_SPEECH_NETWORK" << QString::fromUtf8("暂时无法使用语音服务");
    QTest::newRow("timeout") << "ERR_SPEECH_TIMEOUT" << QString::fromUtf8("等待语音服务超时");
    QTest::newRow("format") << "ERR_SPEECH_FORMAT" << QString::fromUtf8("返回的声音无法播放");
    QTest::newRow("disabled") << "ERR_SPEECH_DISABLED" << QString::fromUtf8("在线语音已被禁用");
    QTest::newRow("refused path") << "DESKTOP_AUDIO_REJECTED" << QString::fromUtf8("返回的声音无法播放");
    QTest::newRow("older collector") << "ERR_UNKNOWN_MESSAGE" << QString::fromUtf8("当前后台服务版本不支持在线语音");
    QTest::newRow("anything else") << "ERR_INTERNAL" << QString::fromUtf8("语音请求未完成");
}

void SpeechTests::controller_errorReasons()
{
    QFETCH(QString, code);
    QFETCH(QString, reason);
    QCOMPARE(mr::SpeechController::errorReason(code), reason);
    QCOMPARE(mr::TtsService::fallbackToast(code),
             QString::fromUtf8("在线语音暂不可用（%1），将尝试用本机语音播报").arg(reason));
}

void SpeechTests::controller_syncsTheVoiceButNeverTheService()
{
    ScriptedSpeechBackend backend;
    mr::SpeechController speech;
    speech.setBackend(&backend);
    QTRY_VERIFY(speech.available());

    // Same service, other voice: the voice alone is sent, once.
    speech.setSelectedVoice(QStringLiteral("azure:zh-CN-YunxiNeural"));
    const QList<QJsonObject> expected{
        QJsonObject{{QStringLiteral("voice"), QStringLiteral("zh-CN-YunxiNeural")}}};
    QCOMPARE(backend.payloadsOf(QStringLiteral("UpdateSpeechSettings")), expected);
    QTRY_VERIFY(!speech.busy());
    // The scripted Collector still says Xiaoxiao: no second attempt.
    QCOMPARE(backend.countOf(QStringLiteral("UpdateSpeechSettings")), 1);
    QVERIFY(speech.resultText().isEmpty());

    // Another service: nothing is sent (that would delete the stored key).
    speech.setSelectedVoice(QStringLiteral("openai:alloy"));
    speech.setSelectedVoice(QStringLiteral("local:Microsoft Huihui Desktop"));
    speech.setSelectedVoice(QStringLiteral("azure:zh-CN-XiaoxiaoNeural"));
    QTest::qWait(20);
    QCOMPARE(backend.countOf(QStringLiteral("UpdateSpeechSettings")), 1);
}

void SpeechTests::controller_retriesAVoiceSyncTheCollectorCouldNotTake()
{
    ScriptedSpeechBackend backend;
    mr::SpeechController speech;
    speech.setBackend(&backend);
    QTRY_VERIFY(speech.available());
    const QString update = QStringLiteral("UpdateSpeechSettings");

    // The Collector was busy: not a verdict on the voice, so the next reload tries again.
    backend.settingsError = QStringLiteral("ERR_BUSY");
    speech.setSelectedVoice(QStringLiteral("azure:zh-CN-YunxiNeural"));
    QTRY_VERIFY(!speech.busy());
    QCOMPARE(backend.countOf(update), 1);
    backend.settingsError.clear();
    speech.refresh();
    QTRY_COMPARE(backend.countOf(update), 2);
    QTRY_VERIFY(!speech.busy());
    const QJsonObject yunxi{{QStringLiteral("voice"), QStringLiteral("zh-CN-YunxiNeural")}};
    QCOMPARE(backend.payloadsOf(update).constLast(), yunxi);
    // Synced now: a further reload sends nothing.
    speech.refresh();
    QTRY_VERIFY(!speech.busy());
    QTest::qWait(20);
    QCOMPARE(backend.countOf(update), 2);

    // A refusal is a verdict: the same voice is not offered again.
    backend.settingsError = QStringLiteral("ERR_BAD_REQUEST");
    speech.setSelectedVoice(QStringLiteral("azure:zh-CN-XiaoyiNeural"));
    QTRY_VERIFY(!speech.busy());
    QCOMPARE(backend.countOf(update), 3);
    backend.settingsError.clear();
    speech.refresh();
    QTRY_VERIFY(!speech.busy());
    QTest::qWait(20);
    QCOMPARE(backend.countOf(update), 3);
    QVERIFY(speech.resultText().isEmpty());
}

void SpeechTests::controller_describesTargetsWithoutGuessing()
{
    ScriptedSpeechBackend backend;
    mr::SpeechController speech;
    speech.setBackend(&backend);
    QTRY_VERIFY(speech.available());
    const QString azure = QStringLiteral("azure");
    const QString openai = QStringLiteral("openai_compatible");
    // The saved target: the Collector's own host name.
    QCOMPARE(speech.describeTarget(azure, QStringLiteral(" EASTASIA "), {}),
             QStringLiteral("eastasia.azure-speech.invalid"));
    // A draft: never a host name made up on this side.
    QCOMPARE(speech.describeTarget(azure, QStringLiteral("westus"), {}),
             QString::fromUtf8("微软 Azure 语音（westus 区域）"));
    QCOMPARE(speech.describeTarget(azure, {}, {}), QString::fromUtf8("微软 Azure 语音服务"));
    QCOMPARE(speech.describeTarget(openai, {}, QStringLiteral("https://tts.example.org/v1/")),
             QStringLiteral("tts.example.org"));
    QCOMPARE(speech.describeTarget(openai, {}, QStringLiteral("not a url")),
             QString::fromUtf8("你填写的地址"));
    QCOMPARE(mr::SpeechController::hostOfUrl(QStringLiteral("ftp://x.example/")), QString());
    QCOMPARE(mr::SpeechController::providerOfVoiceId(QStringLiteral("openai:nova")), openai);
    QCOMPARE(mr::SpeechController::voiceIdFor(openai, QStringLiteral(" nova ")), QStringLiteral("openai:nova"));
    QCOMPARE(mr::SpeechController::voiceIdFor(QStringLiteral("none"), QStringLiteral("x")), QString());
}

// Review K2-5: a key is bound to the Azure region or the whole OpenAI-compatible
// address (OnlineSpeechClient.KeyBinding); a draft for another one does not keep it.
void SpeechTests::controller_tellsWhetherADraftKeepsTheKey()
{
    const QString azure = QStringLiteral("azure");
    const QString openai = QStringLiteral("openai_compatible");
    MockFixture az(azure);
    QVERIFY(az.loaded());
    QVERIFY(az.speech.draftInForce(azure, QStringLiteral(" EastAsia "), {}));
    QVERIFY(!az.speech.draftInForce(azure, QStringLiteral("japaneast"), {}));
    QVERIFY(!az.speech.draftInForce(openai, {}, QStringLiteral("https://api.example.com/v1")));

    MockFixture compatible(QStringLiteral("openai"));
    QVERIFY(compatible.loaded());
    QVERIFY(compatible.speech.draftInForce(openai, {}, QStringLiteral(" https://api.example.com/v1/ ")));
    QVERIFY(!compatible.speech.draftInForce(openai, {}, QStringLiteral("https://tts.example.org/v1")));
    QVERIFY(!compatible.speech.draftInForce(azure, QStringLiteral("eastasia"), {}));
}

// Review K2-5: editing the region or the address without a new key clears the stored key
// on 保存, so the key field and the hint say so instead of offering to keep it.
void SpeechTests::panel_aDraftForAnotherTargetDoesNotPromiseTheKey()
{
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    mrtest::registerSourceQmlComponents();
    MockFixture fixture(QStringLiteral("azure"));
    QVERIFY(fixture.loaded());
    QVERIFY(fixture.speech.hasKey());
    mrtest::QmlComponentScene scene;
    scene.engine.rootContext()->setContextProperty(QStringLiteral("App"), QVariantMap{{QStringLiteral("dark"), false}});
    scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
    scene.engine.rootContext()->setContextProperty(QStringLiteral("Speech"), &fixture.speech);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 900; height: 760; visible: true
    OnlineSpeechPanel { width: 860; speech: Speech; voiceId: "azure:zh-CN-XiaoxiaoNeural" }
})", QStringLiteral("/components/OnlineSpeechProbe.qml")), qPrintable(scene.errors));
    const auto find = [&scene](const char *name) {
        return scene.root->findChild<QQuickItem *>(QString::fromLatin1(name));
    };
    QQuickItem *panel = find("onlineSpeechCard");
    QQuickItem *region = find("onlineSpeechRegionField");
    QQuickItem *key = find("onlineSpeechKeyField");
    QQuickItem *hint = find("onlineSpeechRebindHint");
    QVERIFY(panel && region && key && hint);
    QTRY_VERIFY(panel->property("keyStored").toBool());
    QCOMPARE(key->property("placeholderText").toString(), QString::fromUtf8("留空则保留已保存的密钥"));
    QVERIFY(!hint->isVisible());

    // The same region typed differently is still the one in force.
    region->setProperty("text", QStringLiteral(" EastAsia "));
    QVERIFY(panel->property("keyStored").toBool());
    // Another region: 保存 without a key would clear it.
    region->setProperty("text", QStringLiteral("japaneast"));
    QVERIFY(!panel->property("keyStored").toBool());
    QCOMPARE(key->property("placeholderText").toString(), QString::fromUtf8("粘贴你的密钥"));
    QVERIFY(hint->isVisible());
}

void SpeechTests::mock_writesASilentWaveIntoTtsCache()
{
    QTemporaryDir data;
    mr::MockBackend backend;
    backend.setDataDirectory(data.path());
    backend.setSpeechFixture(QStringLiteral("azure"));

    QVariantMap first;
    backend.synthesizeSpeech(QString::fromUtf8("匹配成功"), 100, false)->whenDone(&backend,
        [&first](bool ok, const QVariantMap &payload, const QString &, const QString &) {
            QVERIFY(ok);
            first = payload;
        });
    QTRY_VERIFY(!first.isEmpty());
    const QString path = first.value(QStringLiteral("audio_path")).toString();
    static const QRegularExpression cacheFileName(QStringLiteral("^[0-9a-f]{64}\\.wav$"));
    QVERIFY2(QFileInfo(path).fileName().contains(cacheFileName),
             qPrintable(path));
    QCOMPARE(first.value(QStringLiteral("from_cache")).toBool(), false);
    QCOMPARE(first.value(QStringLiteral("provider")).toString(), QStringLiteral("azure"));
    const mr::SpeechAudioCheck check = mr::checkSpeechAudioFile(
        path, data.filePath(QStringLiteral("mentor_recorder.db")));
    QVERIFY2(check.ok, qPrintable(check.reason));
    QCOMPARE(check.durationMs, 300);

    // The status the Desktop reads names the same directory.
    QVariantMap status;
    backend.getStatus()->whenDone(&backend, [&status](bool, const QVariantMap &payload, const QString &, const QString &) {
        status = payload;
    });
    QTRY_VERIFY(!status.isEmpty());
    QCOMPARE(QDir::cleanPath(QFileInfo(QDir::fromNativeSeparators(
                 status.value(QStringLiteral("database_path")).toString())).absolutePath()),
             QDir::cleanPath(data.path()));

    // Same sentence again: from the cache. The failing fixture refuses.
    QVariantMap second;
    backend.synthesizeSpeech(QString::fromUtf8("匹配成功"), 100, false)->whenDone(&backend,
        [&second](bool, const QVariantMap &payload, const QString &, const QString &) { second = payload; });
    QTRY_VERIFY(!second.isEmpty());
    QCOMPARE(second.value(QStringLiteral("from_cache")).toBool(), true);

    // A cache that cannot be written is a local failure, not unplayable audio: as the
    // Collector, ERR_INTERNAL with reason CACHE_WRITE and the general sentence (audit F-1).
    const QString cache = data.filePath(QStringLiteral("tts-cache"));
    QVERIFY(QDir(cache).removeRecursively());
    {
        QFile blocker(cache);
        QVERIFY(blocker.open(QIODevice::WriteOnly));
    }
    QString cacheCode;
    QString cacheMessage;
    QVariantMap cacheDetails;
    mr::BackendReply *unwritable = backend.synthesizeSpeech(QString::fromUtf8("进入副本"), 100, false);
    unwritable->whenDone(&backend,
        [&, unwritable](bool, const QVariantMap &, const QString &error, const QString &message) {
            cacheCode = error;
            cacheMessage = message;
            cacheDetails = unwritable->errorDetails();
        });
    QTRY_COMPARE(cacheCode, QStringLiteral("ERR_INTERNAL"));
    QCOMPARE(cacheDetails.value(QStringLiteral("reason")).toString(), QStringLiteral("CACHE_WRITE"));
    QCOMPARE(cacheMessage, QString::fromUtf8("在线语音出错。"));
    QVERIFY(QFile::remove(cache));

    backend.setSpeechFixture(QStringLiteral("fail"));
    QString code;
    backend.synthesizeSpeech(QStringLiteral("x"), 100, false)->whenDone(&backend,
        [&code](bool, const QVariantMap &, const QString &error, const QString &) { code = error; });
    QTRY_COMPARE(code, QStringLiteral("ERR_SPEECH_NETWORK"));

    backend.setSpeechFixture(QStringLiteral("unconfigured"));
    code.clear();
    backend.synthesizeSpeech(QStringLiteral("x"), 100, false)->whenDone(&backend,
        [&code](bool, const QVariantMap &, const QString &error, const QString &) { code = error; });
    QTRY_COMPARE(code, QStringLiteral("ERR_SPEECH_NOT_CONFIGURED"));
}


MR_DESKTOP_TEST_SUITE(Speech)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    // Keep the developer's real desktop.ini untouched.
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    SpeechTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "SpeechTests.moc"
