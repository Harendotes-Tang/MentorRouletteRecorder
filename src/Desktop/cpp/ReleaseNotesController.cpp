#include "ReleaseNotesController.h"

#include "AppSettings.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>

#include <utility>

namespace {

QString bundledChangelog()
{
    QFile file(QStringLiteral(":/release-notes/CHANGELOG.md"));
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

QByteArray bundledPresentation()
{
    QFile file(QStringLiteral(":/release-notes/presentation.json"));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

struct Version {
    QStringList numbers;
    QStringList prerelease;
    bool valid = false;
};

Version parseVersion(const QString &version)
{
    static const QRegularExpression pattern(QStringLiteral(
        "^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)"
        "(?:-([0-9A-Za-z-]+(?:\\.[0-9A-Za-z-]+)*))?"
        "(?:\\+[0-9A-Za-z-]+(?:\\.[0-9A-Za-z-]+)*)?$"));
    const auto match = pattern.match(version);
    if (!match.hasMatch())
        return {};
    Version parsed{.numbers = {match.captured(1), match.captured(2), match.captured(3)}, .prerelease = {}, .valid = true};
    if (!match.captured(4).isEmpty())
        parsed.prerelease = match.captured(4).split(QLatin1Char('.'));
    static const QRegularExpression numeric(QStringLiteral("^[0-9]+$"));
    for (const auto &part : std::as_const(parsed.prerelease)) {
        if (numeric.match(part).hasMatch() && part.size() > 1 && part.startsWith(QLatin1Char('0')))
            return {};
    }
    return parsed;
}

/// 数字串按长度、再按字符比较，避免版本段转整数溢出。
int compareNumber(const QString &left, const QString &right)
{
    if (left.size() != right.size())
        return left.size() > right.size() ? 1 : -1;
    return QString::compare(left, right, Qt::CaseSensitive);
}

QStringList versionBody(const QString &changelog, const QString &version)
{
    if (!parseVersion(version).valid)
        return {};
    static const QRegularExpression heading(QStringLiteral("^## +\\[([^\\]]+)\\](?:[ \\t].*)?$"));
    QStringList body;
    bool selected = false;
    const QStringList changelogLines = changelog.split(QLatin1Char('\n'));
    for (QString line : changelogLines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        if (line.startsWith(QLatin1String("## "))) {
            if (selected)
                break;
            const auto match = heading.match(line);
            selected = match.hasMatch() && match.captured(1) == version;
        } else if (selected) {
            body.append(line);
        }
    }
    return body;
}

QString categoryId(const QString &section)
{
    if (section == QStringLiteral("新增") || section.compare(QLatin1String("Added"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("added");
    if (section == QStringLiteral("修复") || section.compare(QLatin1String("Fixed"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("fixed");
    if (section == QStringLiteral("改进") || section.compare(QLatin1String("Changed"), Qt::CaseInsensitive) == 0
        || section.compare(QLatin1String("Improved"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("improved");
    return section.isEmpty() ? QStringLiteral("other") : QStringLiteral("other:") + section;
}

} // namespace

namespace mr {

ReleaseNotesController::ReleaseNotesController(AppSettings *settings, QObject *parent)
    : ReleaseNotesController(settings, QStringLiteral(MR_APP_VERSION), bundledChangelog(), parent)
{
}

ReleaseNotesController::ReleaseNotesController(AppSettings *settings, const QString &version,
                                               const QString &changelog, QObject *parent)
    : QObject(parent), m_settings(settings), m_version(version), m_text(extractNotes(changelog, version)),
      m_entries(parseEntries(changelog, version, bundledPresentation()))
{
    m_pending = settings && !m_text.isEmpty()
        && isNewerVersion(version, settings->releaseNotesSeenVersion());
    if (auto *application = QCoreApplication::instance())
        connect(application, &QCoreApplication::aboutToQuit, this, [this] { m_quitting = true; });
}

bool ReleaseNotesController::isNewerVersion(const QString &current, const QString &seen)
{
    const auto left = parseVersion(current);
    const auto right = parseVersion(seen);
    if (!left.valid)
        return false;
    if (!right.valid)
        return true;
    for (int i = 0; i < 3; ++i) {
        const int order = compareNumber(left.numbers[i], right.numbers[i]);
        if (order != 0)
            return order > 0;
    }
    if (left.prerelease.isEmpty() || right.prerelease.isEmpty())
        return !right.prerelease.isEmpty() && left.prerelease.isEmpty();
    static const QRegularExpression numeric(QStringLiteral("^[0-9]+$"));
    for (qsizetype i = 0; i < qMin(left.prerelease.size(), right.prerelease.size()); ++i) {
        const auto &a = left.prerelease[i];
        const auto &b = right.prerelease[i];
        const bool aNumber = numeric.match(a).hasMatch();
        const bool bNumber = numeric.match(b).hasMatch();
        if (aNumber != bNumber)
            return !aNumber;
        const int order = aNumber ? compareNumber(a, b) : QString::compare(a, b, Qt::CaseSensitive);
        if (order != 0)
            return order > 0;
    }
    return left.prerelease.size() > right.prerelease.size();
}

QString ReleaseNotesController::extractNotes(const QString &changelog, const QString &version)
{
    static const QRegularExpression headingMarker(QStringLiteral("^#{3,6} +"));
    static const QRegularExpression bulletMarker(QStringLiteral("^[-*] +"));
    QStringList body;
    const QStringList bodyLines = versionBody(changelog, version);
    for (QString line : bodyLines) {
        // 本地纯文本，不解释图片、HTML、外部链接或资源引用。
        line.remove(headingMarker);
        line.replace(bulletMarker, QStringLiteral("• "));
        line.remove(QLatin1Char('`'));
        body.append(line);
    }
    return body.join(QLatin1Char('\n')).trimmed();
}

QVariantList ReleaseNotesController::parseEntries(const QString &changelog, const QString &version,
                                                  const QByteArray &presentation)
{
    const auto root = QJsonDocument::fromJson(presentation).object();
    const auto annotations = root.value(QStringLiteral("version")).toString() == version
                                 ? root.value(QStringLiteral("entries")).toArray() : QJsonArray();
    QVariantList entries;
    QString section;
    QStringList lines;
    bool highlighted = false;
    // 只把以句末或冒号结束的开头粗体当作导语；「**统计浮窗**与……」这类句中粗体不算。
    static const QRegularExpression leadIn(QStringLiteral("^\\*\\*([^*\\n]*[。！？：])\\*\\*[ \\t]*"));
    const auto flush = [&] {
        QString source = lines.join(QLatin1Char('\n')).trimmed();
        lines.clear();
        source.remove(QLatin1Char('`'));
        if (source.isEmpty())
            return;
        // presentation.json 以 CHANGELOG 原文（去掉反引号）的 SHA-256 对应条目，粗体标记在计算之后才去掉。
        const QString digest = QString::fromLatin1(QCryptographicHash::hash(
                                       source.toUtf8(), QCryptographicHash::Sha256).toHex());
        const QString plain = QString(source).remove(QStringLiteral("**"));
        static const QRegularExpression sentenceBreak(QStringLiteral("[。！？\\n]"));
        static const QRegularExpression titleBreak(QStringLiteral("[：，。！？\\n]"));
        const qsizetype sentenceEnd = plain.indexOf(sentenceBreak);
        const QString summary = sentenceEnd >= 0 ? plain.left(sentenceEnd + 1) : plain;
        const qsizetype titleEnd = summary.indexOf(titleBreak);
        const QString title = titleEnd > 0 ? summary.left(titleEnd) : summary;
        // 开头的粗体导语已由标题与摘要显示，展开的说明从导语之后开始；
        // 导语比摘要长（含多句）时整段保留，不丢内容。
        const auto lead = leadIn.match(source);
        const bool leadShown = lead.hasMatch() && summary.startsWith(lead.captured(1));
        QString detail = leadShown
            ? source.mid(lead.capturedLength()).remove(QStringLiteral("**")).trimmed() : plain;
        if (detail.isEmpty())
            detail = plain;
        QVariantMap entry{{"id", QString::number(entries.size())}, {"category", categoryId(section)},
                          {"section", section}, {"title", title}, {"summary", summary},
                          {"detail", detail}, {"tag", QString()}, {"highlight", false},
                          {"hidden", false}, {"curated", false}, {"action", QString()}};
        for (const auto &value : annotations) {
            const auto annotation = value.toObject();
            if (annotation.value(QStringLiteral("bodySha256")).toString() != digest)
                continue;
            entry[QStringLiteral("curated")] = true;
            for (const auto &key : {"title", "summary", "tag"}) {
                const auto text = annotation.value(QLatin1String(key)).toString().trimmed();
                if (!text.isEmpty())
                    entry[QLatin1String(key)] = text;
            }
            if (annotation.value(QStringLiteral("action")).toString() == QLatin1String("language-settings"))
                entry[QStringLiteral("action")] = QStringLiteral("language-settings");
            // 不在弹窗中列出的条目（安全、构建与较小的修复）只计数，CHANGELOG 仍保留全文。
            const bool hidden = annotation.value(QStringLiteral("hidden")).toBool();
            entry[QStringLiteral("hidden")] = hidden;
            const bool highlight = !hidden && !highlighted && annotation.value(QStringLiteral("highlight")).toBool();
            entry[QStringLiteral("highlight")] = highlight;
            highlighted = highlighted || highlight;
            break;
        }
        entries.append(entry);
    };
    static const QRegularExpression category(QStringLiteral("^###[ \\t]+(.+)$"));
    static const QRegularExpression bullet(QStringLiteral("^[-*][ \\t]+"));
    const QStringList bodyLines = versionBody(changelog, version);
    for (QString line : bodyLines) {
        const auto heading = category.match(line);
        if (heading.hasMatch()) {
            flush();
            section = heading.captured(1).trimmed();
        } else if (bullet.match(line).hasMatch()) {
            flush();
            line.remove(bullet);
            lines.append(line);
        } else if (!lines.isEmpty() || !line.trimmed().isEmpty()) {
            lines.append(line.trimmed());
        }
    }
    flush();
    return entries;
}

QVariantMap ReleaseNotesController::counts() const
{
    QVariantMap counts;
    for (const auto &value : m_entries) {
        // 与弹窗一致：不列出的条目不计入分类数。
        const auto entry = value.toMap();
        if (entry.value(QStringLiteral("hidden")).toBool())
            continue;
        const auto category = entry.value(QStringLiteral("category")).toString();
        counts[category] = counts.value(category).toInt() + 1;
    }
    return counts;
}

bool ReleaseNotesController::prerelease() const
{
    return !parseVersion(m_version).prerelease.isEmpty();
}

void ReleaseNotesController::acknowledge()
{
    if (m_quitting || !m_settings || m_text.isEmpty() || !m_pending)
        return;
    if (isNewerVersion(m_version, m_settings->releaseNotesSeenVersion()))
        m_settings->setReleaseNotesSeenVersion(m_version);
    m_pending = false;
    Q_EMIT changed();
}

} // namespace mr
