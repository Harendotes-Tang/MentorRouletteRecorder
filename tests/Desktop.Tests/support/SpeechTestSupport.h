#pragma once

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

const QString &kHash64()
{
    static const QString value = QStringLiteral("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    return value;
}

QByteArray waveBytes(quint16 bits = 16, quint16 format = 1, quint32 dataBytes = 4800)
{
    QByteArray bytes(44 + static_cast<int>(dataBytes), '\0');
    char *d = bytes.data();
    std::copy_n("RIFF", 4, d);
    qToLittleEndian<quint32>(36 + dataBytes, d + 4);
    std::copy_n("WAVEfmt ", 8, d + 8);
    qToLittleEndian<quint32>(16, d + 16);
    qToLittleEndian<quint16>(format, d + 20);
    qToLittleEndian<quint16>(1, d + 22);
    qToLittleEndian<quint32>(24000, d + 24);
    qToLittleEndian<quint32>(24000 * (bits / 8), d + 28);
    qToLittleEndian<quint16>(bits / 8, d + 32);
    qToLittleEndian<quint16>(bits, d + 34);
    std::copy_n("data", 4, d + 36);
    qToLittleEndian<quint32>(dataBytes, d + 40);
    return bytes;
}

using mrtest::writeFile;

QJsonObject azureSettings(bool configured = true)
{
    return {
        {QStringLiteral("provider"), QStringLiteral("azure")},
        {QStringLiteral("azure_region"), QStringLiteral("eastasia")},
        {QStringLiteral("openai_base_url"), QJsonValue::Null},
        {QStringLiteral("openai_model"), QJsonValue::Null},
        {QStringLiteral("voice"), QStringLiteral("zh-CN-XiaoxiaoNeural")},
        {QStringLiteral("has_key"), configured},
        {QStringLiteral("configured"), configured},
        {QStringLiteral("target_host"), QStringLiteral("eastasia.azure-speech.invalid")},
        {QStringLiteral("azure_voices"), QJsonArray{
             QJsonObject{{QStringLiteral("name"), QStringLiteral("zh-CN-XiaoxiaoNeural")},
                         {QStringLiteral("label"), QString::fromUtf8("晓晓（女声）")}},
             QJsonObject{{QStringLiteral("name"), QStringLiteral("zh-CN-YunxiNeural")},
                         {QStringLiteral("label"), QString::fromUtf8("云希（男声）")}}}},
        {QStringLiteral("openai_voices"), QJsonArray{
             QJsonObject{{QStringLiteral("name"), QStringLiteral("alloy")},
                         {QStringLiteral("label"), QStringLiteral("alloy")}}}},
    };
}

/// Answers GetSpeechSettings with \ref settings and SynthesizeSpeech from a
/// script; every request is recorded.
class ScriptedSpeechBackend final : public mr::IBackend
{
public:
    struct Answer {
        enum Kind : quint8 { File, Error, Hang } kind = File;
        QString value; // audio_path or error code
    };

    QString backendName() const override { return QStringLiteral("mock"); }
    bool isConnected() const override { return connected; }

    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        requests.append({type, payload});
        auto *reply = new mr::BackendReply(QString::number(requests.size()), type, this);
        if (type == QLatin1String("GetSpeechSettings") || type == QLatin1String("UpdateSpeechSettings")) {
            if (!settingsError.isEmpty()) {
                const QString code = settingsError;
                const QJsonObject ref = settingsErrorRef;
                QTimer::singleShot(0, reply, [reply, code, ref] { reply->fail(code, QStringLiteral("refused"), {}, ref); });
            } else {
                const QJsonObject answer = settings;
                QTimer::singleShot(0, reply, [reply, answer] { reply->succeed(answer); });
            }
            return reply;
        }
        if (type != QLatin1String("SynthesizeSpeech"))
            return reply; // never answered: nothing else is under test
        const Answer answer = script.isEmpty() ? fallback : script.takeFirst();
        switch (answer.kind) {
        case Answer::File:
            QTimer::singleShot(delayMs, reply, [reply, answer] {
                reply->succeed({{QStringLiteral("audio_path"), answer.value},
                                {QStringLiteral("from_cache"), false},
                                {QStringLiteral("provider"), QStringLiteral("azure")}});
            });
            break;
        case Answer::Error:
            QTimer::singleShot(delayMs, reply, [reply, answer] {
                reply->fail(answer.value, QStringLiteral("scripted"));
            });
            break;
        case Answer::Hang:
            hung.append(reply);
            break;
        }
        return reply;
    }

    QList<QJsonObject> payloadsOf(const QString &type) const
    {
        QList<QJsonObject> result;
        for (const auto &request : requests) {
            if (request.first == type)
                result.append(request.second);
        }
        return result;
    }
    int countOf(const QString &type) const { return static_cast<int>(payloadsOf(type).size()); }

    bool connected = true;
    int delayMs = 0;
    QJsonObject settings = azureSettings();
    QString settingsError;
    /// The message_ref of settingsError's refusal; none when empty.
    QJsonObject settingsErrorRef;
    QList<Answer> script;
    Answer fallback;
    QList<QPair<QString, QJsonObject>> requests;
    QList<QPointer<mr::BackendReply>> hung;
};

/// Records what it is asked to play; finishes on request (or at once).
class FakePlayer final : public mr::SpeechPlayer
{
public:
    void play(const QString &path, double volume, int expectedDurationMs) override
    {
        played.append(path);
        volumes.append(volume);
        durations.append(expectedDurationMs);
        playing = true;
        if (autoFinish)
            QTimer::singleShot(0, this, [this] { finish(true); });
    }
    void stop() override
    {
        ++stops;
        playing = false;
    }
    void finish(bool ok, const QString &error = {})
    {
        if (!playing)
            return;
        playing = false;
        Q_EMIT finished(ok, error);
    }

    QStringList played;
    QList<double> volumes;
    QList<int> durations;
    bool playing = false;
    bool autoFinish = true;
    bool failNext = false;
    int stops = 0;
};

/// A throw-away data directory with a database path and a tts-cache folder.
struct CacheFixture {
    QTemporaryDir root;
    QString databasePath() const { return QDir::toNativeSeparators(root.filePath(QStringLiteral("mentor_recorder.db"))); }
    QString cacheDir() const { return root.filePath(QStringLiteral("tts-cache")); }
    QString wav(int index, const QByteArray &bytes = waveBytes()) const
    {
        const QString name = QStringLiteral("%1%2.wav").arg(kHash64().left(62)).arg(index, 2, 10, QLatin1Char('0'));
        const QString path = cacheDir() + QLatin1Char('/') + name;
        writeFile(path, bytes);
        return QDir::toNativeSeparators(path);
    }
};

/// Settings the tests change, put back afterwards (the INI is shared).
struct SettingsGuard {
    mr::AppSettings &settings;
    QString voice = settings.ttsVoice();
    bool enabled = settings.ttsEnabled();
    int rate = settings.ttsRate();
    int volume = settings.ttsVolume();
    bool confirmed = settings.ttsOnlineConfirmed();
    ~SettingsGuard()
    {
        settings.setTtsVoice(voice);
        settings.setTtsEnabled(enabled);
        settings.setTtsRate(rate);
        settings.setTtsVolume(volume);
        settings.setTtsOnlineConfirmed(confirmed);
    }
};
} // namespace
