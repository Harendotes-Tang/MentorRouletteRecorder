#include "ScreenshotNoteReread.h"
#include "ScreenshotRowLayout.h"

#include <QJsonObject>
#include <QPainter>

#include <algorithm>
#include <utility>

namespace mr::screenshot {
namespace {
constexpr int MaxLines = 10;
constexpr qsizetype MaxReflectionLength = 2000; // Collector ReflectionText.MaxLength, UTF-16
constexpr int SheetWidth = 960;
constexpr int SlotHeight = 60;
constexpr int Margin = 12;

bool lowercase(QChar c)
{
    return c >= u'a' && c <= u'z';
}

// No dictionary substitution or punctuation folding. Both views must reproduce
// every original glyph in order, including spaces, case and digits.
bool supportedAddition(const QString &source, const QString &result, bool weak)
{
    if (result == source + QStringLiteral(" :)") || (source.endsWith(u'：') && result == source + u')'))
        return true;
    if (result.size() <= source.size() || result.size() > source.size() + 2)
        return false;
    if (result.endsWith(QLatin1String(":)"))) {
        const auto prefix = result.chopped(2);
        if (source == prefix || source == prefix + u':' || source == prefix + u')')
            return true;
    }
    qsizetype matched = 0;
    for (const auto c : result) {
        if (matched < source.size() && c == source[matched]) {
            ++matched;
            continue;
        }
        const auto adjacent = [&](auto predicate) {
            return (matched > 0 && predicate(source[matched - 1]))
                || (matched < source.size() && predicate(source[matched]));
        };
        if (lowercase(c) && adjacent(lowercase))
            continue;
        if (weak && isHan(c) && adjacent(isHan))
            continue;
        return false;
    }
    return matched == source.size();
}

// For an observed colon only the missing right parenthesis is up for a
// vote. Keep the original colon width even if the two views disagree on it.
QString closingSmile(const QString &original, const QString &read)
{
    if (!(original.endsWith(u':') || original.endsWith(u'：'))
        || !(read.endsWith(QLatin1String(":)")) || read.endsWith(QStringLiteral("：)")))
        || read.chopped(2) != original.chopped(1))
        return {};
    return original + u')';
}

// Require actual pale strokes against the dark card, including in any extra
// area on the right. Stop before a neighbouring control or a large blank gap.
QRect visibleCrop(const QImage &image, QRect box, QRect card)
{
    if (!card.contains(box) || box.top() <= 0 || box.bottom() >= image.height() - 1
        || box.left() <= 0 || box.right() >= image.width() - 1)
        return {};
    const int limit = std::min({box.right() + box.height(), card.right() - box.height(), image.width() - 1});
    int last = box.left() - 1;
    int strokes = 0;
    for (int x = box.left(); x <= std::max(limit, box.right()); ++x) {
        if (x > box.right() && x - last > std::max(3, box.height() / 2))
            break;
        for (int y = box.top(); y <= box.bottom(); ++y) {
            const QRgb pixel = image.pixel(x, y);
            if (isBrightStroke(pixel) && qGray(pixel) >= 160) {
                last = x;
                if (x <= box.right())
                    ++strokes;
            }
        }
    }
    if (strokes < 6 || strokes * 2 > box.width() * box.height())
        return {};
    return box.adjusted(0, 0, std::max(0, last - box.right()), 0);
}

bool reliableLine(const Line &line, QRect target, double minimum)
{
    // readLines joins same-height detections from left to right. Overlaid
    // boxes can repeat a whole word and must not count as extra letters.
    QRect previous;
    for (const Word &word : line.words) {
        if (word.confidence < minimum || !target.contains(word.rect.center())
            || !target.adjusted(-Margin, -Margin, Margin, Margin).contains(word.rect))
            return false;
        if (previous.isValid() && (previous.right() - word.rect.left() + 1) * 2
                >= std::min(previous.width(), word.rect.width()))
            return false;
        previous = word.rect;
    }
    return true;
}

QRect viewRect(QSize crop, int slot)
{
    const bool color = slot % 2 == 0;
    const QSize size = crop.scaled(color ? 780 : SheetWidth - (2 * Margin), color ? 36 : 44, Qt::KeepAspectRatio);
    return {QPoint(Margin, (slot * SlotHeight) + ((SlotHeight - size.height()) / 2)), size};
}

} // namespace

Word noteLine(const QList<Word> &words, const QString &text)
{
    Word line{.rect = {}, .text = text, .confidence = 1.0};
    for (const auto &word : words) {
        line.rect = line.rect.united(word.rect);
        line.confidence = std::min(line.confidence, word.confidence);
    }
    return line;
}

void NoteReread::add(const QImage &image, QRect card, const QList<Word> &lines, const QString &body)
{
    qsizetype offset = 0;
    for (const auto &line : lines) {
        offset = body.indexOf(line.text, offset);
        if (offset < 0)
            return;
        const auto start = offset;
        offset += line.text.size();
        const int h = line.rect.height();
        if (h < 7 || h > 48 || line.rect.width() > 800 || line.text.isEmpty()
            || line.text.size() > 128 || isDeleteText(line.text) || !sourceTime(line.text).isEmpty())
            continue;
        const bool weak = line.confidence < 0.90 || h <= 16;
        const bool partialFace = line.text.endsWith(u':') || line.text.endsWith(u'：')
            || (line.text.endsWith(u')') && !line.text.endsWith(QLatin1String(":)")));
        const QRect crop = visibleCrop(image, line.rect, card);
        if (crop.isEmpty() || (!weak && !partialFace && crop == line.rect
                               && (h > 22 || std::ranges::none_of(line.text, lowercase))))
            continue;
        // Web rows and mobile cards are collected separately. Tie-break by
        // physical position so the bottom lines survive either collection order.
        const int priority = (line.confidence < 0.90 ? 4 : 0) + (partialFace ? 2 : 0) + (weak ? 1 : 0);
        const Sample sample{.crop = crop, .cardTop = card.top(), .offset = start,
                            .original = line.text, .weak = weak, .priority = priority};
        if (m_samples.size() == MaxLines) {
            const auto rank = [](const Sample &item) { return std::pair{item.priority, item.crop.top()}; };
            const auto lowest = std::ranges::min_element(m_samples, {}, rank);
            if (rank(*lowest) >= rank(sample))
                continue;
            m_samples.erase(lowest);
        }
        m_samples.append(sample);
    }
}

QImage NoteReread::sheet(const QImage &image) const
{
    if (m_samples.isEmpty())
        return {};
    QImage sheet(SheetWidth, static_cast<int>(m_samples.size()) * 2 * SlotHeight, QImage::Format_RGB32);
    sheet.fill(QColor(42, 42, 42));
    QPainter painter(&sheet);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    int slot = 0;
    for (const Sample &sample : m_samples) {
        const QImage raw = image.copy(sample.crop);
        painter.drawImage(viewRect(raw.size(), slot++), raw);
        painter.drawImage(viewRect(raw.size(), slot++), raw.convertToFormat(QImage::Format_Grayscale8));
    }
    return sheet;
}

void NoteReread::apply(const QByteArray &tsv, QSize size, QJsonArray &candidates,
                       const QVariantList &evidence) const
{
    QList<Line> ignored;
    QList<Line> detected;
    QString error;
    if (size != QSize(SheetWidth, static_cast<int>(m_samples.size()) * 2 * SlotHeight)
        || !readLines(tsv, size, ignored, error, &detected) || candidates.size() != evidence.size())
        return;
    QList<QString> votes(m_samples.size() * 2);
    QList<int> seen(votes.size(), 0);
    for (const auto &line : std::as_const(detected)) {
        const int first = line.rect.top() / SlotHeight;
        const int last = line.rect.bottom() / SlotHeight;
        for (int slot = first; slot <= last; ++slot)
            ++seen[slot];
        if (first != last || seen[first] != 1)
            continue;
        const QRect target = viewRect(m_samples[first / 2].crop.size(), first);
        const QString smile = closingSmile(m_samples[first / 2].original, line.text);
        const double minimum = smile.isEmpty() ? 0.90 : 0.80;
        if (reliableLine(line, target, minimum))
            votes[first] = smile.isEmpty() ? line.text : smile;
    }
    // Reverse order keeps original offsets valid even when several lines of
    // the same paragraph gain characters.
    for (qsizetype i = m_samples.size(); i-- > 0;) {
        const Sample &sample = m_samples[i];
        const auto &vote = votes[2 * i];
        if (seen[2 * i] != 1 || seen[(2 * i) + 1] != 1 || vote != votes[(2 * i) + 1]
            || !supportedAddition(sample.original, vote, sample.weak))
            continue;
        for (qsizetype row = 0; row < evidence.size(); ++row) {
            const auto rect = evidence[row].toMap().value(QStringLiteral("source_rect")).toMap();
            if (rect.value(QStringLiteral("y")).toInt() != sample.cardTop)
                continue;
            auto candidate = candidates.at(row).toObject();
            auto text = candidate.value(QStringLiteral("reflection_text")).toString();
            if (text.size() + vote.size() - sample.original.size() <= MaxReflectionLength
                && text.mid(sample.offset, sample.original.size()) == sample.original) {
                text.replace(sample.offset, sample.original.size(), vote);
                candidate.insert(QStringLiteral("reflection_text"), text);
                candidates[row] = candidate;
            }
            break;
        }
    }
}

} // namespace mr::screenshot
