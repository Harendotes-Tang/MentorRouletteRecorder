#include "TtsService.h"

#include "AppSettings.h"
#include "LanguageManager.h"
#include "SpeechController.h"
#include "SpeechPlayer.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QLocale>
#include <QLoggingCategory>
#include <QScopedValueRollback>
#include <QStringList>
#include <QTextToSpeech>
#include <QUrl>
#include <QVoice>

#include <algorithm>
#include <utility>

namespace {

Q_LOGGING_CATEGORY(lcTts, "mr.tts")

} // namespace

namespace mr {

TtsService::TtsService(AppSettings *settings, QObject *parent, EngineMode engineMode)
    : QObject(parent)
    , m_settings(settings)
{
    m_replyTimer.setSingleShot(true);
    connect(&m_replyTimer, &QTimer::timeout, this, [this] {
        if (m_phase != OnlinePhase::Synthesizing)
            return;
        // A late answer belongs to a sentence that has already been spoken.
        ++m_onlineGeneration;
        fallBackToLocal(QStringLiteral("ERR_SPEECH_TIMEOUT"));
    });
    m_localTimer.setSingleShot(true);
    connect(&m_localTimer, &QTimer::timeout, this, [this] {
        if (m_phase == OnlinePhase::SpeakingLocal)
            finishCurrent(false);
    });
    if (m_settings) {
        connect(m_settings, &AppSettings::ttsChanged, this, &TtsService::onSettingsChanged);
        m_announcementsEnabled = m_settings->ttsEnabled();
        m_onlineVoice = onlineVoiceSelected();
    }

    // The voice list was read once per process. A voice the player adds through
    // 「打开 Windows 语音设置」 is read when they come back to this tray-resident
    // app, not at its next start (review I4-4).
    if (auto *app = qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        connect(app, &QGuiApplication::applicationStateChanged, this,
                [this](Qt::ApplicationState state) {
                    if (state == Qt::ApplicationActive && languageVoiceMissing())
                        rescanVoices();
                });
    }

    // The status line and the voice labels are rebuilt for a language switch.
    onLanguageChanged(this, [this] {
        // 播报跟随界面语言: the new language's voices move to the top, and its
        // own saved voice (or its default) is chosen once the engine is idle.
        reorderVoices();
        m_voices = describeVoices(m_voiceEntries);
        m_allVoices.clear(); // the online rows' labels change too
        refreshAllVoices();
        if (m_engine) {
            m_voicePending = true;
            applyVoiceAndLevels();
        }
        Q_EMIT availabilityChanged();
    });

    if (engineMode == EngineMode::None) {
        m_statusText = [] { return tr("本机没有可用的系统语音，无法使用本机播报。"); };
        return;
    }
    if (QTextToSpeech::availableEngines().isEmpty()) {
        m_statusText = [] { return tr("本机没有可用的系统语音，无法使用本机播报。"); };
        qCInfo(lcTts) << "no speech engine available; announcements disabled";
        return;
    }

    auto *engine = engineMode == EngineMode::Mock ? new QTextToSpeech(QStringLiteral("mock"), this)
                                                  : new QTextToSpeech(this);
    if (engine->state() == QTextToSpeech::Error) {
        m_statusText = [reason = engine->errorString()] { return tr("无法启动本机语音：%1").arg(reason); };
        qCWarning(lcTts) << "engine error" << engine->errorString();
        delete engine;
        return;
    }

    m_engine = engine;

    // SAPI enumerates its voices asynchronously: right after the constructor the
    // engine is not yet Ready and availableVoices() is empty, so the selection is
    // re-applied every time the engine reports Ready.
    connect(engine, &QTextToSpeech::stateChanged, this,
            [this](QTextToSpeech::State) { handleEngineState(); });
    connect(engine, &QTextToSpeech::errorOccurred, this,
            [this](QTextToSpeech::ErrorReason, const QString &errorString) {
                m_errorText = errorString;
                qCWarning(lcTts) << "engine error" << errorString;
                handleEngineState();
            });
    // The engine moved on to the next line it held. Its ids cannot be matched with
    // enqueue()'s (Qt restarts one count and not the other), so the lines are counted.
    connect(engine, &QTextToSpeech::aboutToSynthesize, this, [this](qsizetype) {
        if (!m_feedingEngine && !m_localWaiting.isEmpty())
            m_localWaiting.removeFirst();
    });

    handleEngineState();
}

TtsService::~TtsService()
{
    // Nothing may call back into a half-destroyed service.
    ++m_onlineGeneration;
    m_replyTimer.stop();
    m_localTimer.stop();
    if (m_player)
        m_player->disconnect(this);
}

void TtsService::onSettingsChanged()
{
    const QString before = voiceId();
    // Announcements switched off, or the voice moved off the online service:
    // the sentences still waiting are no longer wanted, and saying "在线语音暂
    // 不可用" about them would blame a failure on the player's own choice
    // (review OJ-4). The engine's own queue of announcements goes too - unless
    // all the engine holds is a 试听 already playing, which plays on (V4-4).
    const bool enabled = !m_settings || m_settings->ttsEnabled();
    const bool online = onlineVoiceSelected();
    if (m_announcementsEnabled && !enabled) {
        dropOnline(/*includeTests=*/false);
        if (m_engine && !m_engineHoldsOnlyTest) {
            m_localWaiting.clear();
            m_engine->stop();
        }
    } else if (m_onlineVoice && !online) {
        dropOnline(/*includeTests=*/true);
    }
    m_announcementsEnabled = enabled;
    m_onlineVoice = online;
    applyVoiceAndLevels();
    if (m_speech && m_settings)
        m_speech->setSelectedVoice(m_settings->ttsVoice());
    refreshAllVoices();
    // applyVoiceAndLevels announces this itself when there is an engine.
    if (!m_engine && voiceId() != before)
        Q_EMIT availabilityChanged();
}

void TtsService::refreshAllVoices()
{
    QVariantList rows = m_voices;
    if (m_speech)
        rows.append(m_speech->voiceRows(m_settings ? m_settings->ttsVoice() : QString()));
    if (rows == m_allVoices)
        return;
    m_allVoices = rows;
    Q_EMIT voicesChanged();
}

bool TtsService::isAvailable() const
{
    return m_engine != nullptr && m_errorText.isEmpty()
           && m_engine->state() != QTextToSpeech::Error;
}

void TtsService::handleEngineState()
{
    if (!m_engine)
        return;

    const QTextToSpeech::State state = m_engine->state();
    // Ready comes only once the engine's queue is empty (QTextToSpeechPrivate::updateState).
    if (state == QTextToSpeech::Ready || state == QTextToSpeech::Error)
        m_localWaiting.clear();
    noteLocalEngineState(static_cast<int>(state));
    if (state == QTextToSpeech::Ready || state == QTextToSpeech::Speaking) {
        // Ready is the first moment the voice list is trustworthy, and it is
        // the only point at which a zh-CN voice that SAPI enumerated late can
        // still be picked. A recovered engine also clears the old error text.
        m_errorText.clear();
    }
    applyVoiceAndLevels();
}

bool TtsService::voiceApplicableInState(int state)
{
    // Ready and nothing else. Speaking and Synthesizing are the states the
    // engine is in while a line is being produced, Paused holds one, and Error
    // means there is nothing to configure.
    return state == static_cast<int>(QTextToSpeech::Ready);
}

void TtsService::rescanVoices()
{
    if (!m_engine)
        return;
    m_voiceListStale = true;
    m_voicePending = true;
    applyVoiceAndLevels();
}

void TtsService::refreshVoiceList()
{
    if (!m_engine || (!m_engineVoices.isEmpty() && !m_voiceListStale))
        return;
    m_voiceListStale = false;

    const QLocale before = m_engine->locale();
    const QList<QVoice> all = m_engine->findVoices();
    // findVoices() may have walked the engine through every locale.
    if (m_engine->locale() != before)
        m_engine->setLocale(before);
    if (all.isEmpty())
        return;

    QList<VoiceEntry> entries;
    entries.reserve(all.size());
    for (const QVoice &voice : all)
        entries.append({.name = voice.name(), .locale = voice.locale(), .gender = voice.gender()});
    m_voiceEntries = std::move(entries);
    m_engineVoices = all;
    reorderVoices();
    m_voices = describeVoices(m_voiceEntries);
    refreshAllVoices();
}

void TtsService::reorderVoices()
{
    if (m_voiceEntries.isEmpty())
        return;
    const QList<VoiceEntry> ordered = orderVoices(m_voiceEntries, speechLocale());

    // The same order for the QVoice objects: match each ordered entry back to
    // the first unused voice with its name and locale.
    QList<QVoice> engineOrdered;
    QList<bool> used(m_engineVoices.size(), false);
    for (const VoiceEntry &entry : ordered) {
        for (qsizetype index = 0; index < m_engineVoices.size(); ++index) {
            if (!used.at(index) && m_engineVoices.at(index).name() == entry.name
                && m_engineVoices.at(index).locale() == entry.locale) {
                used[index] = true;
                engineOrdered.append(m_engineVoices.at(index));
                break;
            }
        }
    }
    m_voiceEntries = ordered;
    m_engineVoices = std::move(engineOrdered);
    Q_EMIT voicesChanged();
}

void TtsService::applyDefaultVoice()
{
    // The list is ordered for the interface language (reorderVoices), so its
    // first voice is that language's when the machine has one, else zh-CN.
    if (!m_engineVoices.isEmpty()) {
        m_engine->setVoice(m_engineVoices.constFirst());
        m_voiceName = m_engineVoices.constFirst().name();
        return;
    }
    // No voice list (yet): prefer a zh-CN voice; fall back to whatever the
    // engine offers so the feature still works on an English-only install.
    const QLocale chinese(QLocale::Chinese, QLocale::China);
    if (m_engine->locale() != chinese) {
        const QList<QLocale> locales = m_engine->availableLocales();
        for (const QLocale &locale : locales) {
            if (locale.language() == QLocale::Chinese
                && locale.territory() == QLocale::China) {
                m_engine->setLocale(locale);
                break;
            }
        }
    }
    const QList<QVoice> voices = m_engine->availableVoices();
    if (!voices.isEmpty()) {
        m_engine->setVoice(voices.constFirst());
        m_voiceName = voices.constFirst().name();
    }
}

void TtsService::applyVoiceSelection()
{
    m_selecting = true;
    refreshVoiceList();

    const QString saved = m_settings ? m_settings->ttsVoice() : QString();
    const int index = savedVoiceIndex(m_voiceEntries, saved);
    if (index >= 0 && index < m_engineVoices.size()) {
        const QVoice &voice = m_engineVoices.at(index);
        m_engine->setVoice(voice);
        m_voiceName = voice.name();
    } else {
        // Nothing saved, a voice that has been uninstalled, or an online
        // voice: today's default, without complaint. It is also the voice an
        // online sentence falls back to.
        if (!saved.isEmpty())
            qCDebug(lcTts) << "saved voice not available, using the default";
        applyDefaultVoice();
    }
    m_voiceId = m_voiceName.isEmpty() ? QString() : localVoiceId(m_voiceName);
    // Only a completed selection counts: with no voice list yet the choice is
    // tried again at the next Ready.
    if (!m_voiceName.isEmpty())
        m_appliedVoiceSetting = saved;
    m_selecting = false;
}

void TtsService::applyVoiceAndLevels()
{
    if (!m_engine || m_selecting)
        return;

    // The voice and the locale are only ever changed while the engine is idle:
    // the SAPI plugin answers setVoice by declaring itself Ready and starting the
    // next queued utterance, which cuts the line being spoken off mid-word.
    const bool choiceChanged = m_settings && m_settings->ttsVoice() != m_appliedVoiceSetting;
    if (!voiceApplicableInState(static_cast<int>(m_engine->state()))) {
        // Remembered rather than forced: handleEngineState runs again on the
        // next state change, and the first Ready after this applies it. A new
        // choice from the settings page waits here too.
        m_voicePending = true;
    } else if (m_voicePending || m_voiceName.isEmpty() || choiceChanged) {
        applyVoiceSelection();
        m_voicePending = false;
    }

    const int ratePercent = m_settings ? m_settings->ttsRate() : 100;
    const int volumePercent = m_settings ? m_settings->ttsVolume() : 80;
    m_engine->setRate(rateFromPercent(ratePercent));
    m_engine->setVolume(volumeFromPercent(volumePercent));

    // The status text says what actually happened rather than a flat 已就绪:
    // an engine that errored, or one that has no voice to speak with, cannot
    // produce sound and the settings page must not claim otherwise.
    if (!m_errorText.isEmpty()) {
        m_statusText = [reason = m_errorText] { return tr("本机语音出错：%1").arg(reason); };
    } else if (m_engine->state() == QTextToSpeech::Error) {
        m_statusText = [reason = m_engine->errorString()] { return tr("本机语音出错：%1").arg(reason); };
    } else if (m_voiceName.isEmpty()) {
        m_statusText = [] { return tr("正在读取本机语音列表…"); };
    } else {
        m_statusText = [voice = m_voiceName] { return tr("本机语音可用 · %1").arg(voice); };
    }
    Q_EMIT
    availabilityChanged();
}

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------

QString TtsService::render(const QString &templateText, const QVariantMap &values)
{
    // One pass over the template, never over the substituted text: replacing
    // in a loop lets a value that happens to contain "{duty}" be substituted
    // again by the next key, which is a template injection through a duty name.
    QString out;
    out.reserve(templateText.size());
    qsizetype index = 0;
    while (index < templateText.size()) {
        const QChar character = templateText.at(index);
        if (character != QLatin1Char('{')) {
            out.append(character);
            ++index;
            continue;
        }
        const qsizetype close = templateText.indexOf(QLatin1Char('}'), index + 1);
        if (close < 0) {
            out.append(templateText.mid(index));
            break;
        }
        const QString key = templateText.mid(index + 1, close - index - 1);
        const auto it = values.constFind(key);
        // An unknown placeholder is copied through verbatim so a typo in the
        // settings page is audible instead of silently vanishing.
        out.append(it == values.constEnd() ? templateText.mid(index, close - index + 1)
                                           : it.value().toString());
        index = close + 1;
    }
    return out;
}

double TtsService::rateFromPercent(int percent)
{
    const double rate = (static_cast<double>(percent) - 100.0) / 100.0;
    return qBound(-1.0, rate, 1.0);
}

double TtsService::volumeFromPercent(int percent)
{
    return qBound(0.0, static_cast<double>(percent) / 100.0, 1.0);
}

namespace {

bool isMainlandChinese(const QLocale &locale)
{
    return locale.language() == QLocale::Chinese && locale.territory() == QLocale::China;
}

QString languageLabel(const QLocale &locale)
{
    switch (locale.language()) {
    case QLocale::Chinese:
        return isMainlandChinese(locale)
                   ? QCoreApplication::translate("mr::TtsService", "中文")
                   : QCoreApplication::translate("mr::TtsService", "中文 · %1").arg(locale.nativeTerritoryName());
    case QLocale::English:
        return QCoreApplication::translate("mr::TtsService", "英语");
    case QLocale::Japanese:
        return QCoreApplication::translate("mr::TtsService", "日语");
    case QLocale::Korean:
        return QCoreApplication::translate("mr::TtsService", "韩语");
    default:
        return locale.nativeLanguageName();
    }
}

QString genderLabel(QVoice::Gender gender)
{
    switch (gender) {
    case QVoice::Male:
        return QCoreApplication::translate("mr::TtsService", "男声");
    case QVoice::Female:
        return QCoreApplication::translate("mr::TtsService", "女声");
    default:
        return {};
    }
}

} // namespace

QString TtsService::localVoicePrefix()
{
    return QStringLiteral("local:");
}

QString TtsService::localVoiceId(const QString &name)
{
    return localVoicePrefix() + name;
}

QList<TtsService::VoiceEntry> TtsService::orderVoices(const QList<VoiceEntry> &voices,
                                                      const QLocale &preferred)
{
    // 0: the preferred language and territory, 1: the rest of that language,
    // 2: zh-CN (this program's own language), 3: everything else.
    const auto rank = [&preferred](const QLocale &locale) {
        if (locale.language() == preferred.language()) {
            return locale.territory() == preferred.territory()
                           || preferred.territory() == QLocale::AnyTerritory
                       ? 0
                       : 1;
        }
        return isMainlandChinese(locale) ? 2 : 3;
    };
    QList<VoiceEntry> ordered;
    ordered.reserve(voices.size());
    for (int group = 0; group < 4; ++group) {
        for (const VoiceEntry &voice : voices) {
            if (rank(voice.locale) == group)
                ordered.append(voice);
        }
    }
    return ordered;
}

bool TtsService::missesLanguage(const QList<VoiceEntry> &voices, const QLocale &preferred)
{
    if (voices.isEmpty())
        return false;
    return std::ranges::all_of(voices, [&preferred](const VoiceEntry &voice) {
        return voice.locale.language() != preferred.language();
    });
}

QLocale TtsService::speechLocale()
{
    return QLocale(LanguageManager::speechLocaleFor(LanguageManager::currentCode()));
}

bool TtsService::languageVoiceMissing() const
{
    return missesLanguage(m_voiceEntries, speechLocale());
}

void TtsService::openSpeechSettings()
{
    // A local settings page of Windows; nothing is fetched.
    QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:speech")));
}

QString TtsService::voiceLabel(const VoiceEntry &voice)
{
    QStringList details;
    const QString language = languageLabel(voice.locale);
    if (!language.isEmpty())
        details.append(language);
    const QString gender = genderLabel(voice.gender);
    if (!gender.isEmpty())
        details.append(gender);
    if (details.isEmpty())
        return voice.name;
    //: A voice name, then its language and gender.
    return tr("%1（%2）").arg(voice.name, details.join(QStringLiteral(" · ")));
}

QVariantList TtsService::describeVoices(const QList<VoiceEntry> &ordered)
{
    QVariantList rows;
    rows.reserve(ordered.size());
    for (const VoiceEntry &voice : ordered) {
        rows.append(QVariantMap{
            {QStringLiteral("id"), localVoiceId(voice.name)},
            {QStringLiteral("name"), voice.name},
            {QStringLiteral("label"), voiceLabel(voice)},
            {QStringLiteral("locale"), voice.locale.name(QLocale::TagSeparator::Dash)},
            {QStringLiteral("provider"), QStringLiteral("local")},
            {QStringLiteral("group"), QStringLiteral("local")},
        });
    }
    return rows;
}

int TtsService::savedVoiceIndex(const QList<VoiceEntry> &ordered, const QString &savedId)
{
    if (!savedId.startsWith(localVoicePrefix()))
        return -1;
    const QString name = savedId.mid(localVoicePrefix().size());
    if (name.isEmpty())
        return -1;
    for (qsizetype index = 0; index < ordered.size(); ++index) {
        if (ordered.at(index).name == name)
            return static_cast<int>(index);
    }
    return -1;
}

QString TtsService::voiceId() const
{
    // A choice that is installed but still waiting for the engine to fall
    // idle is already the answer: the settings page must not snap back to the
    // previous voice while the current line finishes.
    QString saved = m_settings ? m_settings->ttsVoice() : QString();
    // An online voice is the answer while the Collector offers online speech;
    // without it the list has no such row and the local voice in use is shown.
    if (SpeechController::isOnlineVoiceId(saved) && m_speech && m_speech->available())
        return saved;
    if (savedVoiceIndex(m_voiceEntries, saved) >= 0)
        return saved;
    return m_voiceId;
}

bool TtsService::onlineVoiceSelected() const
{
    return m_settings && SpeechController::isOnlineVoiceId(m_settings->ttsVoice());
}

void TtsService::setVoice(const QString &id)
{
    const QString trimmed = id.trimmed();
    if (!trimmed.isEmpty() && !trimmed.startsWith(localVoicePrefix())
        && !SpeechController::isOnlineVoiceId(trimmed)) {
        qCDebug(lcTts) << "ignoring a voice id of an unknown provider";
        return;
    }
    if (trimmed == localVoicePrefix()) {
        qCDebug(lcTts) << "ignoring a local voice id without a name";
        return;
    }
    if (!m_settings)
        return;
    // AppSettings::ttsChanged -> applyVoiceAndLevels applies it, or queues it
    // until the engine is Ready.
    m_settings->setTtsVoice(trimmed);
}

// ---------------------------------------------------------------------------
// Speaking
// ---------------------------------------------------------------------------

QString TtsService::templateFor(const QString &kind) const
{
    if (!m_settings)
        return {};
    if (kind == QLatin1String("matched"))
        return m_settings->templateMatched();
    if (kind == QLatin1String("entered"))
        return m_settings->templateEntered();
    if (kind == QLatin1String("completed"))
        return m_settings->templateCompleted();
    if (kind == QLatin1String("finished"))
        return m_settings->templateFinished();
    if (kind == QLatin1String("aborted"))
        return m_settings->templateAborted();
    return {};
}

void TtsService::deliver(const QString &kind, const QString &text, bool force, bool reportsTest)
{
    if (text.trimmed().isEmpty())
        return;
    if (!force && m_settings && !m_settings->ttsEnabled())
        return;

    // The signal fires even without an engine so the UI can still show what
    // *would* have been said; only the audio output is conditional.
    Q_EMIT spoke(kind, text);

    if (reportsTest || onlineVoiceSelected()) {
        // 试听 / 测试 skip the Collector's cache so a request is really sent.
        Utterance utterance;
        utterance.kind = kind;
        utterance.text = text;
        utterance.test = force;
        utterance.reportsTest = reportsTest;
        enqueueOnline(utterance, force || kind == QLatin1String("custom"));
        return;
    }

    Q_EMIT spokeVia(kind, text, QStringLiteral("local"));
    if (!m_engine)
        return;

    // 试听 and the free-form speak() replace whatever is playing: they are a
    // direct answer to a click. Run announcements queue instead, because
    // 进本 follows 匹配 by a second or two and stopping would cut the first
    // line off mid-word. The ones still waiting are said after the click's line,
    // as on the online route: say() drops the engine's whole queue.
    if (force || kind == QLatin1String("custom")) {
        const QStringList waiting = std::exchange(m_localWaiting, {});
        {
            const QScopedValueRollback feeding(m_feedingEngine, true);
            m_engine->stop();
            m_engine->say(text);
            for (const QString &line : waiting)
                m_engine->enqueue(line);
        }
        m_localWaiting = waiting;
        m_engineHoldsOnlyTest = force && waiting.isEmpty();
        return;
    }
    // Behind a 试听 still playing, too: the engine cannot drop this line alone,
    // so from now on switching 播报 off stops everything it holds.
    m_engineHoldsOnlyTest = false;
    const bool waits = m_engine->state() != QTextToSpeech::Ready;
    qsizetype queued = -1;
    {
        const QScopedValueRollback feeding(m_feedingEngine, true);
        queued = m_engine->enqueue(text);
    }
    if (waits && queued >= 0)
        m_localWaiting.append(text);
}

void TtsService::speak(const QString &text)
{
    deliver(QStringLiteral("custom"), text, false);
}

void TtsService::announce(const QString &kind, const QVariantMap &values)
{
    deliver(kind, render(templateFor(kind), values), false);
}

void TtsService::announceText(const QString &kind, const QString &text)
{
    deliver(kind, text, false);
}

void TtsService::setContextValues(const QVariantMap &values)
{
    m_contextValues = values;
}

QString TtsService::previewText(const QString &kind) const
{
    // Real context when the controller has provided one; neutral zeros
    // otherwise. Never a made-up sample that could be mistaken for progress.
    QVariantMap values = m_contextValues;
    if (!values.contains(QStringLiteral("duty")))
        values.insert(QStringLiteral("duty"), tr("未知副本"));
    if (!values.contains(QStringLiteral("progress")))
        values.insert(QStringLiteral("progress"), 0);
    if (!values.contains(QStringLiteral("remaining")))
        values.insert(QStringLiteral("remaining"), 0);
    return render(templateFor(kind), values);
}

void TtsService::preview(const QString &kind)
{
    deliver(kind, previewText(kind), true);
}

void TtsService::testOnline()
{
    const QString text = previewText(QStringLiteral("completed"));
    if (text.trimmed().isEmpty()) {
        if (m_speech)
            m_speech->noteTestResult(false, QStringLiteral("DESKTOP_TEXT_EMPTY"), false);
        return;
    }
    deliver(QStringLiteral("completed"), text, true, true);
}

void TtsService::stop()
{
    cancelOnline(QStringLiteral("DESKTOP_CANCELLED"));
    m_onlineQueue.clear();
    m_localWaiting.clear();
    if (m_engine)
        m_engine->stop();
}

} // namespace mr
