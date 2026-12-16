// The silent Tts double SettingsPage reads: a QObject several suites of the shell executable share.
// It lives in namespace mrtest and the executable lists this header under MOC_HEADERS, so AUTOMOC
// compiles its meta-object once.
#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantList>

namespace mrtest {

// SettingsPage reads Tts.available / statusText / voices / voiceId and calls
// setVoice and preview; a silent engine is enough.
class TtsStub final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available MEMBER m_available NOTIFY changed)
    Q_PROPERTY(QString statusText MEMBER m_statusText NOTIFY changed)
    Q_PROPERTY(QVariantList voices MEMBER m_voices NOTIFY changed)
    Q_PROPERTY(QString voiceId MEMBER m_voiceId NOTIFY changed)

public:
    Q_INVOKABLE void setVoice(const QString &id)
    {
        requestedVoices.append(id);
        m_voiceId = id;
        Q_EMIT changed();
    }
    Q_INVOKABLE void preview(const QString &kind) { previews.append(kind); }

    void setVoices(const QVariantList &voices, const QString &current)
    {
        m_available = true;
        m_voices = voices;
        m_voiceId = current;
        Q_EMIT changed();
    }

    QStringList requestedVoices;
    QStringList previews;

Q_SIGNALS:
    void changed();

private:
    bool m_available = false;
    QString m_statusText = QStringLiteral("stub engine");
    QVariantList m_voices;
    QString m_voiceId;
};

} // namespace mrtest
