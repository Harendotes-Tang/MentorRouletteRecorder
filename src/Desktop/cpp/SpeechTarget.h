#pragma once

#include <QRegularExpression>
#include <QString>
#include <QUrl>

namespace mr {

/// SpeechValidation.TryNormalizeBaseUrl: https, or http for loopback only; no
/// user, query or fragment; trailing slashes removed.
inline QString normalizedSpeechUrl(const QString &raw)
{
    const QString text = raw.trimmed();
    static const QRegularExpression whitespace(QStringLiteral("\\s"));
    if (text.isEmpty() || text.size() > 2048 || text.contains(QLatin1Char('?'))
        || text.contains(QLatin1Char('#')) || text.contains(QLatin1Char('\\'))
        || text.contains(whitespace)) {
        return {};
    }
    QUrl url(text, QUrl::StrictMode);
    if (!url.isValid() || url.isRelative() || url.host().isEmpty() || !url.userInfo().isEmpty())
        return {};
    const QString host = url.host().toLower();
    const bool loopback = host == QLatin1String("localhost") || host == QLatin1String("127.0.0.1")
                          || host == QLatin1String("::1");
    if (url.scheme() != QLatin1String("https") && !(url.scheme() == QLatin1String("http") && loopback))
        return {};
    if ((url.scheme() == QLatin1String("https") && url.port() == 443)
        || (url.scheme() == QLatin1String("http") && url.port() == 80))
        url.setPort(-1);
    // Uri.GetLeftPart(Path) keeps a Unicode DNS name distinct from its ACE
    // spelling. QUrl would turn both into the same key binding when encoded.
    const QString authority = text.section(QLatin1Char('/'), 2, 2).section(QLatin1Char('@'), -1);
    QString normalized = url.scheme() + QStringLiteral("://");
    if (authority.startsWith(QLatin1Char('['))) {
        normalized += url.authority(QUrl::FullyEncoded);
    } else {
        normalized += authority.section(QLatin1Char(':'), 0, 0).toLower();
        if (url.port() >= 0)
            normalized += QLatin1Char(':') + QString::number(url.port());
    }
    normalized += url.path(QUrl::FullyEncoded);
    while (normalized.endsWith(QLatin1Char('/')))
        normalized.chop(1);
    return normalized;
}

} // namespace mr
