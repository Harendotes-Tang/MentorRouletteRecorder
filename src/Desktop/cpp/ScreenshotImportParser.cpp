#include "ScreenshotImportParser.h"
#include "ScreenshotOcrText.h"
#include "ScreenshotNoteReread.h"
#include "ScreenshotRowLayout.h"
#include "JobCatalog.h"
#include "JobIconClassifier.h"

#include <QCoreApplication>
#include <QDate>
#include <QFile>
#include <QHash>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRect>
#include <QRegularExpression>
#include <QSet>
#include <QTime>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace mr::screenshot {

namespace {
struct JobTemplate {
    int id = 0;
    QImage mask;
    double aspect = 0;
};
} // namespace

struct IconTemplates {
    QHash<int, QString> names;
    QSet<int> eligible;
    QList<JobTemplate> masks;
};

int colorDistance(QRgb a, QRgb b)
{
    return std::max({std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)),
                     std::abs(qBlue(a) - qBlue(b))});
}

} // namespace mr::screenshot

namespace {

using namespace mr::screenshot;

struct Header {
    int line = -1;
    int level = 0;
    QString duty;
    int left = 0;
    QRect detectedCard;
    bool recoveredLevelPrefix = false;
    bool anchoredDutyTitle = false;
    /// line 是标题行，正文从下一行起；OCR 完全漏掉标题时为假，line 是心得的第一行。
    bool titleLine = true;
};

/** @brief 一条候选的全部识别证据；手机卡片与网页单行记录共用同一组候选字段和提示。 */
struct Evidence {
    QRect rect;
    QRect iconArea;
    bool measuredIconLeft = false; ///< iconArea 的左边已实测越过行圆角（网页单行记录）。
    int textLeft = 0;
    QString duty;
    int level = 0;
    bool anchoredDutyTitle = false;
    QString recordedAt;
    bool timeValid = false;
    QStringList body;
    double confidence = 0;
    bool deletionOverlaps = false;
    bool pagingOverlaps = false;
    bool nearEdge = false;
};

struct DutyNameTemplate {
    int level = 0;
    QString name;
    QString normalizedName;
    bool unique = true;
};

struct IconMatch {
    int id = 0;
    int candidateId = 0;
    QString candidateName;
    double confidence = 0;
    int runnerUpId = 0;
    QString runnerUpName;
    double runnerUpConfidence = 0;
    bool classifier = false;
};

QString normalizedDutyName(const QString &name)
{
    QString normalized;
    normalized.reserve(name.size());
    for (const QChar character : name) {
        if (character.isLetterOrNumber())
            normalized.append(character.toLower());
    }
    return normalized;
}

QList<DutyNameTemplate> loadDutyNameTemplates()
{
    // 仅读现有完整中文目录作为候选文字依据，不扩展 DutyCatalog 的展示职责，
    // 不把内容编号、类型或目录等级写成 OCR 已确认事实。
    QFile file(QStringLiteral(":/data/duties/cn.2026-09-04.json"));
    if (!file.open(QIODevice::ReadOnly) || file.size() > qint64{1024} * 1024)
        return {};
    const QJsonArray rows = QJsonDocument::fromJson(file.readAll()).object()
                                .value(QStringLiteral("duties")).toArray();
    if (rows.size() > 5000)
        return {};
    QList<DutyNameTemplate> templates;
    QHash<QString, qsizetype> distinctNames;
    for (const auto &value : rows) {
        const QJsonObject row = value.toObject();
        const int level = row.value(QStringLiteral("level")).toInt();
        const QString name = row.value(QStringLiteral("localized_name")).toString();
        const QString normalized = normalizedDutyName(name);
        const QString key = QString::number(level) + QLatin1Char('\n') + normalized;
        if (level <= 0 || name.isEmpty() || normalized.isEmpty())
            continue;
        const auto existing = distinctNames.constFind(key);
        if (existing != distinctNames.cend()) {
            templates[existing.value()].unique = false;
            continue;
        }
        distinctNames.insert(key, templates.size());
        templates.append({.level = level, .name = name, .normalizedName = normalized});
    }
    return templates;
}

const QList<DutyNameTemplate> &dutyNameTemplates()
{
    static const auto templates = loadDutyNameTemplates();
    return templates;
}

/** @brief 随包副本目录中的最高等级，供网页单行记录检查形近误读的等级；读不到目录时为 0（不检查）。 */
int catalogueMaxLevel()
{
    static const int maxLevel = [] {
        int top = 0;
        for (const DutyNameTemplate &candidate : dutyNameTemplates())
            top = std::max(top, candidate.level);
        return top;
    }();
    return maxLevel;
}

// 只比较已核实的标题差异。近似搜索会丢弃标点并折叠大小写，不能据此免复核。
QString equivalentSpelling(const QString &title)
{
    QString key;
    key.reserve(title.size());
    for (QChar c : title) {
        if (c.isSpace())
            continue;
        if (c == u'別')
            c = u'别';
        if (c.unicode() >= 0xff01 && c.unicode() <= 0xff5e && !c.isLetterOrNumber())
            c = QChar(c.unicode() - 0xfee0);
        key.append(c);
    }
    return key;
}

struct DutyMatch {
    QString name;
    bool pending = false;
};

DutyMatch matchedDutyName(const QString &ocrName, int level)
{
    const QString normalized = normalizedDutyName(ocrName);
    const auto chineseLetters = std::count_if(normalized.cbegin(), normalized.cend(), [](QChar character) {
        return character.script() == QChar::Script_Han;
    });
    if (level <= 0 || normalized.isEmpty())
        return {};
    // 短标题也能逐字核实格式差异，只有猜测汉字误读时才需要足够长的标题。
    const bool allowFuzzy = normalized.size() >= 6 && chineseLetters >= 4;
    const QString spelling = equivalentSpelling(ocrName);
    const DutyNameTemplate *equivalent = nullptr;
    bool ambiguous = false;
    QString bestName;
    int bestDistance = std::numeric_limits<int>::max();
    int runnerUpDistance = std::numeric_limits<int>::max();
    for (const DutyNameTemplate &candidate : dutyNameTemplates()) {
        if (candidate.level != level || candidate.normalizedName.size() != normalized.size())
            continue;
        if (equivalentSpelling(candidate.name) == spelling) {
            ambiguous |= equivalent != nullptr || !candidate.unique;
            equivalent = &candidate;
        }
        if (!allowFuzzy)
            continue;
        int distance = 0;
        bool chineseOnlyErrors = true;
        for (qsizetype i = 0; i < normalized.size(); ++i) {
            if (normalized[i] == candidate.normalizedName[i])
                continue;
            if (normalized[i].script() != QChar::Script_Han
                || candidate.normalizedName[i].script() != QChar::Script_Han) {
                chineseOnlyErrors = false;
                break;
            }
            ++distance;
        }
        if (!chineseOnlyErrors)
            continue;
        if (distance < bestDistance) {
            runnerUpDistance = bestDistance;
            bestDistance = distance;
            bestName = candidate.name;
        } else if (distance < runnerUpDistance) {
            runnerUpDistance = distance;
        }
    }
    if (equivalent && !ambiguous)
        return {.name = equivalent->name, .pending = false};
    // 最多替换两个中文误字。非零距离必须比次候选至少少两个误字；
    // 同等或接近的候选不自动预填，数字、字母和缺字也不靠目录补造。
    if (bestDistance > 2 || (bestDistance > 0 && runnerUpDistance - bestDistance < 2))
        return {};
    return {.name = bestName, .pending = bestName != ocrName};
}

bool isDeleteWord(const Word &word, int imageWidth)
{
    const QString text = word.text.trimmed();
    return (text == QLatin1String("X") || text == QLatin1String("x")
            || text == QStringLiteral("×") || text == QStringLiteral("✕"))
        && word.rect.left() >= imageWidth * 0.83;
}

/** @brief 排除被 OCR 当作字母的蓝色副本图标，保留图标右侧真正的副本名称文字。 */
bool isBlueIconWord(const Word &word, const QImage &image)
{
    int blue = 0;
    int count = 0;
    const int stepX = std::max(1, word.rect.width() / 16);
    const int stepY = std::max(1, word.rect.height() / 16);
    for (int y = word.rect.top(); y <= word.rect.bottom(); y += stepY) {
        for (int x = word.rect.left(); x <= word.rect.right(); x += stepX) {
            const QRgb pixel = image.pixel(x, y);
            blue += qBlue(pixel) > 110 && qGreen(pixel) > 70
                && qBlue(pixel) > qRed(pixel) * 1.25 && qGreen(pixel) > qRed(pixel) * 1.2;
            ++count;
        }
    }
    return count > 0 && static_cast<double>(blue) / count > 0.12;
}

constexpr std::array<double, 9> kSurfaceSamples{0.08, 0.16, 0.24, 0.34, 0.46,
                                               0.58, 0.70, 0.82, 0.92};

/** @brief 从标题所在行的多数同色背景寻找卡片上下边框，失败时保留文字锚点范围。 */
QRect cardRect(const QImage &image, const Line &title, int lowerLimit, int upperLimit,
               int fallbackBottom, bool &hasSurface)
{
    const int width = image.width();
    const int y = title.rect.center().y();
    QRgb surface = 0;
    int bestCount = 0;
    for (double xFraction : kSurfaceSamples) {
        const QRgb sample = image.pixel(qBound(0, qRound(width * xFraction), width - 1), y);
        // White text on a dark card must not become the sampled card surface.
        if (std::max({qRed(sample), qGreen(sample), qBlue(sample)}) > 210)
            continue;
        int count = 0;
        for (double other : kSurfaceSamples)
            count += colorDistance(sample, image.pixel(qBound(0, qRound(width * other), width - 1), y)) < 45;
        if (count > bestCount) {
            surface = sample;
            bestCount = count;
        }
    }
    hasSurface = false;
    int top = std::max(lowerLimit, title.rect.top() - title.rect.height());
    int bottom = std::min(upperLimit, fallbackBottom);
    if (bestCount >= 5) {
        const auto matches = [&](int row) {
            int count = 0;
            for (double fraction : kSurfaceSamples)
                count += colorDistance(surface, image.pixel(qBound(0, qRound(width * fraction), width - 1), row)) < 45;
            return count >= 3;
        };
        int above = y;
        while (above > lowerLimit && matches(above - 1))
            --above;
        int below = y;
        while (below < upperLimit && matches(below + 1))
            ++below;
        // A uniform full screenshot has no detected card boundary.
        if (above > lowerLimit && below <= upperLimit
            && below - above > title.rect.height() * 2) {
            top = above;
            bottom = below;
            hasSurface = true;
        }
    }
    return QRect(qRound(width * 0.03), top, std::max(1, qRound(width * 0.94)),
                 std::max(1, bottom - top + 1)).intersected(image.rect());
}

/** @brief 文字行紧靠量到的卡片上沿（标题所在处）：相距不超过两个字高或卡片高度的五分之一。 */
bool nearCardTop(QRect text, int glyphHeight, QRect card)
{
    return text.top() - card.top() <= std::max(glyphHeight * 2, card.height() / 5);
}

/**
 * @brief 卡片底色 card 内、第 index 行之上的文字。footer：有一行不是已认出标题的完整记录时间（前一张
 * 卡片的页脚）；sameColumn：有一行页面控件以外的文字与标题文字 [left, right] 左右重叠。
 */
struct TextAbove {
    bool footer = false;
    bool sameColumn = false;
};

TextAbove textAbove(const QList<Line> &lines, qsizetype index, QRect card, int left, int right,
                    const QList<Header> &headers)
{
    TextAbove found;
    for (qsizetype j = 0; j < index; ++j) {
        const Line &above = lines[j];
        if (!card.contains(above.rect.center()))
            continue;
        const bool title = std::ranges::any_of(headers, [j](const Header &header) { return header.line == j; });
        found.footer = found.footer || (!title && !sourceTime(above.text).isEmpty());
        found.sameColumn = found.sameColumn
            || (above.rect.left() <= right && above.rect.right() >= left
                && !isChromeOrPaging(above.text, card.contains(above.rect)));
    }
    return found;
}

/** @brief 从透明模板或卡片左侧提取金色图形；不把模板样式不同的素材强行归类。 */
QImage glyphMask(const QImage &image, double &aspect)
{
    if (image.isNull())
        return {};
    QImage binary(image.size(), QImage::Format_Grayscale8);
    binary.fill(0);
    QRect bounds;
    int foreground = 0;
    for (int y = 0; y < image.height(); ++y) {
        uchar *row = binary.scanLine(y);
        for (int x = 0; x < image.width(); ++x) {
            const QRgb pixel = image.pixel(x, y);
            const bool gold = qAlpha(pixel) > 100 && qRed(pixel) > 110
                && qGreen(pixel) > 85 && qRed(pixel) >= qGreen(pixel) * 0.9
                && qGreen(pixel) > qBlue(pixel) * 1.12;
            if (gold) {
                row[x] = 255;
                bounds = bounds.united(QRect(x, y, 1, 1));
                ++foreground;
            }
        }
    }
    if (foreground < 12 || bounds.width() < 3 || bounds.height() < 3)
        return {};
    aspect = static_cast<double>(bounds.width()) / bounds.height();
    return binary.copy(bounds).scaled(32, 32, Qt::IgnoreAspectRatio, Qt::FastTransformation);
}

const mr::JobIconClassifier &iconClassifier()
{
    static const mr::JobIconClassifier classifier;
    return classifier;
}

std::shared_ptr<const IconTemplates> loadJobTemplates()
{
    // This QObject stays on the calling thread. Only immutable values survive the load.
    const mr::JobCatalog catalogue;
    const QVariantList jobs = catalogue.battleJobs();
    auto out = std::make_shared<IconTemplates>();
    const bool needMasks = !iconClassifier().isAvailable();
    for (const QVariant &value : jobs) {
        const QVariantMap job = value.toMap();
        const int id = job.value(QStringLiteral("job_id")).toInt();
        out->eligible.insert(id);
        out->names.insert(id, job.value(QStringLiteral("job_name")).toString());
        if (!needMasks)
            continue;
        const QUrl url(catalogue.plainIcon(id));
        QString path;
        if (url.isLocalFile())
            path = url.toLocalFile();
        else if (url.scheme() == QLatin1String("qrc"))
            path = QLatin1Char(':') + url.path();
        if (path.isEmpty())
            continue;
        QImageReader reader(path);
        const QSize size = reader.size();
        if (!size.isValid() || size.width() > 1024 || size.height() > 1024)
            continue;
        JobTemplate candidate;
        candidate.id = id;
        candidate.mask = glyphMask(reader.read(), candidate.aspect);
        if (!candidate.mask.isNull())
            out->masks.append(std::move(candidate));
    }
    return out;
}

IconMatch matchIcon(const QImage &image, QRect card, int textLeft,
                    const IconTemplates &templates, bool measuredLeft)
{
    const int iconRight = std::min(card.right(), measuredLeft ? textLeft - 2
                                                              : textLeft - std::max(2, image.width() / 80));
    // Exclude the blurred page background beyond the card's rounded left edge.
    // A web row's area already starts past its measured rounded corner, and
    // its icon lies left of 8 % at every window width.
    const int iconLeft = measuredLeft ? card.left() : std::max(card.left(), qRound(image.width() * 0.08));
    const int verticalInset = std::max(1, card.height() / 20);
    if (iconRight <= iconLeft || card.height() <= verticalInset * 2)
        return {};
    const QImage crop = image.copy(QRect(iconLeft, card.top() + verticalInset,
                                         iconRight - iconLeft, card.height() - (verticalInset * 2)));
    const mr::JobIconClassifier::Result result = iconClassifier().classify(crop);
    if (result.available) {
        // 模型拒识时不再尝试把同一未知图形靠模板变成可靠职业。
        IconMatch match;
        match.id = result.id;
        match.candidateId = result.candidateId;
        match.candidateName = templates.names.value(result.candidateId);
        match.confidence = result.confidence;
        match.runnerUpId = result.runnerUpId;
        match.runnerUpName = templates.names.value(result.runnerUpId);
        match.runnerUpConfidence = result.runnerUpConfidence;
        match.classifier = true;
        return match;
    }
    if (templates.masks.isEmpty())
        return {};
    double aspect = 0;
    const QImage mask = glyphMask(crop, aspect);
    if (mask.isNull())
        return {};
    IconMatch best;
    for (const JobTemplate &candidate : templates.masks) {
        int intersection = 0;
        int unionCount = 0;
        for (int y = 0; y < 32; ++y) {
            const uchar *source = mask.constScanLine(y);
            const uchar *reference = candidate.mask.constScanLine(y);
            for (int x = 0; x < 32; ++x) {
                const bool a = source[x] > 127;
                const bool b = reference[x] > 127;
                intersection += a && b;
                unionCount += a || b;
            }
        }
        const double ratio = std::min(aspect, candidate.aspect) / std::max(aspect, candidate.aspect);
        const double score = unionCount == 0 ? 0 : static_cast<double>(intersection) / unionCount * ratio;
        if (score > best.confidence) {
            best.runnerUpId = best.candidateId;
            best.runnerUpName = best.candidateName;
            best.runnerUpConfidence = best.confidence;
            best.candidateId = candidate.id;
            best.candidateName = templates.names.value(candidate.id);
            best.confidence = score;
        } else if (score > best.runnerUpConfidence) {
            best.runnerUpId = candidate.id;
            best.runnerUpName = templates.names.value(candidate.id);
            best.runnerUpConfidence = score;
        }
    }
    // Keep weak matches as reviewable candidates only.
    if (best.confidence >= 0.82 && best.confidence - best.runnerUpConfidence >= 0.12)
        best.id = best.candidateId;
    return best;
}

/// \a warning is source text marked with QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", …):
/// the evidence keeps it untranslated and the import dialog translates it for display.
void addWarning(QStringList &warnings, const QString &warning)
{
    if (!warnings.contains(warning))
        warnings.append(warning);
}

void addEvidenceWarnings(QStringList &warnings, const Evidence &evidence, const IconMatch &icon,
                         bool dutyPending)
{
    if (dutyPending)
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "已按同等级副本预填可能的名称，请对照原图确认；原识别文字已保留。")));
    if (icon.id == 0)
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "未能确认职业图标，请核对预填的职业；不确定可保留未知。")));
    if (evidence.recordedAt.isEmpty())
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "未识别到原记录时间，卡片可能被裁切或遮挡，请检查原图。")));
    else if (!evidence.timeValid)
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "原记录时间无法识别，请对照原图修正。")));
    else
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "原记录时间不代表实际游戏时间，请在预览中确认它所在的地区或时区。")));
    if (evidence.duty.isEmpty())
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "副本名称未识别完整，请对照原图补充。")));
    if (evidence.level == 0 && evidence.duty.isEmpty())
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "未能识别副本标题，已保留这张记录卡片，请对照原图补充副本信息。")));
    if (evidence.body.isEmpty())
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "未识别到心得正文，请检查原图是否被裁切或遮挡。")));
    if (evidence.confidence < 0.75)
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "文字识别可能不准，请逐项对照原图核对。")));
    if (evidence.deletionOverlaps)
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "删除按钮可能遮挡正文，请对照原图。")));
    if (evidence.pagingOverlaps)
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "分页按钮或浏览器工具栏遮住了记录，请对照原图补充未识别的内容。")));
    if (evidence.nearEdge)
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "卡片接近截图边缘，可能存在未拍到的内容。")));
}

QVariantMap candidateMap(const QImage &image, const Evidence &evidence, QStringList warnings,
                         const IconTemplates &templates, const QString &sourceImagePath)
{
    const IconMatch icon = matchIcon(image, evidence.iconArea, evidence.textLeft, templates,
                                     evidence.measuredIconLeft);
    const DutyMatch duty = evidence.anchoredDutyTitle
        ? matchedDutyName(evidence.duty, evidence.level) : DutyMatch{};
    const bool dutyPending = duty.pending;
    addEvidenceWarnings(warnings, evidence, icon, dutyPending);

    const QRect &rect = evidence.rect;
    QVariantMap row;
    row.insert(QStringLiteral("duty_name"), duty.name.isEmpty() ? evidence.duty : duty.name);
    row.insert(QStringLiteral("ocr_duty_name"), evidence.duty);
    row.insert(QStringLiteral("duty_candidate_name"), duty.name);
    row.insert(QStringLiteral("duty_candidate_pending"), dutyPending);
    row.insert(QStringLiteral("duty_level"), evidence.level > 0 ? QVariant(evidence.level) : QVariant());
    row.insert(QStringLiteral("reflection_text"), evidence.body.join(QLatin1Char('\n')));
    row.insert(QStringLiteral("source_recorded_at"), evidence.recordedAt);
    row.insert(QStringLiteral("job_id"), icon.id > 0 ? QVariant(icon.id) : QVariant());
    row.insert(QStringLiteral("source_type"), QStringLiteral("screenshot"));
    row.insert(QStringLiteral("source_image"), sourceImagePath);
    row.insert(QStringLiteral("source_rect"), QVariantMap{
        {QStringLiteral("x"), rect.x()}, {QStringLiteral("y"), rect.y()},
        {QStringLiteral("width"), rect.width()}, {QStringLiteral("height"), rect.height()}});
    row.insert(QStringLiteral("ocr_confidence"), evidence.confidence);
    row.insert(QStringLiteral("icon_confidence"), icon.confidence);
    row.insert(QStringLiteral("icon_evidence_type"), icon.classifier ? QStringLiteral("classifier") : QStringLiteral("template"));
    row.insert(QStringLiteral("job_candidate_id"), icon.candidateId > 0 ? QVariant(icon.candidateId) : QVariant());
    row.insert(QStringLiteral("job_candidate_name"), icon.candidateName);
    row.insert(QStringLiteral("icon_runner_up_id"), icon.runnerUpId > 0 ? QVariant(icon.runnerUpId) : QVariant());
    row.insert(QStringLiteral("icon_runner_up_name"), icon.runnerUpName);
    row.insert(QStringLiteral("icon_runner_up_confidence"), icon.runnerUpConfidence);
    row.insert(QStringLiteral("icon_margin"), icon.confidence - icon.runnerUpConfidence);
    row.insert(QStringLiteral("needs_review"), true);
    row.insert(QStringLiteral("warnings"), warnings);
    return row;
}

QVariantMap rowCandidate(const QImage &image, const RowRecord &row, const IconTemplates &templates,
                         const QString &sourceImagePath)
{
    QStringList warnings;
    if (row.recoveredLevelPrefix)
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "副本等级标记未识别完整，已保留这条记录，请对照原图核对副本标题。")));
    if (row.misreadLevelDigits)
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "等级数字识别不清，已按字形相近的数字读取，请核对等级。")));
    if (row.noteWrapJoined)
        addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "心得中的自动折行已合并，请对照原图核对分段。")));
    Evidence evidence;
    evidence.rect = row.rect;
    evidence.iconArea = row.iconArea;
    evidence.measuredIconLeft = true;
    evidence.textLeft = row.levelRect.left();
    evidence.duty = joinWords(row.duty);
    evidence.level = row.level;
    // 行底色已按等级旁的留白找到，副本名称列由等级与日期列夹定，不依赖图标颜色。
    evidence.anchoredDutyTitle = true;
    evidence.recordedAt = row.recordedAt;
    evidence.timeValid = row.timeValid;
    evidence.body = row.note;
    evidence.confidence = row.confidence;
    evidence.deletionOverlaps = row.deletionOverlaps;
    evidence.pagingOverlaps = row.pagingOverlaps;
    evidence.nearEdge = row.rect.top() == 0 || row.rect.bottom() >= image.height() - 1;
    return candidateMap(image, evidence, warnings, templates, sourceImagePath);
}

/**
 * @brief 校验输入，读出供手机卡片使用的物理行，并按全部单词找出网页单行记录（其行内文字不再作为
 * 手机卡片标题或时间锚点）。成功时返回空字符串，否则返回中文原因。
 */
QString readInput(const QImage &image, const QByteArray &tsv, QList<Line> &lines, QList<RowRecord> &rows,
                  QString *invalidTsv = nullptr)
{
    if (image.isNull() || static_cast<qint64>(image.width()) * image.height() > mr::ScreenshotImportParser::MaxImagePixels)
        return QCoreApplication::translate("mr::ScreenshotImportParser", "截图为空或超过 5000 万像素上限。");
    if ((!invalidTsv && tsv.isEmpty()) || tsv.size() > mr::ScreenshotImportParser::MaxTsvBytes)
        return QCoreApplication::translate("mr::ScreenshotImportParser", "识别输出为空或超过 8 MiB 上限。");
    QList<Line> allLines;
    QString error;
    if (!readLines(tsv, image.size(), lines, error, &allLines)) {
        if (invalidTsv)
            *invalidTsv = error;
        return error;
    }
    rows = rowRecords(image, allLines, catalogueMaxLevel());
    if (rows.size() > mr::ScreenshotImportParser::MaxCandidates)
        return QCoreApplication::translate("mr::ScreenshotImportParser", "截图中识别到的记录超过 1000 条，请分批导入。");
    return {};
}

} // namespace

namespace mr {

QVariantList ScreenshotImportParser::parse(const QImage &image, const QByteArray &tsv,
                                           const QString &sourceImagePath, QString *error)
{
    return ScreenshotImportParser().parseImage(image, tsv, sourceImagePath, error, nullptr);
}

const QSet<int> &ScreenshotImportParser::eligibleJobs() const
{
    return m_icons->eligible;
}

QVariantList ScreenshotImportParser::parseImage(const QImage &image, const QByteArray &tsv,
                                                const QString &sourceImagePath, QString *error, QString *invalidTsv,
                                                screenshot::NoteReread *reread)
{
    if (error)
        error->clear();
    const auto fail = [&](const QString &message) {
        if (error)
            *error = message;
        return QVariantList{};
    };
    QList<Line> lines;
    QList<RowRecord> rows;
    const QString inputError = readInput(image, tsv, lines, rows, invalidTsv);
    if (!inputError.isEmpty())
        return fail(inputError);

    static const QRegularExpression titlePattern(QStringLiteral(
        R"(^\s*[Ll]\s*[Vv]\s*[.。．:]?\s*(\d{1,3})\s*(.*)$)"));
    static const QRegularExpression missingLevelPrefix(QStringLiteral(
        R"(^\s*[Vv]\s*[.。．]\s*(\d{1,3})\s*(.*)$)"));
    const auto inRow = [&rows](const Line &line) {
        return std::ranges::any_of(rows, [&line](const RowRecord &row) {
            return row.rect.contains(line.rect.center());
        });
    };
    QList<Header> headers;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const Line &line = lines[i];
        if (inRow(line))
            continue;
        QList<Word> words;
        QRect blueIcon;
        for (const Word &word : line.words) {
            if (word.rect.left() < image.width() * 0.16 || isDeleteWord(word, image.width()))
                continue;
            if (isBlueIconWord(word, image)) {
                if (word.rect.width() >= word.rect.height() * 0.6
                    && word.rect.width() <= word.rect.height() * 1.5)
                    blueIcon = word.rect;
            } else {
                words.append(word);
            }
        }
        const QString titleText = joinWords(words);
        QRegularExpressionMatch match = titlePattern.match(titleText);
        const bool plainTitle = match.hasMatch();
        if (!plainTitle)
            match = missingLevelPrefix.match(titleText);
        // 匹配说明 words 非空。缺 L 的标题只在等级右侧另有蓝色类型图标时修复。
        const bool iconRightOfLevel = match.hasMatch() && blueIcon.isValid()
            && blueIcon.left() > words.front().rect.left();
        if (!match.hasMatch() || (!plainTitle && !iconRightOfLevel))
            continue;
        bool surfaceFound = false;
        const QRect surface = cardRect(image, line, 0, image.height() - 1, line.rect.bottom(), surfaceFound);
        // 标题紧靠卡片上沿。量到的卡片底色内更靠下的「Lv.」「v.」行是正文，不另起一张卡片，
        // 除非同一底色内：
        // - 它上方已有不是标题的完整记录时间：那是前一张卡片的页脚，相连的卡片之间可能看不到边框。
        //   标题自带的时间不算页脚，否则这张卡片正文里以 Lv 开头的行又成了假卡片；
        // - 它上方没有与它左右重叠的文字：它是这一栏的第一行，例如等级与副本名称居中在折行心得
        //   之间的高行。正文总在本卡片标题或前几行正文之下。
        // 缺 L 的标题还必须看到独立的卡片底色边框。没有量到底色时，普通标题仍按文字锚定。
        const bool atCardTop = surfaceFound && nearCardTop(line.rect, words.front().rect.height(), surface);
        if (!plainTitle && !atCardTop)
            continue;
        if (surfaceFound && !atCardTop) {
            const TextAbove above = textAbove(lines, i, surface, words.front().rect.left(), words.back().rect.right(), headers);
            if (!above.footer && above.sameColumn)
                continue;
        }
        QString duty = match.captured(2).trimmed();
        duty.remove(sourceTimePattern());
        duty = duty.trimmed();
        headers.append({.line = static_cast<int>(i), .level = match.captured(1).toInt(), .duty = duty,
                        .left = words.front().rect.left(), .detectedCard = plainTitle ? QRect() : surface,
                        .recoveredLevelPrefix = !plainTitle, .anchoredDutyTitle = atCardTop && iconRightOfLevel});
        if (rows.size() + headers.size() > MaxCandidates)
            return fail(QCoreApplication::translate("mr::ScreenshotImportParser", "截图中识别到的记录超过 1000 条，请分批导入。"));
    }
    // Sparse OCR may miss a visible Lv. header entirely. A full source timestamp
    // inside a separately bounded card keeps that record separate for correction.
    // The missing duty/title is not inferred from neighbouring cards.
    QList<int> timeAnchors;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        if (!sourceTime(lines[i].text).isEmpty())
            timeAnchors.append(static_cast<int>(i));
        if (timeAnchors.size() > MaxCandidates)
            return fail(QCoreApplication::translate("mr::ScreenshotImportParser", "截图中识别到的记录时间超过 1000 个，请裁切图片后分批导入。"));
    }
    for (qsizetype anchor = 0; anchor < timeAnchors.size(); ++anchor) {
        const int i = timeAnchors[anchor];
        if (inRow(lines[i]))
            continue;
        const int lower = anchor == 0 ? 0 : lines[timeAnchors[anchor - 1]].rect.bottom() + 1;
        const int upper = anchor + 1 == timeAnchors.size() ? image.height() - 1
            : lines[timeAnchors[anchor + 1]].rect.top() - 1;
        bool surfaceFound = false;
        const QRect surface = cardRect(image, lines[i], lower, upper,
                                       lines[i].rect.bottom(), surfaceFound);
        if (!surfaceFound)
            continue;
        bool alreadyRepresented = false;
        for (Header &header : headers) {
            if (surface.contains(lines[header.line].rect.center())) {
                header.detectedCard = surface;
                alreadyRepresented = true;
                break;
            }
        }
        if (alreadyRepresented)
            continue;
        int first = static_cast<int>(i);
        for (int j = 0; j < i; ++j) {
            if (surface.contains(lines[j].rect.center())
                && !isChromeOrPaging(lines[j].text, surface.contains(lines[j].rect))) {
                first = j;
                break;
            }
        }
        int left = qRound(image.width() * 0.25);
        for (const Word &word : lines.at(first).words) {
            if (word.rect.left() >= image.width() * 0.16) {
                left = word.rect.left();
                break;
            }
        }
        // 首行紧靠卡片上沿时是没认出的标题；OCR 完全漏掉标题时，首行已是心得正文。
        const QRect firstRect = lines.at(first).rect;
        headers.append({.line = first, .level = 0, .duty = {}, .left = left, .detectedCard = surface,
                        .titleLine = nearCardTop(firstRect, firstRect.height(), surface)});
        if (rows.size() + headers.size() > MaxCandidates)
            return fail(QCoreApplication::translate("mr::ScreenshotImportParser", "截图中识别到的记录超过 1000 条，请分批导入。"));
    }
    std::ranges::sort(headers, [](const Header &a, const Header &b) {
        return a.line < b.line;
    });
    if (headers.isEmpty() && rows.isEmpty())
        return fail(QCoreApplication::translate("mr::ScreenshotImportParser", "没有识别到带副本等级和名称，或完整记录时间的卡片。请检查截图是否清晰完整，也可改用表格或文件导入。"));

    if (!m_icons)
        m_icons = loadJobTemplates();
    QVariantList candidates;
    candidates.reserve(headers.size() + rows.size());
    for (qsizetype index = 0; index < headers.size(); ++index) {
        const Header &header = headers[index];
        const Line &title = lines[header.line];
        // A web row is a record boundary too. A titleless card may have no following
        // mobile header, and must never inherit another record's time or body.
        int endLine = index + 1 < headers.size() ? headers[index + 1].line : static_cast<int>(lines.size());
        for (int i = header.line + 1; i < endLine; ++i) {
            if (inRow(lines[i])) {
                endLine = i;
                break;
            }
        }
        const int lower = index == 0 ? 0 : lines[headers[index - 1].line].rect.bottom() + 1;
        const int upper = endLine < lines.size() ? lines[endLine].rect.top() - 1 : image.height() - 1;
        // An anchor's initial card may have been clipped at the next timestamp,
        // including timestamps inside the same note. Measure the actual surface first.
        bool surfaceFound = false;
        QRect rect = cardRect(image, title, lower, upper, upper, surfaceFound);
        if (!surfaceFound && header.detectedCard.isValid())
            rect = header.detectedCard;
        int timeLine = -1;
        QString recordedAt;
        bool timeValid = false;
        QStringList warnings;
        if (header.recoveredLevelPrefix)
            addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "副本等级标记未识别完整，已保留这张记录卡片，请对照原图核对副本标题。")));
        for (int i = header.line; i < endLine; ++i) {
            if (lines[i].rect.center().y() > rect.bottom())
                break;
            bool valid = false;
            const QString time = sourceTime(lines[i].text, &valid);
            if (!time.isEmpty()) {
                if (timeLine >= 0)
                    addWarning(warnings, QStringLiteral(QT_TRANSLATE_NOOP("mr::ScreenshotImportParser", "卡片内识别到多个时间，请对照原图确认哪个是原记录时间。")));
                timeLine = i;
                recordedAt = time;
                timeValid = valid;
            }
        }
        // 时间写在标题行上时卡片没有页脚：心得照常从标题下一行读起，没有量到底色的卡片也不在标题处截断。
        const int footerLine = timeLine == header.line && header.titleLine ? -1 : timeLine;
        if (!surfaceFound && !header.detectedCard.isValid() && footerLine >= 0)
            rect.setBottom(std::min(upper, lines[footerLine].rect.bottom() + title.rect.height()));
        QStringList body;
        QList<Word> noteLines;
        double confidenceTotal = 0;
        int confidenceWeight = 0;
        const int textLeft = header.left - std::max(2, title.rect.height() / 2);
        bool deletionOverlaps = false;
        bool pagingOverlaps = false;
        const bool measuredCard = surfaceFound || header.detectedCard.isValid();
        for (int i = header.line; i < endLine; ++i) {
            const Line &line = lines[i];
            if (!rect.intersects(line.rect))
                continue;
            if (isChromeOrPaging(line.text, measuredCard && rect.contains(line.rect))) {
                pagingOverlaps = true;
                continue;
            }
            QList<Word> retained;
            bool hasDelete = false;
            for (const Word &word : line.words) {
                if (isDeleteWord(word, image.width())) {
                    hasDelete = true;
                    continue;
                }
                if (word.rect.left() >= textLeft) {
                    retained.append(word);
                    const int weight = std::max(1, static_cast<int>(word.text.size()));
                    confidenceTotal += word.confidence * weight;
                    confidenceWeight += weight;
                }
            }
            if ((i == header.line && header.titleLine) || i == timeLine || retained.isEmpty())
                continue;
            if (footerLine >= 0 && line.rect.top() >= lines[footerLine].rect.top())
                continue;
            const QString text = joinWords(retained);
            if (!text.isEmpty()) {
                body.append(text);
                if (reread && !hasDelete)
                    noteLines.append(noteLine(retained, text));
                deletionOverlaps |= hasDelete;
            }
        }
        Evidence evidence;
        evidence.rect = rect;
        evidence.iconArea = rect;
        evidence.textLeft = header.left;
        evidence.duty = header.duty;
        evidence.level = header.level;
        evidence.anchoredDutyTitle = header.anchoredDutyTitle;
        evidence.recordedAt = recordedAt;
        evidence.timeValid = timeValid;
        evidence.body = body;
        evidence.confidence = confidenceWeight == 0 ? 0 : confidenceTotal / confidenceWeight;
        evidence.deletionOverlaps = deletionOverlaps;
        evidence.pagingOverlaps = pagingOverlaps;
        evidence.nearEdge = rect.bottom() >= image.height() - 1 || (surfaceFound && rect.top() == 0);
        if (reread && !pagingOverlaps && !deletionOverlaps)
            reread->add(image, rect, noteLines, body.join(u'\n'));
        candidates.append(candidateMap(image, evidence, warnings, *m_icons, sourceImagePath));
    }
    if (rows.isEmpty())
        return candidates;
    for (const RowRecord &row : std::as_const(rows)) {
        if (reread && !row.pagingOverlaps && !row.deletionOverlaps)
            reread->add(image, row.rect, row.noteLines, row.note.join(u'\n'));
        candidates.append(rowCandidate(image, row, *m_icons, sourceImagePath));
    }
    // Web rows and any card found outside them, top to bottom.
    std::ranges::stable_sort(candidates, [](const QVariant &a, const QVariant &b) {
        return a.toMap().value(QStringLiteral("source_rect")).toMap().value(QStringLiteral("y")).toInt()
            < b.toMap().value(QStringLiteral("source_rect")).toMap().value(QStringLiteral("y")).toInt();
    });
    return candidates;
}

QList<ScreenshotImportParser::RowGeometry> ScreenshotImportParser::rowFields(const QImage &image,
                                                                               const QByteArray &tsv)
{
    QList<Line> lines;
    QList<RowRecord> rows;
    if (!readInput(image, tsv, lines, rows).isEmpty())
        return {};
    QList<RowGeometry> result;
    result.reserve(rows.size());
    for (const RowRecord &row : std::as_const(rows))
        result.append(rowGeometry(row));
    return result;
}

} // namespace mr
