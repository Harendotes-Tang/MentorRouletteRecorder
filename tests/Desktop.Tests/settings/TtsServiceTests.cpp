// ---------------------------------------------------------------------------
// tst_ttsservice - template substitution and rate/volume mapping.
// AppController's announcements are in RunAnnouncementTests.cpp.
//
// Nothing here may produce sound: the pure helpers are static, and the
// announcement path is observed through TtsService::spoke(). Whatever does speak
// - a TtsService, or the one inside an AppController - is given Qt's silent "mock"
// engine; a test that makes it speak is skipped where that plugin is missing,
// never run on the machine's own voice (review S33-10).
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "SilentSpeechSupport.h"
#include "LiveEventFixture.h"
#include "TestCollectorGuard.h"
#include "AppSettings.h"
#include "TtsService.h"

#include <QGuiApplication>
#include <QTextToSpeech>
#include <QStandardPaths>
#include <QSignalSpy>
#include <QTest>
#include <QScopeGuard>

namespace {
class TtsServiceTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void render_substitutesKnownPlaceholdersOnly();
    void rateAndVolume_mapAndClamp();
    void announce_usesTemplatesAndHonoursMasterSwitch();
    void preview_speaksEvenWhenTheMasterSwitchIsOff();
    void tts_voiceIsOnlyReconfiguredWhileTheEngineIsReady();
    void tts_switchingAnnouncementsOffLetsAStartedPreviewFinish();
    void tts_aPreviewKeepsTheAnnouncementsWaitingBehindIt();
    void voices_areListedChineseFirstWithReadableLabels();
    void savedVoice_fallsBackToTheDefaultWhenItCannotBeUsed();
    void setVoice_persistsLocalChoicesAndIgnoresOtherProviders();
};
} // namespace

void TtsServiceTests::render_substitutesKnownPlaceholdersOnly()
{
    QVariantMap values;
    values.insert(QStringLiteral("duty"), QString::fromUtf8("天狼星灯塔"));
    values.insert(QStringLiteral("progress"), 1446);
    values.insert(QStringLiteral("remaining"), 554);

    QCOMPARE(mr::TtsService::render(QString::fromUtf8("进入 {duty}"), values),
             QString::fromUtf8("进入 天狼星灯塔"));
    QCOMPARE(mr::TtsService::render(
                 QString::fromUtf8("导随完成，当前 {progress} 次，剩余 {remaining}"), values),
             QString::fromUtf8("导随完成，当前 1446 次，剩余 554"));

    // No placeholder at all: the template is returned untouched.
    QCOMPARE(mr::TtsService::render(QString::fromUtf8("指导者任务匹配成功"), values),
             QString::fromUtf8("指导者任务匹配成功"));

    // An unknown placeholder stays visible instead of turning into an empty
    // string, so a typo in the settings page is obvious when it is spoken.
    QCOMPARE(mr::TtsService::render(QStringLiteral("{duty}/{typo}"), values),
             QString::fromUtf8("天狼星灯塔/{typo}"));

    // One pass over the template, never over the result: a duty name that
    // happens to contain a placeholder is spoken as it is written. Replacing
    // key by key over the growing output would substitute it a second time,
    // which is a template injection through a name the Collector received
    // from the network.
    QVariantMap hostile = values;
    hostile.insert(QStringLiteral("duty"), QStringLiteral("{progress}"));
    QCOMPARE(mr::TtsService::render(QStringLiteral("{duty}"), hostile),
             QStringLiteral("{progress}"));

    // An opening brace with no closing one is text, not a broken placeholder.
    QCOMPARE(mr::TtsService::render(QString::fromUtf8("剩余 {remaining"), values),
             QString::fromUtf8("剩余 {remaining"));

    QCOMPARE(mr::TtsService::render(QString(), values), QString());
}

void TtsServiceTests::rateAndVolume_mapAndClamp()
{
    QCOMPARE(mr::TtsService::rateFromPercent(100), 0.0);
    QCOMPARE(mr::TtsService::rateFromPercent(50), -0.5);
    QCOMPARE(mr::TtsService::rateFromPercent(200), 1.0);
    QCOMPARE(mr::TtsService::rateFromPercent(150), 0.5);
    // Out of range on both ends clamps into [-1, 1] rather than wrapping.
    QCOMPARE(mr::TtsService::rateFromPercent(500), 1.0);
    QCOMPARE(mr::TtsService::rateFromPercent(-400), -1.0);

    QCOMPARE(mr::TtsService::volumeFromPercent(0), 0.0);
    QCOMPARE(mr::TtsService::volumeFromPercent(80), 0.8);
    QCOMPARE(mr::TtsService::volumeFromPercent(100), 1.0);
    QCOMPARE(mr::TtsService::volumeFromPercent(140), 1.0);
    QCOMPARE(mr::TtsService::volumeFromPercent(-20), 0.0);
}

void TtsServiceTests::announce_usesTemplatesAndHonoursMasterSwitch()
{
    mr::AppSettings settings;
    const bool wasEnabled = settings.ttsEnabled();
    const QString savedEntered = settings.templateEntered();
    settings.setTtsEnabled(true);
    settings.setTemplateEntered(QString::fromUtf8("进入 {duty}"));

    mr::TtsService service(&settings, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(&service);
    QSignalSpy spy(&service, &mr::TtsService::spoke);

    QVariantMap values;
    values.insert(QStringLiteral("duty"), QString::fromUtf8("石卫塔"));
    service.announce(QStringLiteral("entered"), values);

    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("entered"));
    QCOMPARE(spy.at(0).at(1).toString(), QString::fromUtf8("进入 石卫塔"));

    // An unknown kind has no template, so nothing is announced.
    service.announce(QStringLiteral("no-such-kind"), values);
    QCOMPARE(spy.count(), 1);

    settings.setTtsEnabled(false);
    service.announce(QStringLiteral("entered"), values);
    QCOMPARE(spy.count(), 1);

    settings.setTtsEnabled(wasEnabled);
    settings.setTemplateEntered(savedEntered);
}

void TtsServiceTests::preview_speaksEvenWhenTheMasterSwitchIsOff()
{
    mr::AppSettings settings;
    const bool wasEnabled = settings.ttsEnabled();
    const QString savedCompleted = settings.templateCompleted();
    settings.setTtsEnabled(false);
    settings.setTemplateCompleted(
        QString::fromUtf8("导随完成，当前 {progress} 次，剩余 {remaining}"));

    mr::TtsService service(&settings, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(&service);
    QSignalSpy spy(&service, &mr::TtsService::spoke);

    service.preview(QStringLiteral("completed"));
    QCOMPARE(spy.count(), 1);
    const QString spoken = spy.at(0).at(1).toString();
    QVERIFY(spoken.startsWith(QString::fromUtf8("导随完成，当前 ")));
    QVERIFY(!spoken.contains(QLatin1Char('{')));

    settings.setTtsEnabled(wasEnabled);
    settings.setTemplateCompleted(savedCompleted);
}

/// The SAPI plugin declares itself Ready inside setVoice and starts the next
/// queued utterance, so re-applying the selection on a Speaking stateChanged
/// cuts the line that is playing off mid-word.
void TtsServiceTests::tts_voiceIsOnlyReconfiguredWhileTheEngineIsReady()
{
    QVERIFY(mr::TtsService::voiceApplicableInState(int(QTextToSpeech::Ready)));
    QVERIFY(!mr::TtsService::voiceApplicableInState(int(QTextToSpeech::Speaking)));
    QVERIFY(!mr::TtsService::voiceApplicableInState(int(QTextToSpeech::Paused)));
    QVERIFY(!mr::TtsService::voiceApplicableInState(int(QTextToSpeech::Error)));
    QVERIFY(!mr::TtsService::voiceApplicableInState(int(QTextToSpeech::Synthesizing)));
}

/// Switching 播报 off stops the announcements the engine is saying, but a 试听
/// that is already playing answers a click and plays to its end (review V4-4).
/// On Qt's mock engine, which says a word every 100 ms and plays no sound.
void TtsServiceTests::tts_switchingAnnouncementsOffLetsAStartedPreviewFinish()
{
    mr::AppSettings settings;
    const bool wasEnabled = settings.ttsEnabled();
    const QString savedVoice = settings.ttsVoice();
    const QString savedFinished = settings.templateFinished();
    const auto restore = qScopeGuard([&settings, wasEnabled, savedVoice, savedFinished] {
        settings.setTtsEnabled(wasEnabled);
        settings.setTtsVoice(savedVoice);
        settings.setTemplateFinished(savedFinished);
    });
    const QString longLine = QStringLiteral("one two three four five six seven eight nine ten");
    settings.setTtsEnabled(true);
    settings.setTtsVoice(QString());
    settings.setTemplateFinished(longLine);

    mr::TtsService tts(&settings, nullptr, mr::TtsService::EngineMode::Mock);
    MR_REQUIRE_SILENT_SPEECH(&tts);
    auto *engine = tts.findChild<QTextToSpeech *>();
    QTRY_COMPARE(engine->state(), QTextToSpeech::Ready);

    // A 试听 is playing when 播报 goes off: it goes on to its end.
    tts.preview(QStringLiteral("finished"));
    QTRY_COMPARE(engine->state(), QTextToSpeech::Speaking);
    settings.setTtsEnabled(false);
    QTest::qWait(100);
    QCOMPARE(engine->state(), QTextToSpeech::Speaking);
    QTRY_COMPARE_WITH_TIMEOUT(engine->state(), QTextToSpeech::Ready, 5000);

    // An announcement is playing: it stops at once.
    settings.setTtsEnabled(true);
    tts.announceText(QStringLiteral("entered"), longLine);
    QTRY_COMPARE(engine->state(), QTextToSpeech::Speaking);
    settings.setTtsEnabled(false);
    QTest::qWait(50);
    QCOMPARE(engine->state(), QTextToSpeech::Ready);

    // An announcement waits behind the 试听 inside the engine, which cannot drop
    // it alone: the announcements are what switching off is for, so it stops.
    settings.setTtsEnabled(true);
    tts.preview(QStringLiteral("finished"));
    tts.announceText(QStringLiteral("entered"), longLine);
    QTRY_COMPARE(engine->state(), QTextToSpeech::Speaking);
    settings.setTtsEnabled(false);
    QTest::qWait(50);
    QCOMPARE(engine->state(), QTextToSpeech::Ready);
}

/// A 试听 cuts off the line being said, as a click asks, but the run announcements
/// waiting behind it in the engine are said after it, as on the online route
/// (review 2026-12-16, 4.2): QTextToSpeech::say() drops everything the engine holds.
void TtsServiceTests::tts_aPreviewKeepsTheAnnouncementsWaitingBehindIt()
{
    mr::AppSettings settings;
    const bool wasEnabled = settings.ttsEnabled();
    const QString savedVoice = settings.ttsVoice();
    const QString savedFinished = settings.templateFinished();
    const auto restore = qScopeGuard([&settings, wasEnabled, savedVoice, savedFinished] {
        settings.setTtsEnabled(wasEnabled);
        settings.setTtsVoice(savedVoice);
        settings.setTemplateFinished(savedFinished);
    });
    settings.setTtsEnabled(true);
    settings.setTtsVoice(QString());
    settings.setTemplateFinished(QStringLiteral("preview line"));

    mr::TtsService tts(&settings, nullptr, mr::TtsService::EngineMode::Mock);
    MR_REQUIRE_SILENT_SPEECH(&tts);
    auto *engine = tts.findChild<QTextToSpeech *>();
    QTRY_COMPARE(engine->state(), QTextToSpeech::Ready);
    QStringList words;
    connect(engine, &QTextToSpeech::sayingWord, &tts,
            [&words](const QString &word, qsizetype, qsizetype, qsizetype) { words.append(word); });

    tts.announceText(QStringLiteral("matched"), QStringLiteral("alpha one two three"));
    tts.announceText(QStringLiteral("entered"), QStringLiteral("bravo four five"));
    QTRY_COMPARE(engine->state(), QTextToSpeech::Speaking);
    tts.preview(QStringLiteral("finished"));
    QTRY_VERIFY_WITH_TIMEOUT(words.contains(QStringLiteral("five")), 5000);
    QVERIFY2(words.indexOf(QStringLiteral("preview")) >= 0
                 && words.indexOf(QStringLiteral("preview")) < words.indexOf(QStringLiteral("bravo")),
             qPrintable(words.join(QLatin1Char(' '))));
    QTRY_COMPARE_WITH_TIMEOUT(engine->state(), QTextToSpeech::Ready, 5000);
    // Said once: nothing is put back twice.
    QCOMPARE(words.count(QStringLiteral("bravo")), 1);
}

namespace {

QList<mr::TtsService::VoiceEntry> sampleVoices()
{
    return {
        {.name=QStringLiteral("Microsoft David Desktop"), .locale=QLocale(QLocale::English, QLocale::UnitedStates),
         .gender=QVoice::Male},
        {.name=QStringLiteral("Microsoft Huihui Desktop"), .locale=QLocale(QLocale::Chinese, QLocale::China),
         .gender=QVoice::Female},
        {.name=QStringLiteral("Microsoft Hanhan Desktop"), .locale=QLocale(QLocale::Chinese, QLocale::Taiwan),
         .gender=QVoice::Female},
        {.name=QStringLiteral("Microsoft Kangkang Desktop"), .locale=QLocale(QLocale::Chinese, QLocale::China),
         .gender=QVoice::Male},
        {.name=QStringLiteral("Neutral"), .locale=QLocale(QLocale::Chinese, QLocale::China), .gender=QVoice::Unknown},
    };
}

} // namespace

/// Settings · 播报 lists the machine's voices with the Chinese ones on top - the
/// mainland's first, then Chinese of other territories - each with an id the
/// choice is stored under. (The interface language decides the language on top;
/// LanguageManagerTests covers the others.)
void TtsServiceTests::voices_areListedChineseFirstWithReadableLabels()
{
    const auto ordered = mr::TtsService::orderVoices(sampleVoices());
    QStringList names;
    for (const auto &voice : ordered)
        names.append(voice.name);
    QCOMPARE(names, (QStringList{QStringLiteral("Microsoft Huihui Desktop"),
                                 QStringLiteral("Microsoft Kangkang Desktop"),
                                 QStringLiteral("Neutral"),
                                 QStringLiteral("Microsoft Hanhan Desktop"),
                                 QStringLiteral("Microsoft David Desktop")}));

    const QVariantList rows = mr::TtsService::describeVoices(ordered);
    QCOMPARE(rows.size(), 5);
    const QVariantMap first = rows.first().toMap();
    QCOMPARE(first.value(QStringLiteral("id")).toString(),
             QStringLiteral("local:Microsoft Huihui Desktop"));
    QCOMPARE(first.value(QStringLiteral("name")).toString(),
             QStringLiteral("Microsoft Huihui Desktop"));
    QCOMPARE(first.value(QStringLiteral("label")).toString(),
             QString::fromUtf8("Microsoft Huihui Desktop（中文 · 女声）"));
    QCOMPARE(first.value(QStringLiteral("locale")).toString(), QStringLiteral("zh-CN"));
    QCOMPARE(first.value(QStringLiteral("provider")).toString(), QStringLiteral("local"));
    QCOMPARE(rows.at(1).toMap().value(QStringLiteral("label")).toString(),
             QString::fromUtf8("Microsoft Kangkang Desktop（中文 · 男声）"));
    // No gender: only the language is said.
    QCOMPARE(rows.at(2).toMap().value(QStringLiteral("label")).toString(),
             QString::fromUtf8("Neutral（中文）"));
    QCOMPARE(rows.at(4).toMap().value(QStringLiteral("label")).toString(),
             QString::fromUtf8("Microsoft David Desktop（英语 · 男声）"));
    // Chinese outside the mainland names its territory.
    QVERIFY(rows.at(3).toMap().value(QStringLiteral("label")).toString()
                .startsWith(QString::fromUtf8("Microsoft Hanhan Desktop（中文 · ")));
    QCOMPARE(mr::TtsService::localVoiceId(QStringLiteral("X")), QStringLiteral("local:X"));
}

/// Anything that does not name an installed local voice means "use today's
/// default" - never an error, never silence.
void TtsServiceTests::savedVoice_fallsBackToTheDefaultWhenItCannotBeUsed()
{
    const auto ordered = mr::TtsService::orderVoices(sampleVoices());
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("local:Microsoft Kangkang Desktop")), 1);
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("local:Microsoft David Desktop")), 4);
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QString()), -1);
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("local:")), -1);
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("local:Uninstalled Voice")), -1);
    // A bare name is not an id.
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("Microsoft Huihui Desktop")), -1);
    // An online voice is not a local one: the engine uses its default voice,
    // which is also what an online sentence falls back to.
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("azure:zh-CN-XiaoxiaoNeural")), -1);
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("openai:alloy")), -1);
    QCOMPARE(mr::TtsService::savedVoiceIndex({}, QStringLiteral("local:Microsoft Huihui Desktop")), -1);
}

void TtsServiceTests::setVoice_persistsLocalChoicesAndIgnoresOtherProviders()
{
    mr::AppSettings settings;
    const QString saved = settings.ttsVoice();
    // Restored however the test ends: the INI is shared by the whole binary.
    const auto restore = qScopeGuard([&settings, saved] { settings.setTtsVoice(saved); });
    settings.setTtsVoice(QString());

    mr::TtsService service(&settings);
    // Ids of no known provider, and prefixes without a name, are not stored.
    service.setVoice(QStringLiteral("google:cmn-CN-Standard-A"));
    QCOMPARE(settings.ttsVoice(), QString());
    service.setVoice(QStringLiteral("azure:"));
    QCOMPARE(settings.ttsVoice(), QString());
    service.setVoice(QStringLiteral("local:"));
    QCOMPARE(settings.ttsVoice(), QString());

    // Online voices (P4b) are stored as chosen; the local engine keeps its
    // default voice, which is what an online sentence falls back to.
    service.setVoice(QStringLiteral("azure:zh-CN-XiaoxiaoNeural"));
    QCOMPARE(settings.ttsVoice(), QStringLiteral("azure:zh-CN-XiaoxiaoNeural"));
    QVERIFY(service.onlineVoiceSelected());
    // No Collector offers online speech here, so the id in use stays local.
    QVERIFY(!service.voiceId().startsWith(QStringLiteral("azure:")));
    service.setVoice(QStringLiteral("openai:alloy"));
    QCOMPARE(settings.ttsVoice(), QStringLiteral("openai:alloy"));
    service.setVoice(QString());
    QVERIFY(!service.onlineVoiceSelected());

    // A voice that is not installed is stored (it may come back) but not used.
    service.setVoice(QStringLiteral("local:Uninstalled Voice"));
    QCOMPARE(settings.ttsVoice(), QStringLiteral("local:Uninstalled Voice"));
    QVERIFY(service.voiceId() != QLatin1String("local:Uninstalled Voice"));
    QVERIFY(service.voiceName() != QLatin1String("Uninstalled Voice"));

    // With a real engine on this machine, a listed voice is actually switched to,
    // and clearing the choice goes back to the default. A machine without an
    // engine, or one whose voice list is still arriving, only runs the part above.
    const bool settled = QTest::qWaitFor(
        [&service] { return !service.voices().isEmpty() || !service.isAvailable(); }, 5000);
    if (settled && service.isAvailable() && !service.voices().isEmpty()) {
        const QVariantMap last = service.voices().constLast().toMap();
        const QString id = last.value(QStringLiteral("id")).toString();
        service.setVoice(id);
        QCOMPARE(settings.ttsVoice(), id);
        QTRY_COMPARE_WITH_TIMEOUT(service.voiceName(), last.value(QStringLiteral("name")).toString(), 3000);
        QCOMPARE(service.voiceId(), id);

        service.setVoice(QString());
        QCOMPARE(settings.ttsVoice(), QString());
        QTRY_VERIFY_WITH_TIMEOUT(!service.voiceId().isEmpty(), 3000);
        QVERIFY(service.voiceId().startsWith(QStringLiteral("local:")));
    }
}

MR_DESKTOP_TEST_SUITE(TtsService)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    // Keep the developer's real desktop.ini untouched.
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    TtsServiceTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "TtsServiceTests.moc"
