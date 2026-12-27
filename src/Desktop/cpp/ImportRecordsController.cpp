#include "ImportRecordsController.h"
#include "ImportPreviewClient.h"
#include "ImportReplyValidation.h"

#include "CollectorText.h"
#include "DisplayTimeZone.h"
#include "IBackend.h"
#include "DutyCatalog.h"
#include "IpcFraming.h"
#include "JobCatalog.h"
#include "OcrComponentJob.h"
#include "OfflineOcrEngine.h"

#include <QClipboard>
#include <QDir>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QLocale>
#include <QMimeData>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QStandardPaths>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

static void initializeImportTemplateResources()
{
    static std::once_flag initialized;
    std::call_once(initialized, [] {
        Q_INIT_RESOURCE(mr_import_templates);
    });
}

namespace mr {

namespace {

// Keep the total preview storage within the same allowance as one selection of source files.
constexpr qint64 MaxScreenshotPreviewBytes = OfflineOcrEngine::MaxImages * OfflineOcrEngine::MaxInputBytes;

qint64 screenshotPreviewBytes(const QHash<QString, OcrImageSnapshot> &snapshots)
{
    qint64 total = 0;
    for (const auto &snapshot : snapshots)
        total += snapshot.byteCount();
    return total;
}

// These errors describe information lost while reading the source, before individual
// fields were validated. Editing a time or a result cannot reconstruct a missing cell.
bool hasSourceError(const QVariantMap &row)
{
    if (row.value(QStringLiteral("status")).toString() != QLatin1String("invalid"))
        return false;
    const auto refs = row.value(QStringLiteral("error_refs")).toList();
    for (const auto &ref : refs) {
        const QString key = ref.toMap().value(QStringLiteral("key")).toString();
        if (key.startsWith(QLatin1String("import.table.")) || key.startsWith(QLatin1String("import.cell."))
            || key.startsWith(QLatin1String("import.sheet.")) || key.startsWith(QLatin1String("import.json."))
            || key.startsWith(QLatin1String("import.backup.")))
            return true;
    }
    // Older Collectors sent no references. A normalized run on an invalid row
    // means field validation succeeded but the source could not be read intact.
    return !row.value(QStringLiteral("run")).toMap().isEmpty();
}

bool selectedRowContributesToGoal(const QVariantMap &row)
{
    const QVariantMap run = row.value(QStringLiteral("run")).toMap();
    const QVariant roulette = run.value(QStringLiteral("mentor_roulette_id"));
    return row.value(QStringLiteral("selected")).toBool()
        && run.value(QStringLiteral("result")).toString() == QLatin1String("COMPLETED")
        && (!run.contains(QStringLiteral("contributes_to_goal"))
            || run.value(QStringLiteral("contributes_to_goal")).toBool())
        && !run.value(QStringLiteral("soft_deleted")).toBool()
        && !run.value(QStringLiteral("pending_review")).toBool()
        && (run.value(QStringLiteral("import_metadata")).toMap().value(QStringLiteral("mentor_confirmed")).toBool()
            || (roulette.isValid() && !roulette.isNull()));
}

QJsonValue sourceRecordedAt(const QJsonObject &candidate)
{
    const auto raw = candidate.value(QStringLiteral("source_recorded_at"));
    return raw.isUndefined()
        ? candidate.value(QStringLiteral("import_metadata")).toObject().value(QStringLiteral("source_recorded_at"))
        : raw;
}

bool blankSourceTime(const QJsonValue &value)
{
    return value.isUndefined() || value.isNull() || (value.isString() && value.toString().trimmed().isEmpty());
}

/// \a path (absolute, '/' separators) is on a network drive.
bool systemNetworkPath(const QString &path)
{
#ifdef Q_OS_WIN
    const std::wstring root = QDir::toNativeSeparators(path.left(3)).toStdWString();
    return GetDriveTypeW(root.c_str()) == DRIVE_REMOTE;
#else
    Q_UNUSED(path);
    return false;
#endif
}

/// The Collector's rule for an import source (ExportPaths.IsLocalFilePath): a lettered drive that
/// is not a network drive - never a share, a device path or an alternate data stream.
bool onLocalDrive(const QString &path, const std::function<bool(const QString &)> &isNetwork)
{
    if (path.size() < 3 || !path.at(0).isLetter() || path.at(0).unicode() > 0x7F || path.at(1) != u':'
        || path.at(2) != u'/' || path.indexOf(u':', 2) >= 0)
        return false;
    return !isNetwork(path);
}

/// A link's target as a path with '/' separators, the Win32 namespace prefixes removed.
QString linkTargetPath(QString target)
{
    target = QDir::fromNativeSeparators(target);
    if (target.startsWith(QLatin1String("//?/UNC/"), Qt::CaseInsensitive))
        return QStringLiteral("//") + target.mid(8);
    if (target.startsWith(QLatin1String("//?/")) || target.startsWith(QLatin1String("/?\?/")))
        return target.mid(4);
    return target;
}

/// ExportPaths.ResolveFinalPath: follows junctions and symbolic links one hop at a time, and stops
/// at the first one that leaves the local drives, so nothing beyond it is ever opened.
bool staysOnLocalDrives(const QString &path, const std::function<bool(const QString &)> &isNetwork, int &linksLeft)
{
    if (!onLocalDrive(path, isNetwork))
        return false;
    QString resolved = path.left(3);
    const QStringList parts = path.mid(3).split(u'/', Qt::SkipEmptyParts);
    for (qsizetype i = 0; i < parts.size(); ++i) {
        const QString next = resolved.endsWith(u'/') ? resolved + parts[i] : resolved + u'/' + parts[i];
        const QFileInfo entry(next);
        QString target;
        if (entry.isJunction()) {
            target = entry.junctionTarget();
        } else if (entry.isSymbolicLink()) {
            target = linkTargetPath(entry.readSymLink());
            if (!target.isEmpty() && QDir::isRelativePath(target))
                target = QDir(resolved).filePath(target);
        }
        if (target.isEmpty()) {
            resolved = next;
            continue;
        }
        if (--linksLeft < 0)
            return false; // Too many links, or a loop: not a path that can be checked.
        target = linkTargetPath(target);
        for (qsizetype rest = i + 1; rest < parts.size(); ++rest)
            target += u'/' + parts[rest];
        return staysOnLocalDrives(QDir::cleanPath(target), isNetwork, linksLeft);
    }
    return true;
}

/// The Collector re-checks a batch sent back as rows only while the JSON array of its candidates
/// stays within three quarters of a frame, and refuses a paged preview beyond it as
/// import.preview.too_large: RunImportService.MaxPreviewResponseBytes (RunImportService.Paging.cs),
/// contracts/ipc-v1.schema.json `page_size`.
constexpr qint64 kMaxRecheckCandidateBytes = ipc::kMaxFrameBytes * 3 / 4;

/// UTF-8 bytes of \a text as a JSON string the way the Collector measures candidates
/// (System.Text.Json, JavaScriptEncoder.Create(UnicodeRanges.All): RunImportService.CandidateBytes).
/// It escapes more than Qt does: HTML-sensitive ASCII, spaces other than U+0020, private-use and
/// unassigned code points, U+FEFF and every character outside the BMP.
qint64 collectorStringBytes(const QString &text)
{
    qint64 bytes = 2;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const char16_t c = text.at(i).unicode();
        if (QChar::isHighSurrogate(c) && i + 1 < text.size() && QChar::isLowSurrogate(text.at(i + 1).unicode())) {
            bytes += 12; // a surrogate pair: two six-byte escapes
            ++i;
        } else if (c == u'\b' || c == u'\t' || c == u'\n' || c == u'\f' || c == u'\r' || c == u'\\') {
            bytes += 2;
        } else if (c < 0x20 || c == 0x7F || c == u'"' || c == u'&' || c == u'\'' || c == u'+' || c == u'<'
                   || c == u'>' || c == u'`') {
            bytes += 6;
        } else if (c < 0x80) {
            bytes += 1;
        } else {
            const QChar::Category category = QChar::category(static_cast<char32_t>(c));
            const bool escaped = c == 0xFEFF || QChar::isSurrogate(c) || category == QChar::Other_Control
                || category == QChar::Other_PrivateUse || category == QChar::Other_NotAssigned
                || category == QChar::Separator_Space || category == QChar::Separator_Line
                || category == QChar::Separator_Paragraph;
            if (escaped)
                bytes += 6;
            else
                bytes += c < 0x800 ? 2 : 3;
        }
    }
    return bytes;
}

/// Bytes of \a value written compactly in the Collector's spelling (see collectorStringBytes).
qint64 collectorJsonBytes(const QJsonValue &value)
{
    switch (value.type()) {
    case QJsonValue::Bool:
        return value.toBool() ? 4 : 5;
    case QJsonValue::Double: {
        const double number = value.toDouble();
        return std::abs(number) < 9007199254740992.0 && number == std::trunc(number)
            ? QByteArray::number(static_cast<qint64>(number)).size()
            : QByteArray::number(number, 'g', QLocale::FloatingPointShortest).size();
    }
    case QJsonValue::String:
        return collectorStringBytes(value.toString());
    case QJsonValue::Array: {
        const QJsonArray array = value.toArray();
        qint64 bytes = 2 + std::max<qsizetype>(0, array.size() - 1);
        for (const auto &item : array)
            bytes += collectorJsonBytes(item);
        return bytes;
    }
    case QJsonValue::Object: {
        const QJsonObject object = value.toObject();
        qint64 bytes = 2 + std::max<qsizetype>(0, object.size() - 1);
        for (auto it = object.constBegin(); it != object.constEnd(); ++it)
            bytes += collectorStringBytes(it.key()) + 1 + collectorJsonBytes(it.value());
        return bytes;
    }
    default:
        return 4; // null
    }
}

} // namespace

// The batch on screen is untouched until the Collector has verified a runtime.
// Keep the clipboard snapshot itself, as its owner can change during a download.
struct ImportRecordsController::PendingScreenshots {
    QVariantList sources;
    QImage image;
    std::unique_ptr<QTemporaryDir> directory;
    QString action;
    QString state;
    LiveText status;
    bool mirrorAvailable = false;

    bool choosing() const { return state == QLatin1String("choice") || state == QLatin1String("failed"); }
};

ImportRecordsController::ImportRecordsController(QObject *parent)
    : QObject(parent), m_ocr(new OfflineOcrEngine(this)), m_componentJob(new OcrComponentJob(this)),
      m_previewClient(new ImportPreviewClient(this))
{
    initializeImportTemplateResources();
    connect(this, &ImportRecordsController::changed, this, &ImportRecordsController::statusTextChanged);
    // A 显示时区 change moves the source zone only while the player has not picked
    // one and no batch was read with it; a picked zone, or one rows depend on, stays.
    // A batch on screen keeps its zone, and the next batch takes the default again
    // (beginInput; audit 2026-11-26, I3-2).
    connect(DisplayTimeZone::notifier(), &DisplayTimeZone::changed, this, [this] {
        const QString next = defaultTimeZone();
        if (m_timeZoneChosen || m_timeZone == next || !m_candidates.isEmpty() || busy()
            || pendingCommitConfirmation())
            return;
        m_timeZone = next;
        Q_EMIT changed();
    });
    connect(m_componentJob, &OcrComponentJob::ready, this, &ImportRecordsController::componentReady);
    connect(m_componentJob, &OcrComponentJob::failed, this, &ImportRecordsController::componentFailed);
    connect(m_componentJob, &OcrComponentJob::missing, this, [this] {
        if (!m_pendingScreenshots || m_pendingScreenshots->choosing())
            return;
        if (m_pendingScreenshots->action != QLatin1String("probe")) {
            componentFailed(QStringLiteral("invalid"));
            return;
        }
        m_pendingScreenshots->state = QStringLiteral("choice");
        m_pendingScreenshots->status.clear();
        Q_EMIT changed();
    });
    connect(m_componentJob, &OcrComponentJob::progress, this, [this](qint64 bytes, qint64 total) {
        if (ocrComponentState() != QLatin1String("downloading"))
            return;
        m_pendingScreenshots->status = [bytes, total] {
            const auto mib = [](qint64 n) { return QLocale().toString(static_cast<double>(n) / 1048576.0, 'f', 1); };
            return total > 0 ? tr("正在下载图片识别组件，已下载 %1 / %2 MiB").arg(mib(bytes), mib(total))
                             : tr("正在下载图片识别组件，已下载 %1 MiB").arg(mib(bytes));
        };
        Q_EMIT statusTextChanged();
    });
    connect(m_componentJob, &OcrComponentJob::verifying, this, [this] {
        if (ocrComponentState() == QLatin1String("downloading")) {
            m_pendingScreenshots->state = QStringLiteral("verifying");
            Q_EMIT changed();
        }
    });
    connect(m_ocr, &OfflineOcrEngine::changed, this, &ImportRecordsController::changed);
    // Emitted just before imageParsed() for the same screenshot.
    connect(m_ocr, &OfflineOcrEngine::imageRecognized, this,
            [this](const QString &source) { m_recognizedSource = source; });
    connect(m_ocr, &OfflineOcrEngine::imageParsed, this, &ImportRecordsController::recognizeImage);
    connect(m_ocr, &OfflineOcrEngine::failed, this, [this](const QString &message) { m_error = LiveText::verbatim(message); });
    connect(m_ocr, &OfflineOcrEngine::finished, this, [this](bool complete) {
        if (m_phase != QLatin1String("ocr"))
            return;
        m_phase = QStringLiteral("editing");
        if (m_screenshotStaging.active()) {
            if (complete && m_screenshotStaging.candidateCount() > 0 && m_error.isEmpty())
                revalidate();
            else
                discardAppend(m_error.isEmpty()
                    ? LiveText([complete] {
                          return complete ? tr("新截图没有识别到完整记录，原批次已保留。") : tr("追加识别已取消，原批次已保留。");
                      })
                    : m_error);
        } else if (complete && !m_candidates.isEmpty() && m_error.isEmpty()) {
            revalidate();
        } else {
            // Cards recognised before an image failed were never shown: they must not stay
            // behind as a hidden batch the next screenshot is appended to (audit I3-5).
            m_candidates = {};
            m_evidence.clear();
            m_sourceImages.clear();
            m_screenshotSnapshots.clear();
            if (m_error.isEmpty())
                fail(LiveText([complete] {
                    return complete ? tr("没有识别到完整记录卡片。请裁切到记录列表或粘贴表格后重试。")
                                    : tr("识别已取消；历史记录没有变化。");
                }));
        }
        Q_EMIT
        changed();
    });
    // statusText is built when it is read and the messages are recipes; the job
    // and duty names are re-read through choicesChanged. The rows' Collector
    // sentences are built again in the new language.
    onLanguageChanged(this, [this] {
        for (QVariant &value : m_rows) {
            QVariantMap row = value.toMap();
            renderCollectorTexts(row);
            value = row;
        }
        Q_EMIT choicesChanged();
        Q_EMIT changed();
    });
}

ImportRecordsController::~ImportRecordsController() = default;

void ImportRecordsController::renderCollectorTexts(QVariantMap &row)
{
    // error_refs / warning_refs parallel errors / warnings (contracts/collector-texts.md).
    // The Chinese stays where it was: the dialog counts errors and de-duplicates
    // warnings by it, whatever the language on screen.
    row.insert(QStringLiteral("error_texts"),
               collector_text::renderList(row.value(QStringLiteral("error_refs")),
                                          row.value(QStringLiteral("errors"))));
    row.insert(QStringLiteral("warning_texts"),
               collector_text::renderList(row.value(QStringLiteral("warning_refs")),
                                          row.value(QStringLiteral("warnings"))));
}

bool ImportRecordsController::busy() const
{
    return m_pendingScreenshots || m_ocr->busy() || m_phase == QLatin1String("ocr")
        || m_phase == QLatin1String("preview") || committing();
}

void ImportRecordsController::setBackend(IBackend *backend)
{
    if (m_backend == backend)
        return;
    if (busy() && !committing())
        cancel();
    m_backend = backend;
}

void ImportRecordsController::setOcrApplicationDirectoryForTesting(const QString &directory)
{
    if (!busy() && QFileInfo(directory).isAbsolute())
        m_testOcrRoot = QDir::cleanPath(directory);
}

void ImportRecordsController::setOcrComponentStartForTesting(std::function<void(const QString &, const QString &)> start)
{
    m_componentStartForTesting = std::move(start);
}

QString ImportRecordsController::ocrComponentState() const
{
    return m_pendingScreenshots ? m_pendingScreenshots->state : QString();
}

bool ImportRecordsController::ocrMirrorAvailable() const
{
    return m_pendingScreenshots && m_pendingScreenshots->mirrorAvailable;
}

void ImportRecordsController::setNetworkPathCheckForTesting(std::function<bool(const QString &)> isNetwork)
{
    m_networkPath = std::move(isNetwork);
}

void ImportRecordsController::setDefaultRegion(const QString &region)
{
    const bool named = region == QLatin1String("CN") || region == QLatin1String("TC")
        || region == QLatin1String("GLOBAL");
    const QString value = named ? region : QString();
    if (m_defaultRegion == value)
        return;
    m_defaultRegion = value;
    Q_EMIT changed();
}

QString ImportRecordsController::regionName(const QString &region)
{
    if (region == QLatin1String("CN"))
        return tr("国服");
    if (region == QLatin1String("TC"))
        return tr("繁中服");
    if (region == QLatin1String("GLOBAL"))
        return tr("国际服");
    return tr("未知区服");
}

QString ImportRecordsController::statusText() const
{
    if (m_pendingScreenshots) {
        if (m_pendingScreenshots->state == QLatin1String("probe"))
            return tr("正在检查本机图片识别组件…");
        if (m_pendingScreenshots->state == QLatin1String("verifying"))
            return tr("正在校验图片识别组件…");
        return m_pendingScreenshots->status.text();
    }
    if (m_phase == QLatin1String("ocr"))
        return tr("正在本地识别 %1 / %2：%3").arg(m_ocr->completedImages() + 1).arg(m_ocr->totalImages()).arg(m_ocr->currentFile());
    if (m_phase == QLatin1String("preview"))
        return tr("正在读取内容并检查重复记录，尚未保存到历史记录。");
    if (m_phase == QLatin1String("commit"))
        return tr("正在保存选中的本人记录，请等待保存结果。");
    if (m_phase == QLatin1String("complete")) {
        const int importedCount = m_commitResult.value(QStringLiteral("imported_count")).toInt();
        const int duplicateCount = m_commitResult.value(QStringLiteral("duplicate_count")).toInt();
        const int conflictCount = m_commitResult.value(QStringLiteral("conflict_count")).toInt();
        const int deducted = m_commitResult.value(QStringLiteral("baseline_deducted_count")).toInt();
        if (deducted <= 0)
            return tr("已导入 %1 条，跳过重复 %2 条；冲突 %3 条，保留本地记录。")
                .arg(importedCount).arg(duplicateCount).arg(conflictCount);
        const QVariantList adjustments = m_commitResult.value(QStringLiteral("baseline_adjustments")).toList();
        if (!adjustments.isEmpty()) {
            QStringList details;
            for (const QVariant &value : adjustments) {
                const QVariantMap adjustment = value.toMap();
                const int regionDeducted = adjustment.value(QStringLiteral("baseline_deducted_count")).toInt();
                if (regionDeducted <= 0) continue;
                // Named as the baseline preview the user confirmed named it (audit 2026-11-03 L2-5).
                details.append(tr("%1：扣除 %2 次，起始次数改为 %3")
                    .arg(regionName(adjustment.value(QStringLiteral("region")).toString())).arg(regionDeducted)
                    .arg(adjustment.value(QStringLiteral("baseline_completed_count")).toInt()));
            }
            return tr("已导入 %1 条，跳过重复 %2 条；冲突 %3 条，保留本地记录。")
                .arg(importedCount).arg(duplicateCount).arg(conflictCount) + QStringLiteral("\n") + details.join(QStringLiteral("；"));
        }
        const int baseline = m_commitResult.value(QStringLiteral("baseline_completed_count")).toInt();
        return tr("已导入 %1 条，跳过重复 %2 条；冲突 %3 条，保留本地记录。"
                  "起始次数已从 %4 改为 %5，扣除已包含的 %6 次通关，避免重复计算。")
            .arg(importedCount).arg(duplicateCount).arg(conflictCount)
            .arg(baseline + deducted).arg(baseline).arg(deducted);
    }
    if (pendingCommitConfirmation())
        return tr("上次保存结果尚未确认，暂时不能修改内容和勾选。请点「重试确认保存」确认同一批次，避免重复保存。");
    if (!m_rows.isEmpty() && !previewValid())
        return tr("内容已修改，请点「重新校验」。仍可导入的记录会保留原来的勾选。");
    if (previewValid())
        return m_rows.isEmpty() ? tr("此来源没有记录可预览。请检查文件内容或列映射。")
                               : tr("请确认是自己的指导者任务，并核对结果。已确认的通关正常计数；游戏时间可留空以后补，结果未知的记录不计通关。");
    return tr("选择文件、拖入图片，或粘贴截图和表格。未提供结果时会预填为通关，请在预览中确认；未知游戏时间会留空。");
}

QString ImportRecordsController::sourceKindForPath(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("csv")) return QStringLiteral("CSV");
    if (suffix == QLatin1String("xlsx")) return QStringLiteral("XLSX");
    if (suffix == QLatin1String("xls")) return QStringLiteral("XLS");
    if (suffix == QLatin1String("json")) return QStringLiteral("JSON");
    if (suffix == QLatin1String("db") || suffix == QLatin1String("sqlite") || suffix == QLatin1String("sqlite3")) return QStringLiteral("BACKUP");
    if (suffix == QLatin1String("png") || suffix == QLatin1String("jpg") || suffix == QLatin1String("jpeg")
        || suffix == QLatin1String("webp") || suffix == QLatin1String("bmp")) return QStringLiteral("SCREENSHOT");
    return {};
}

QString ImportRecordsController::localPath(const QVariant &pathOrUrl)
{
    QString path;
    const QUrl url = pathOrUrl.toUrl();
    if (url.isLocalFile()) {
        if (!url.host().isEmpty())
            return {};
        path = url.toLocalFile();
    } else {
        const QString text = pathOrUrl.toString();
        if (text.contains(QStringLiteral("://")))
            return {};
        path = text;
    }
    path = QDir::fromNativeSeparators(path);
    if (path.startsWith(QStringLiteral("//")) || !QFileInfo(path).isAbsolute())
        return {};
    return QDir::cleanPath(path);
}

void ImportRecordsController::beginInput(const QString &kind, const QString &name)
{
    ++m_generation;
    m_previewClient->cancel();
    m_sourceKind = kind;
    m_sourceName = name;
    m_filePath.clear();
    m_text.clear();
    m_candidates = {};
    m_sourceImages.clear();
    m_screenshotSnapshots.clear();
    m_screenshotStaging.clear();
    m_restoreSelection.clear();
    m_hasAcceptedPreview = false;
    m_preselectAgain = false;
    m_batchCommitted = false;
    m_evidence.clear();
    m_rows.clear();
    m_summary.clear();
    m_commitResult.clear();
    m_pendingCommitPayload = {};
    m_columnMapping.clear();
    m_error.clear();
    m_current = -1;
    m_ownConfirmed = false;
    m_deductChosen = false;
    m_deduct = false;
    // A new batch starts in the 显示时区's default unless the player picked a zone.
    if (!m_timeZoneChosen)
        m_timeZone = defaultTimeZone();
    m_phase = QStringLiteral("editing");
    invalidatePreview(false);
}

bool ImportRecordsController::appendsToScreenshotBatch() const
{
    // Cards whose first preview failed were never shown: they are no batch to add to, and they
    // neither refuse the same screenshot again nor count toward the 20 images (audit 2026-11-03 I3-1).
    return m_sourceKind == QLatin1String("SCREENSHOT") && m_hasAcceptedPreview && !m_rows.isEmpty()
        && !m_sourceImages.isEmpty() && !m_candidates.isEmpty() && !m_batchCommitted;
}

QString ImportRecordsController::screenshotSourceName(const QStringList &paths, bool forDisplay) const
{
    if (paths.isEmpty())
        return {};
    const QString first = QFileInfo(paths.first()).fileName();
    if (paths.size() == 1)
        return first.left(500);
    // The sent name is stored as provenance and hashed into the duplicate fingerprint,
    // so it is the zh-CN wording in every interface language (audit H2-2).
    const QString pattern = forDisplay ? tr("%1 等 %2 张截图") : QStringLiteral("%1 等 %2 张截图");
    // One arg() call: a chained one would also replace a "%2" in the file's own name.
    return pattern.arg(first, QString::number(paths.size())).left(500);
}

QString ImportRecordsController::sourceLabel() const
{
    if (m_sourceKind == QLatin1String("PASTE"))
        return tr("粘贴的表格");
    if (m_sourceKind == QLatin1String("SCREENSHOT") && !m_sourceImages.isEmpty())
        return screenshotSourceName(m_sourceImages, true);
    return m_sourceName;
}

void ImportRecordsController::discardAppend(const LiveText &message)
{
    m_phase = m_screenshotStaging.discard();
    m_error = message;
    Q_EMIT changed();
}

void ImportRecordsController::reset()
{
    if (committing() || pendingCommitConfirmation())
        return;
    cancel();
    beginInput({}, {});
    m_columnMapping.clear();
    m_phase = QStringLiteral("empty");
    Q_EMIT changed();
}

void ImportRecordsController::chooseFiles()
{
    if (busy() || pendingCommitConfirmation())
        return;
    const QStringList files = QFileDialog::getOpenFileNames(nullptr, tr("选择导入记录或截图"), {},
        tr("记录和图片 (*.csv *.xls *.xlsx *.json *.db *.sqlite *.sqlite3 *.png *.jpg *.jpeg *.webp *.bmp);;记录文件 (*.csv *.xls *.xlsx *.json *.db *.sqlite *.sqlite3);;截图 (*.png *.jpg *.jpeg *.webp *.bmp)"));
    if (files.isEmpty())
        return;
    QVariantList paths;
    for (const QString &file : files)
        paths.append(file);
    importFiles(paths);
}

QString ImportRecordsController::templateInstructions() const
{
    QFile file(QStringLiteral(":/resources/import-templates/instructions.txt"));
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll())
                                        : tr("填写说明不可用，请重新安装完整的软件。");
}

void ImportRecordsController::saveTemplate(const QString &format)
{
    if (busy() || pendingCommitConfirmation())
        return;
    const QString kind = format.trimmed().toUpper();
    if (kind != QLatin1String("XLSX") && kind != QLatin1String("JSON")) {
        saveTemplateToPath(kind, {});
        return;
    }
    const QString suffix = kind == QLatin1String("XLSX") ? QStringLiteral("xlsx") : QStringLiteral("json");
    QFileDialog chooser(nullptr, kind == QLatin1String("XLSX") ? tr("保存 Excel 导入模板") : tr("保存 JSON 导入模板"));
    chooser.setAcceptMode(QFileDialog::AcceptSave);
    chooser.setFileMode(QFileDialog::AnyFile);
    chooser.setDefaultSuffix(suffix);
    chooser.setDirectory(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
    chooser.setNameFilter(kind == QLatin1String("XLSX") ? tr("Excel 工作簿 (*.xlsx)") : tr("JSON 文件 (*.json)"));
    chooser.selectFile(tr("导随记录导入模板.%1").arg(suffix));
    if (chooser.exec() != QDialog::Accepted || chooser.selectedFiles().isEmpty()) {
        m_templateError.clear();
        m_templateStatus = [] { return tr("已取消保存模板。"); };
        Q_EMIT changed();
        return;
    }
    saveTemplateToPath(kind, chooser.selectedFiles().constFirst());
}

bool ImportRecordsController::saveTemplateToPath(const QString &format, const QString &path)
{
    if (busy() || pendingCommitConfirmation())
        return false;
    m_templateStatus.clear();
    m_templateError.clear();
    const QString kind = format.trimmed().toUpper();
    QString suffix;
    if (kind == QLatin1String("XLSX"))
        suffix = QStringLiteral("xlsx");
    else if (kind == QLatin1String("JSON"))
        suffix = QStringLiteral("json");
    const QString target = localPath(path);
    {
        if (suffix.isEmpty()) {
            m_templateError = [] { return tr("请选择 Excel 或 JSON 模板。"); };
        } else if (target.isEmpty() || QFileInfo(target).suffix().compare(suffix, Qt::CaseInsensitive) != 0) {
            m_templateError = [suffix] { return tr("请保存为本地 .%1 文件。").arg(suffix); };
        } else {
            QFile source(QStringLiteral(":/resources/import-templates/personal-records.") + suffix);
            if (!source.open(QIODevice::ReadOnly)) {
                m_templateError = [] { return tr("内嵌模板不可用，请重新安装完整的软件。"); };
            } else {
                const QByteArray bytes = source.readAll();
                QSaveFile output(target);
                if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit())
                    m_templateError = [reason = output.errorString()] { return tr("模板保存失败：%1").arg(reason); };
                else
                    m_templateStatus = [saved = QDir::toNativeSeparators(target)] {
                        return tr("模板已保存：%1。填写后返回导入记录，核对并勾选本人记录。").arg(saved);
                    };
            }
        }
    }

    Q_EMIT changed();
    return m_templateError.isEmpty();
}

void ImportRecordsController::importFiles(const QVariantList &pathsOrUrls)
{
    importSources(pathsOrUrls, {}, {});
}

bool ImportRecordsController::isLocalSource(const QString &path) const
{
    int linksLeft = 64;
    return staysOnLocalDrives(QDir::cleanPath(QFileInfo(path).absoluteFilePath()),
                              m_networkPath ? m_networkPath : std::function<bool(const QString &)>(systemNetworkPath),
                              linksLeft);
}

void ImportRecordsController::startOcrComponent(const QString &action, const QString &file)
{
    auto &pending = *m_pendingScreenshots;
    pending.action = action;
    pending.status.clear();
    if (action == QLatin1String("probe")) {
        pending.state = QStringLiteral("probe");
    } else if (action == QLatin1String("import")) {
        pending.state = QStringLiteral("verifying");
    } else {
        pending.state = QStringLiteral("downloading");
        pending.status = [] { return tr("正在连接下载源…"); };
    }
    const quint64 generation = m_generation;
    const QPointer<ImportRecordsController> guard(this);
    Q_EMIT changed();
    if (guard.isNull() || generation != m_generation)
        return;
    if (m_componentStartForTesting)
        m_componentStartForTesting(action, file);
    else
        m_componentJob->start(action, file);
}

void ImportRecordsController::componentFailed(const QString &code)
{
    if (!m_pendingScreenshots || m_pendingScreenshots->choosing())
        return;
    auto &pending = *m_pendingScreenshots;
    if (code == QLatin1String("elevated") || pending.action == QLatin1String("probe")) {
        // No missing-component result, so no consent prompt or network fallback.
        m_pendingScreenshots.reset();
        if (code == QLatin1String("elevated"))
            m_error = [] { return tr("请以普通用户身份重新打开软件，再使用图片识别。"); };
        else
            m_error = [] { return tr("无法检查图片识别组件，请重启软件后重试。"); };
        Q_EMIT changed();
        return;
    }
    if (pending.action == QLatin1String("github"))
        pending.mirrorAvailable = true;
    pending.state = QStringLiteral("failed");
    if (code == QLatin1String("disabled"))
        pending.status = [] { return tr("当前环境已停用下载，请导入离线组件包。"); };
    else if (code == QLatin1String("invalid") || pending.action == QLatin1String("import"))
        pending.status = [] { return tr("组件校验失败，请选择匹配当前版本的完整 ZIP 包或重新下载。"); };
    else
        pending.status = [] { return tr("下载失败，请检查网络后重试，或改用其他来源。"); };
    Q_EMIT changed();
}

void ImportRecordsController::componentReady(const QString &root)
{
    if (!m_pendingScreenshots || m_pendingScreenshots->choosing())
        return;
    const QString directory = localPath(root);
    if (directory.isEmpty() || !isLocalSource(directory)) {
        componentFailed(QStringLiteral("invalid"));
        return;
    }
    // Repeat the local-path checks: a selected file may have moved or become
    // a network link during the wait. Only this submission can use this root.
    auto pending = std::move(m_pendingScreenshots);
    importSources(pending->sources, pending->image, std::move(pending->directory), directory);
}

void ImportRecordsController::downloadOcrComponent(bool mirror)
{
    if (!m_pendingScreenshots || !m_pendingScreenshots->choosing() || (mirror && !ocrMirrorAvailable()))
        return;
    startOcrComponent(mirror ? QStringLiteral("gitcode") : QStringLiteral("github"));
}

void ImportRecordsController::chooseOcrComponent()
{
    if (!m_pendingScreenshots || !m_pendingScreenshots->choosing())
        return;
    const quint64 generation = m_generation;
    const QPointer<ImportRecordsController> guard(this);
    const QString path = QFileDialog::getOpenFileName(nullptr, tr("选择离线图片识别组件包"), {}, tr("组件包 (*.zip)"));
    if (!guard.isNull() && generation == m_generation && !path.isEmpty())
        importOcrComponent(path);
}

void ImportRecordsController::importOcrComponent(const QString &zipPath)
{
    if (!m_pendingScreenshots || !m_pendingScreenshots->choosing())
        return;
    const QString file = localPath(zipPath);
    if (file.isEmpty() || !isLocalSource(file) || !file.endsWith(QLatin1String(".zip"), Qt::CaseInsensitive)
        || !QFileInfo(file).isFile()) {
        m_pendingScreenshots->state = QStringLiteral("failed");
        m_pendingScreenshots->status = [] { return tr("请选择本机磁盘上的 ZIP 组件包。"); };
        Q_EMIT changed();
        return;
    }
    startOcrComponent(QStringLiteral("import"), file);
}

void ImportRecordsController::importSources(const QVariantList &pathsOrUrls, const QImage &clipboardImage,
                                            std::unique_ptr<QTemporaryDir> clipboardDirectory, const QString &verifiedRoot)
{
    if (busy() || pendingCommitConfirmation() || pathsOrUrls.isEmpty())
        return;
    QStringList files;
    QString kind;
    for (const QVariant &value : pathsOrUrls) {
        const QString path = localPath(value);
        const QString nextKind = sourceKindForPath(path);
        // Every source on this computer's own disks, as the Collector requires of the ones it
        // reads, checked before anything is read: a screenshot on a network drive, or behind a
        // link that leads onto one, is never opened (audit 2026-11-03 I3-4).
        if (!path.isEmpty() && !nextKind.isEmpty() && !isLocalSource(path)) {
            fail(collector_text::live(collector_text::textRef("import.preview.path_not_local"), QString()));
            return;
        }
        if (path.isEmpty() || nextKind.isEmpty() || (!clipboardDirectory && !QFileInfo(path).isFile())) {
            fail(LiveText([] { return tr("请选择可读取的本地 CSV、XLS、XLSX、JSON、数据库或截图文件。"); }));
            return;
        }
        if (!kind.isEmpty() && kind != nextKind) {
            fail(LiveText([] { return tr("截图可以一次选择多张；表格和数据库请按来源逐个导入。"); }));
            return;
        }
        kind = nextKind;
        files.append(path);
    }
    if (files.size() > 1 && kind != QLatin1String("SCREENSHOT")) {
        fail(LiveText([] { return tr("请选择一个记录文件。多张截图可以同时识别。"); }));
        return;
    }
    if (kind == QLatin1String("SCREENSHOT")) {
        const bool append = appendsToScreenshotBatch();
        const auto selection = ScreenshotImportStaging::validateSelection(
            files, append ? m_sourceImages : QStringList(), OfflineOcrEngine::MaxImages);
        if (selection.failure == ScreenshotSelectionFailure::AlreadyAccepted) {
            fail(LiveText([name = selection.fileName] { return tr("截图「%1」已在本批次中，没有重复添加；原批次已保留。").arg(name); }));
            return;
        }
        if (selection.failure == ScreenshotSelectionFailure::RepeatedSelection) {
            fail(LiveText([name = selection.fileName] { return tr("截图「%1」选择了两次，请每张截图只选一次。").arg(name); }));
            return;
        }
        if (selection.failure == ScreenshotSelectionFailure::TooMany) {
            fail(LiveText([] { return tr("同一批次最多 %1 张截图；原批次已保留。").arg(OfflineOcrEngine::MaxImages); }));
            return;
        }
        if (m_testOcrRoot.isEmpty()) {
            // A download can outlive either the selected files or the verified
            // directory. Reject them before beginInput can replace a table.
            QString error = clipboardDirectory ? QString() : OfflineOcrEngine::inputFileError(files);
            if (error.isEmpty() && !verifiedRoot.isEmpty())
                error = OfflineOcrEngine::dependencyError(verifiedRoot);
            if (!error.isEmpty()) {
                m_error = LiveText::verbatim(error);
                Q_EMIT changed();
                return;
            }
        }
        if (verifiedRoot.isEmpty() && m_testOcrRoot.isEmpty()) {
            m_pendingScreenshots = std::make_unique<PendingScreenshots>();
            m_pendingScreenshots->sources = pathsOrUrls;
            m_pendingScreenshots->image = clipboardImage;
            m_pendingScreenshots->directory = std::move(clipboardDirectory);
            startOcrComponent(QStringLiteral("probe"));
            return;
        }
        if (append) {
            m_screenshotStaging.begin(files, m_phase);
            m_error.clear();
            if (previewValid())
                rememberSelectedIndices();
        } else {
            beginInput(kind, screenshotSourceName(files));
            m_sourceImages = files;
        }
        m_phase = QStringLiteral("ocr");
        if (!m_ocr->startInput(files, clipboardImage, std::move(clipboardDirectory),
                               verifiedRoot.isEmpty() ? m_testOcrRoot : verifiedRoot)) {
            if (append) {
                discardAppend(m_error);
            } else {
                m_sourceImages.clear();
                m_phase = QStringLiteral("editing");
            }
            Q_EMIT changed();
        }
    } else {
        beginInput(kind, QFileInfo(files.first()).fileName().left(500));
        m_filePath = files.first();
        revalidate();
    }
    Q_EMIT changed();
}

void ImportRecordsController::pasteClipboard()
{
    if (busy() || pendingCommitConfirmation())
        return;
    QClipboard *clipboard = QGuiApplication::clipboard();
    const QMimeData *mime = clipboard ? clipboard->mimeData() : nullptr;
    if (!mime) {
        fail(LiveText([] { return tr("剪贴板没有可导入的内容。"); }));
        return;
    }
    if (mime->hasImage()) {
        if (appendsToScreenshotBatch() && m_sourceImages.size() >= OfflineOcrEngine::MaxImages) {
            fail(LiveText([] { return tr("同一批次最多 %1 张截图；原批次已保留。").arg(OfflineOcrEngine::MaxImages); }));
            return;
        }
        const QImage image = clipboard->image();
        if (image.isNull() || static_cast<qint64>(image.width()) * image.height() > OfflineOcrEngine::MaxPixels) {
            fail(LiveText([] { return tr("剪贴板图片无法读取或超过 5000 万像素。"); }));
            return;
        }
        auto directory = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/mentor-import-clipboard-XXXXXX"));
        if (!directory->isValid()) {
            fail(LiveText([] { return tr("无法创建剪贴板图片副本，请检查本地磁盘权限。"); }));
            return;
        }
        const QString path = directory->filePath(QUuid::createUuid().toString(QUuid::WithoutBraces) + QStringLiteral(".png"));
        importSources({path}, image, std::move(directory));
        return;
    }
    if (mime->hasUrls()) {
        QVariantList urls;
        const QList<QUrl> mimeUrls = mime->urls();
        for (const QUrl &url : mimeUrls)
            urls.append(url);
        importFiles(urls);
        return;
    }
    if (mime->hasText()) {
        importText(mime->text());
        return;
    }
    fail(LiveText([] { return tr("剪贴板中没有截图、文件或表格文字。"); }));
}

void ImportRecordsController::importText(const QString &text)
{
    if (busy() || pendingCommitConfirmation())
        return;
    if (text.trimmed().isEmpty() || text.size() > 1024LL * 1024) {
        fail(LiveText([] { return tr("请粘贴非空表格文字，大小不超过 1 MiB。"); }));
        return;
    }
    // Stored provenance and part of the duplicate fingerprint: zh-CN in every language (H2-2).
    beginInput(QStringLiteral("PASTE"), QStringLiteral("粘贴的表格"));
    m_text = text;
    revalidate();
}

void ImportRecordsController::recognizeImage(const ScreenshotImportBatch &batch, const QString &error)
{
    if (m_phase != QLatin1String("ocr"))
        return;
    if (!error.isEmpty()) {
        // A screenshot that yields no record ends the batch as an unreadable one does (audit
        // I3-5), and at once: the screenshots after it would only be read to be discarded,
        // up to 90 s each. The message names it, so it can be left out (review 2026-12-16 M15).
        m_error = [name = QFileInfo(m_recognizedSource).fileName(), error] {
            return tr("截图「%1」：%2").arg(name, error);
        };
        m_ocr->cancel();
        return;
    }
    if (batch.candidates.isEmpty())
        return;
    if (screenshotPreviewBytes(batch.snapshots) + screenshotPreviewBytes(m_screenshotSnapshots)
        + screenshotPreviewBytes(m_screenshotStaging.snapshots()) > MaxScreenshotPreviewBytes) {
        m_error = [] { return tr("截图预览超过 %1 MiB，请减少本次选择的截图。").arg(MaxScreenshotPreviewBytes / (qint64{1024} * 1024)); };
        m_ocr->cancel();
        return;
    }
    if (m_candidates.size() + m_screenshotStaging.candidateCount() + batch.candidates.size() > 1000) {
        m_error = [] { return tr("识别到的记录超过 1000 条，请分批导入。"); };
        m_ocr->cancel();
        return;
    }
    if (m_screenshotStaging.active()) {
        m_screenshotStaging.append(batch);
    } else {
        for (const auto &candidate : batch.candidates)
            m_candidates.append(candidate);
        m_evidence.append(batch.evidence);
        m_screenshotSnapshots.insert(batch.snapshots);
    }
}

bool ImportRecordsController::revalidationFits(int row, const QJsonObject &candidate, qint64 extraBytes) const
{
    // Every edit, zone change and 重新校验 re-sends the whole batch in one request. The Collector
    // re-checks it only while its candidates stay within its budget, measured as it measures them,
    // and IpcClient sends nothing whose envelope exceeds one frame. Refusing a change that would
    // cross either keeps an accepted batch committable as it is (audit H2-3, RV3-1, RV5-1).
    // extraBytes is what the change adds; a shorter zone does not make the candidates smaller.
    // A UUID has the length of every real request id.
    QJsonObject request = previewRequest();
    QJsonArray rows = request.value(QStringLiteral("rows")).toArray();
    if (row >= 0 && row < rows.size()) {
        rows[row] = candidate;
        request.insert(QStringLiteral("rows"), rows);
    }
    if (collectorJsonBytes(rows) + std::max<qint64>(extraBytes, 0) > kMaxRecheckCandidateBytes)
        return false;
    const QJsonObject envelope = ipc::makeRequest(QStringLiteral("00000000-0000-4000-8000-000000000000"),
                                                  QStringLiteral("PreviewRunImport"), request);
    return QJsonDocument(envelope).toJson(QJsonDocument::Compact).size() + extraBytes <= ipc::kMaxFrameBytes;
}

RunImportSource ImportRecordsController::previewSource() const
{
    RunImportSource source;
    source.rows = m_screenshotStaging.mergedCandidates(m_candidates);
    // Keep positions without letting a lossy projection enter the duplicate index.
    // An empty object always fails the Collector's empty-row check.
    for (int i = 0; i < m_rows.size() && i < source.rows.size(); ++i)
        if (m_rows.at(i).toMap().value(QStringLiteral("source_error")).toBool())
            source.rows[i] = QJsonObject{};
    source.kind = m_sourceKind;
    source.name = !m_screenshotStaging.active() ? m_sourceName : screenshotSourceName(m_sourceImages + m_screenshotStaging.images());
    source.timeZone = m_timeZone;
    source.pageSize = 100;
    // Edited candidates take precedence; the file or text is read only before the first preview.
    source.filePath = m_filePath;
    source.text = m_text;
    source.columnMapping = QJsonObject::fromVariantMap(m_columnMapping);
    return source;
}

QJsonObject ImportRecordsController::previewRequest() const
{
    return IBackend::previewRunImportPayload(previewSource());
}

void ImportRecordsController::revalidate()
{
    if (busy())
        return;
    if (pendingCommitConfirmation()) {
        fail(LiveText([] { return tr("请先重试确认上一批保存结果，再开始新的预览。"); }));
        return;
    }
    if (m_sourceKind.isEmpty() || (m_candidates.isEmpty() && m_filePath.isEmpty() && m_text.isEmpty())) {
        fail(LiveText([] { return tr("请先选择导入来源。"); }));
        return;
    }
    if (!m_backend || !m_backend->isConnected()) {
        // 重新校验 is on screen only with rows; before any were shown the batch is added again (I3-1).
        if (m_screenshotStaging.active())
            discardAppend(LiveText([] { return tr("后台服务尚未连接，未添加新记录，原批次已保留。连接恢复后可重试。"); }));
        else
            fail(LiveText([shown = !m_rows.isEmpty()] {
                return shown ? tr("后台服务尚未连接，输入已保留。连接恢复后请点「重新校验」。")
                             : tr("后台服务尚未连接，这批记录还没有读取。连接恢复后请重新添加这批文件、截图或表格。");
            }));
        return;
    }
    // Every candidate goes back. A batch the Collector would refuse to re-check, or that would
    // not fit one frame, keeps its accepted preview and the new screenshots are not sent (RV3-1).
    if (!revalidationFits(-1, {})) {
        if (m_screenshotStaging.active())
            discardAppend(LiveText([] { return tr("加入新截图后这批记录太大，无法校验。未添加新记录，原批次已保留；请把新截图放到下一批导入。"); }));
        else
            fail(LiveText([] { return tr("这批记录太大，无法重新校验，当前内容没有改动。请分成几批重新导入。"); }));
        return;
    }
    if (!m_screenshotStaging.active() && previewValid())
        invalidatePreview();
    m_error.clear();
    m_phase = QStringLiteral("preview");
    const quint64 generation = ++m_generation;
    Q_EMIT changed();
    if (generation != m_generation)
        return;
    m_previewClient->start(m_backend, previewSource(), [this, generation](const ImportPreviewResult &result) {
        if (generation != m_generation)
            return;
        m_phase = QStringLiteral("editing");
        if (result.failure == ImportPreviewFailure::None) {
            acceptPreview(result.payload);
            return;
        }
        const LiveText error([failure = result.failure, unknownMessage = result.unknownMessage,
                              refusal = result.refusal, shown = !m_rows.isEmpty()] {
            if (failure == ImportPreviewFailure::Disconnected)
                return shown ? tr("后台服务尚未连接，输入已保留。连接恢复后请点「重新校验」。")
                             : tr("后台服务尚未连接，这批记录还没有读取。连接恢复后请重新添加这批文件、截图或表格。");
            if (failure == ImportPreviewFailure::Incomplete)
                return shown ? tr("未收到完整预览，暂时不能导入。请点「重新校验」重试；仍失败时请更新软件。")
                             : tr("未收到完整预览，这批记录还没有读取。请重新添加这批文件、截图或表格后重试；仍失败时请更新软件。");
            if (unknownMessage)
                return tr("当前后台服务版本不支持导入，请更新软件后重试。");
            if (!refusal.isEmpty())
                return refusal.text();
            return shown ? tr("预览未完成，输入已保留。请点「重新校验」重试。")
                         : tr("预览未完成，这批记录还没有读取。请重新添加这批文件、截图或表格后重试。");
        });
        if (m_screenshotStaging.active())
            discardAppend(error);
        else
            fail(error);
    });
}

void ImportRecordsController::acceptPreview(const QVariantMap &payload)
{
    const QString previewId = payload.value(QStringLiteral("preview_id")).toString();
    // The rows this reading shows for the first time: all of a first reading, the new cards of an append.
    int firstNew = m_hasAcceptedPreview ? -1 : 0;
    if (m_screenshotStaging.active())
        firstNew = static_cast<int>(m_candidates.size());
    if (m_screenshotStaging.active()
        && payload.value(QStringLiteral("rows")).toList().size() != m_candidates.size() + m_screenshotStaging.candidateCount()) {
        discardAppend(LiveText([] { return tr("未收到新截图的完整预览，原批次已保留。请重新添加截图并校验。"); }));
        return;
    }
    if (m_screenshotStaging.active()) {
        const auto accepted = m_screenshotStaging.take();
        m_sourceImages.append(accepted.images);
        m_sourceName = screenshotSourceName(m_sourceImages);
        m_evidence.append(accepted.evidence);
        m_screenshotSnapshots.insert(accepted.snapshots);
    }
    m_previewId = previewId;
    const QVariantList previousRows = std::move(m_rows);
    m_rows = payload.value(QStringLiteral("rows")).toList();
    m_summary = payload.value(QStringLiteral("summary")).toMap();
    m_candidates = {};
    m_selected.clear();
    // A batch twin points to an earlier candidate. Rows without a stable run_id
    // (including screenshots) get a fresh run UUID on each Collector preview.
    QHash<QString, QString> refreshedRunIds;
    const bool hasSourceRows = m_sourceKind == QLatin1String("PASTE") || m_sourceKind == QLatin1String("CSV")
        || m_sourceKind == QLatin1String("XLS") || m_sourceKind == QLatin1String("XLSX") || m_sourceKind == QLatin1String("JSON");
    for (int i = 0; i < m_rows.size(); ++i) {
        QVariantMap row = m_rows[i].toMap();
        const auto previous = previousRows.value(i).toMap();
        if (previous.value(QStringLiteral("source_error")).toBool()) {
            // Restore the source diagnostics in place, using this preview's commit numbering.
            const auto number = row.value(QStringLiteral("row_number"));
            const auto status = row.value(QStringLiteral("status")).toString();
            if (status != QLatin1String("invalid")) {
                m_summary[status] = qMax(0, m_summary.value(status).toInt() - 1);
                const auto invalid = QStringLiteral("invalid");
                m_summary[invalid] = m_summary.value(invalid).toInt() + 1;
            }
            const auto incomplete = QStringLiteral("incomplete");
            m_summary[incomplete] = m_summary.value(incomplete).toInt()
                + previous.value(incomplete).toBool() - row.value(incomplete).toBool();
            row = previous;
            row.insert(QStringLiteral("row_number"), number);
        }
        // The original sheet can have gaps. Only row_number belongs to the current commit.
        if (hasSourceRows)
            row.insert(QStringLiteral("source_row_number"),
                       previous.value(QStringLiteral("source_row_number"), row.value(QStringLiteral("row_number"))));
        row.insert(QStringLiteral("source_error"), hasSourceError(row));
        const QVariantMap candidate = row.value(QStringLiteral("candidate")).toMap();
        m_candidates.append(QJsonObject::fromVariantMap(candidate));
        // Preserve Desktop-only OCR warnings and source coordinates separately.
        if (i < m_evidence.size())
            row.insert(QStringLiteral("evidence"), m_evidence[i]);
        renderCollectorTexts(row);
        const bool selectable = row.value(QStringLiteral("can_import")).toBool();
        // Screenshot text always requires explicit row selection after checking
        // the source. Duplicate/conflict/invalid rows never become selected, and a
        // possible duplicate is only ever ticked by the user (audit H2-1).
        const int number = row.value(QStringLiteral("row_number")).toInt();
        // Reading a first preview again with the default region decides afresh (applyDefaultRegion).
        const bool suspect = row.value(QStringLiteral("status")).toString() == QLatin1String("possible_duplicate");
        const bool restoring = m_hasAcceptedPreview && !m_preselectAgain;
        bool selected = selectable && !suspect && m_sourceKind != QLatin1String("SCREENSHOT");
        if (restoring) {
            selected = selectable && m_restoreSelection.contains(i);
            if (selected && suspect) {
                const auto oldMatch = previous.value(QStringLiteral("matching_run_id")).toString().toLower();
                const auto newMatch = row.value(QStringLiteral("matching_run_id")).toString().toLower();
                selected = previous.value(QStringLiteral("status")).toString() == QLatin1String("possible_duplicate")
                    && refreshedRunIds.value(oldMatch, oldMatch) == newMatch;
            }
            if (candidate.value(QStringLiteral("run_id")).toString().isEmpty()
                && previous.value(QStringLiteral("candidate")).toMap().value(QStringLiteral("run_id")).toString().isEmpty()) {
                const auto oldId = previous.value(QStringLiteral("run")).toMap().value(QStringLiteral("run_id")).toString();
                const auto newId = row.value(QStringLiteral("run")).toMap().value(QStringLiteral("run_id")).toString();
                if (!oldId.isEmpty() && !newId.isEmpty())
                    refreshedRunIds.insert(oldId.toLower(), newId.toLower());
            }
        }
        row.insert(QStringLiteral("selected"), selected);
        if (selected)
            m_selected.insert(number);
        m_rows[i] = row;
    }
    m_hasAcceptedPreview = true;
    m_preselectAgain = false;
    m_restoreSelection.clear();
    m_current = m_rows.isEmpty() ? -1 : qBound(0, m_current, static_cast<int>(m_rows.size()) - 1);
    m_commitRequestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    Q_EMIT changed();
    if (firstNew >= 0)
        applyDefaultRegion(firstNew);
}

void ImportRecordsController::applyDefaultRegion(int firstNew)
{
    // Rows shown for the first time whose source names no region - no 区服 column, a blank cell, a
    // screenshot - take the default region through the user's batch pick path: on the previewed
    // candidates, which keep the identity (source_key) the first reading gave them, so an earlier
    // import of the same row is still recognised (audit 2026-11-03 H1-1). Only the region changes
    // (m_settingDefaultRegion). A record of this software (with its run_id) keeps the 未知区服 it
    // was recorded with.
    if (m_defaultRegion.isEmpty() || !m_backend || !m_backend->isConnected())
        return;
    QList<int> targets;
    for (int i = qMax(0, firstNew); i < m_candidates.size(); ++i) {
        if (m_rows.at(i).toMap().value(QStringLiteral("source_error")).toBool())
            continue;
        const QJsonObject candidate = m_candidates[i].toObject();
        const QString region = candidate.value(QStringLiteral("region")).toString();
        if (region.isEmpty() || (region == QLatin1String("UNKNOWN")
                                 && candidate.value(QStringLiteral("run_id")).toString().isEmpty()))
            targets.append(i);
    }
    // A screenshot is a dlog record, a CN source by nature: its duty names are Simplified-Chinese
    // CN names, matched against the CN catalogue, so it takes 国服 whatever the dashboard shows
    // (re-review 2026-11-03 RV3-1). The user can still pick another region by hand.
    const QString region = m_sourceKind == QLatin1String("SCREENSHOT") ? QStringLiteral("CN") : m_defaultRegion;
    const QVariantMap change{{QStringLiteral("region"), region}};
    // Too large to be read again: shown as read, and the region can still be picked by hand.
    if (targets.isEmpty()
        || !revalidationFits(-1, {}, collectorJsonBytes(QJsonObject::fromVariantMap(change)) * targets.size()))
        return;
    // A first preview is preselected again on the second reading, from what that reading says.
    m_preselectAgain = firstNew == 0;
    applyBatch(targets, change, true);
}

void ImportRecordsController::rememberSelectedIndices()
{
    m_restoreSelection.clear();
    for (int i = 0; i < m_rows.size(); ++i)
        if (m_selected.contains(m_rows[i].toMap().value(QStringLiteral("row_number")).toInt()))
            m_restoreSelection.insert(i);
}

void ImportRecordsController::invalidatePreview(bool rememberSelection)
{
    if (rememberSelection && previewValid())
        rememberSelectedIndices();
    else if (!rememberSelection)
        m_restoreSelection.clear();
    m_previewId.clear();
    m_commitRequestId.clear();
    m_selected.clear();
    for (int i = 0; i < m_rows.size(); ++i)
        patchRow(i, [](QVariantMap &row) { row.insert(QStringLiteral("selected"), false); });
}

void ImportRecordsController::patchRow(int index, const std::function<void(QVariantMap &row)> &edit)
{
    if (index < 0 || index >= m_rows.size())
        return;
    QVariantMap row = m_rows[index].toMap();
    edit(row);
    m_rows[index] = row;
}

void ImportRecordsController::applySelected(int index, bool selected)
{
    patchRow(index, [this, selected](QVariantMap &row) {
        const int number = row.value(QStringLiteral("row_number")).toInt();
        if (selected)
            m_selected.insert(number);
        else
            m_selected.remove(number);
        row.insert(QStringLiteral("selected"), selected);
    });
}

void ImportRecordsController::updateCandidate(int row, const QVariantMap &changes)
{
    if (busy() || pendingCommitConfirmation() || row < 0 || row >= m_candidates.size())
        return;
    if (row < m_rows.size() && m_rows.at(row).toMap().value(QStringLiteral("source_error")).toBool())
        return;
    QJsonObject candidate = m_candidates[row].toObject();
    bool candidateChanged = false;
    bool recordedTimeChanged = false;
    bool dutyNameChanged = false;
    bool dutyCategoryChanged = false;
    const bool regionChanged = changes.contains(QStringLiteral("region"))
        && changes.value(QStringLiteral("region")).toString() != candidate.value(QStringLiteral("region")).toString(QStringLiteral("UNKNOWN"));
    if (regionChanged) {
        const QString region = changes.value(QStringLiteral("region")).toString();
        if (region != QLatin1String("CN") && region != QLatin1String("TC")
            && region != QLatin1String("GLOBAL") && region != QLatin1String("UNKNOWN"))
            return;
    }
    for (auto it = changes.cbegin(); it != changes.cend(); ++it)
    {
        const QJsonValue value = QJsonValue::fromVariant(it.value());
        const bool sourceTime = it.key() == QLatin1String("source_recorded_at");
        const auto previous = sourceTime ? sourceRecordedAt(candidate) : candidate.value(it.key());
        // The editor sends null even when leaving a blank cell unchanged. Keep standalone UTC.
        if (sourceTime && blankSourceTime(previous) && blankSourceTime(value))
            continue;
        const bool clearingProjectedCategory = it.key() == QLatin1String("duty_category")
            && (value.isNull() || (value.isString() && value.toString().isEmpty()))
            && candidate.value(QStringLiteral("duty_category")).toString().isEmpty()
            && row < m_rows.size()
            && !m_rows[row].toMap().value(QStringLiteral("run")).toMap()
                    .value(QStringLiteral("duty_category")).toString().isEmpty();
        const bool clearingProjectedJob = it.key() == QLatin1String("job_id") && value.isNull()
            && !candidate.contains(QStringLiteral("job_id")) && row < m_rows.size()
            && !m_rows[row].toMap().value(QStringLiteral("run")).toMap().value(QStringLiteral("job_id")).isNull();
        if (previous.isUndefined() && (value.isNull() || (value.isString() && value.toString().isEmpty()))
            && !clearingProjectedCategory && !clearingProjectedJob)
            continue;
        if (previous != value || clearingProjectedCategory || clearingProjectedJob) {
            candidate.insert(it.key(), value);
            candidateChanged = true;
            recordedTimeChanged |= sourceTime;
            dutyNameChanged |= it.key() == QLatin1String("duty_name");
            dutyCategoryChanged |= it.key() == QLatin1String("duty_category");
        }
    }
    // The default region (applyDefaultRegion) sets the region only: nobody looked at the row, so
    // its duty keeps its identity, and a duty waiting for review keeps the suggestion and the
    // 「副本待复核」 flag (re-review 2026-11-03 RV3-1). A region the user picks does both below.
    if (regionChanged && !m_settingDefaultRegion) {
        for (const QString &key : {QStringLiteral("content_id"), QStringLiteral("territory_id"),
                                  QStringLiteral("duty_category"), QStringLiteral("duty_source")})
            candidate.remove(key);
        if (row < m_evidence.size() && changes.value(QStringLiteral("region")).toString() != QLatin1String("CN")) {
            const QVariantMap evidence = m_evidence[row].toMap();
            if (evidence.contains(QStringLiteral("ocr_duty_name"))) {
                candidate.insert(QStringLiteral("duty_name"), evidence.value(QStringLiteral("ocr_duty_name")).toString());
                dutyNameChanged = true;
            }
        }
    }
    // Before anything changes, the job evidence included: a refused edit leaves no trace.
    if (candidateChanged && !m_batchEditing && !revalidationFits(row, candidate)) {
        fail(LiveText([] { return tr("修改后这批记录太大，无法重新校验，这次修改没有保存。请缩短内容后再改。"); }));
        return;
    }
    bool evidenceReviewed = false;
    if ((regionChanged || changes.contains(QStringLiteral("job_id")) || changes.contains(QStringLiteral("duty_name")))
        && row < m_evidence.size()) {
        QVariantMap evidence = m_evidence[row].toMap();
        if (regionChanged && !m_settingDefaultRegion
            && changes.value(QStringLiteral("region")).toString() != QLatin1String("CN")) {
            evidence.remove(QStringLiteral("duty_candidate_name"));
            evidence.insert(QStringLiteral("duty_candidate_pending"), false);
            evidenceReviewed = true;
        }
        if (changes.contains(QStringLiteral("job_id"))
            && evidence.value(QStringLiteral("job_candidate_pending")).toBool()) {
            evidence.insert(QStringLiteral("job_candidate_pending"), false);
            evidenceReviewed = true;
        }
        if (changes.contains(QStringLiteral("duty_name"))
            && evidence.value(QStringLiteral("duty_candidate_pending")).toBool()) {
            evidence.insert(QStringLiteral("duty_candidate_pending"), false);
            evidenceReviewed = true;
        }
        if (evidenceReviewed)
            setRowEvidence(row, evidence);
    }
    if (!candidateChanged) {
        if (evidenceReviewed && !m_batchEditing)
            Q_EMIT changed();
        return;
    }
    if (dutyNameChanged) {
        // 旧副本身份不能跟随新名称。显式一次提供的新身份/类别仍保留；
        // 其他字段由下一次 Collector 预览按新名称重新推导。
        for (const QString &key : {QStringLiteral("content_id"), QStringLiteral("territory_id"),
                                  QStringLiteral("duty_category"), QStringLiteral("duty_source")}) {
            if (!changes.contains(key))
                candidate.remove(key);
        }
    }
    if (recordedTimeChanged) {
        candidate.remove(QStringLiteral("source_recorded_at_utc"));
        if (candidate.value(QStringLiteral("import_metadata")).isObject()) {
            QJsonObject metadata = candidate.value(QStringLiteral("import_metadata")).toObject();
            metadata.remove(QStringLiteral("source_recorded_at"));
            metadata.remove(QStringLiteral("source_recorded_at_utc"));
            candidate.insert(QStringLiteral("import_metadata"), metadata);
        }
    }
    m_candidates[row] = candidate;
    patchRow(row, [&](QVariantMap &display) {
        display.insert(QStringLiteral("candidate"), candidate.toVariantMap());
        if (dutyNameChanged || regionChanged) {
            QVariantMap run = display.value(QStringLiteral("run")).toMap();
            for (const QString &key : {QStringLiteral("content_id"), QStringLiteral("territory_id"),
                                      QStringLiteral("duty_category"), QStringLiteral("duty_source")})
                run.remove(key);
            if (regionChanged) run.insert(QStringLiteral("region"), changes.value(QStringLiteral("region")));
            display.insert(QStringLiteral("run"), run);
        } else if (dutyCategoryChanged) {
            QVariantMap run = display.value(QStringLiteral("run")).toMap();
            run.remove(QStringLiteral("duty_category"));
            display.insert(QStringLiteral("run"), run);
        }
    });
    if (m_batchEditing)
        return;
    invalidatePreview();
    m_commitResult.clear();
    m_phase = QStringLiteral("editing");
    if (regionChanged) Q_EMIT choicesChanged();
    Q_EMIT changed();
}

void ImportRecordsController::batchUpdateSelected(const QVariantMap &changes)
{
    if (busy() || pendingCommitConfirmation() || !previewValid() || m_selected.isEmpty() || changes.isEmpty())
        return;
    const QSet<QString> allowed{QStringLiteral("job_id"), QStringLiteral("job_name"),
                               QStringLiteral("result"), QStringLiteral("reflection_mood"), QStringLiteral("region")};
    for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
        if (!allowed.contains(it.key())) {
            fail(LiveText([] { return tr("批量设置只能修改区服、职业、结果和打本心情。"); }));
            return;
        }
    }
    QVariantMap normalized = changes;
    if (changes.contains(QStringLiteral("region"))) {
        const QSet<QString> regions{QStringLiteral("CN"), QStringLiteral("TC"), QStringLiteral("GLOBAL"), QStringLiteral("UNKNOWN")};
        if (!regions.contains(changes.value(QStringLiteral("region")).toString()))
            return;
    }
    if (changes.contains(QStringLiteral("job_name")) && !changes.contains(QStringLiteral("job_id"))) {
        fail(LiveText([] { return tr("请选择批量设置的职业。"); }));
        return;
    }
    if (changes.contains(QStringLiteral("job_id"))) {
        const QVariant id = changes.value(QStringLiteral("job_id"));
        QString name;
        bool eligible = id.isNull();
        const QVariantList choices = jobChoices();
        for (const QVariant &choice : choices) {
            const QVariantMap job = choice.toMap();
            if (!job.value(QStringLiteral("job_id")).isNull() && job.value(QStringLiteral("job_id")) == id) {
                eligible = true;
                name = job.value(QStringLiteral("job_name")).toString();
                break;
            }
        }
        if (!eligible) {
            fail(LiveText([] { return tr("请选择可参加指导者任务的战斗职业；不确定时可选「职业未知 / 待补充」。"); }));
            return;
        }
        normalized.insert(QStringLiteral("job_name"), name.isEmpty() ? QVariant() : QVariant(name));
    }
    if (changes.contains(QStringLiteral("result"))) {
        const QSet<QString> results{QStringLiteral("UNKNOWN"), QStringLiteral("COMPLETED"), QStringLiteral("LEFT_OR_ABANDONED"),
            QStringLiteral("CANCELLED_BEFORE_ENTRY"), QStringLiteral("DISCONNECTED"), QStringLiteral("INTERRUPTED")};
        if (!results.contains(changes.value(QStringLiteral("result")).toString())) {
            fail(LiveText([] { return tr("结果选项无法识别，请重新选择。"); }));
            return;
        }
    }
    if (changes.contains(QStringLiteral("reflection_mood"))) {
        const QSet<QString> moods{QStringLiteral("unknown"), QStringLiteral("good"), QStringLiteral("ok"), QStringLiteral("bad")};
        if (!moods.contains(changes.value(QStringLiteral("reflection_mood")).toString())) {
            fail(LiveText([] { return tr("心情选项无法识别，请重新选择。"); }));
            return;
        }
    }
    // 在整批预览失效之前冻结选中的真实数组下标。
    QList<int> targets;
    for (int i = 0; i < m_rows.size(); ++i) {
        const QVariantMap row = m_rows[i].toMap();
        if (row.value(QStringLiteral("can_import")).toBool()
            && m_selected.contains(row.value(QStringLiteral("row_number")).toInt()))
            targets.append(i);
    }
    // Each row grows by at most the changed fields written out once; checked for the whole
    // batch at once, since checking every row separately would serialise the batch per row.
    // The Collector's spelling is never shorter than Qt's, so it bounds both budgets.
    const qint64 growth = collectorJsonBytes(QJsonObject::fromVariantMap(normalized));
    if (!targets.isEmpty() && !revalidationFits(-1, {}, growth * targets.size())) {
        fail(LiveText([] { return tr("批量设置后这批记录太大，无法重新校验，没有修改任何记录。"); }));
        return;
    }
    if (!targets.isEmpty())
        applyBatch(targets, normalized, false);
}

void ImportRecordsController::applyBatch(const QList<int> &targets, const QVariantMap &changes, bool defaultRegion)
{
    invalidatePreview();
    m_commitResult.clear();
    {
        const QScopedValueRollback<bool> batchEditing(m_batchEditing, true);
        const QScopedValueRollback<bool> settingDefault(m_settingDefaultRegion, defaultRegion);
        for (int index : targets)
            updateCandidate(index, changes);
    }
    revalidate();
    if (changes.contains(QStringLiteral("region")))
        Q_EMIT choicesChanged();
}

void ImportRecordsController::setRowSelected(int row, bool selected)
{
    if (busy() || pendingCommitConfirmation() || !previewValid() || row < 0 || row >= m_rows.size())
        return;
    if (!m_rows[row].toMap().value(QStringLiteral("can_import")).toBool())
        return;
    applySelected(row, selected);
    Q_EMIT changed();
}

void ImportRecordsController::setRowEvidence(int row, const QVariantMap &evidence)
{
    m_evidence[row] = evidence;
    patchRow(row, [&evidence](QVariantMap &display) { display.insert(QStringLiteral("evidence"), evidence); });
}

void ImportRecordsController::confirmSelectedJobs()
{
    if (busy() || pendingCommitConfirmation() || !previewValid())
        return;
    bool confirmed = false;
    for (int i = 0; i < m_rows.size(); ++i) {
        if (!m_rows.at(i).toMap().value(QStringLiteral("selected")).toBool() || !jobCandidatePending(i))
            continue;
        QVariantMap evidence = m_evidence.at(i).toMap();
        evidence.insert(QStringLiteral("job_candidate_pending"), false);
        setRowEvidence(i, evidence);
        confirmed = true;
    }
    if (confirmed)
        Q_EMIT changed();
}

bool ImportRecordsController::jobCandidatePending(int index) const
{
    return index >= 0 && index < m_evidence.size()
        && m_evidence[index].toMap().value(QStringLiteral("job_candidate_pending")).toBool();
}

int ImportRecordsController::pendingJobSelectedCount() const
{
    int count = 0;
    for (int i = 0; i < m_rows.size(); ++i)
        count += m_rows[i].toMap().value(QStringLiteral("selected")).toBool() && jobCandidatePending(i);
    return count;
}

void ImportRecordsController::setAllImportableSelected(bool selected)
{
    if (busy() || pendingCommitConfirmation() || !previewValid())
        return;
    for (int i = 0; i < m_rows.size(); ++i) {
        if (!m_rows[i].toMap().value(QStringLiteral("can_import")).toBool())
            continue;
        applySelected(i, selected);
    }
    Q_EMIT changed();
}

void ImportRecordsController::commit()
{
    if (!canCommit() || !m_backend)
        return;
    const bool confirmingPreviousCommit = pendingCommitConfirmation();
    // What was asked, kept as it was for 重试确认保存 of an unanswered commit.
    QJsonObject request = m_pendingCommitPayload;
    if (!confirmingPreviousCommit) {
        QList<int> sorted = m_selected.values();
        std::ranges::sort(sorted);
        QJsonArray numbers;
        for (int number : std::as_const(sorted))
            numbers.append(number);
        request = {{QStringLiteral("preview_id"), m_previewId}, {QStringLiteral("row_numbers"), numbers}};
        // Only an answered question travels: an older Collector rejects fields it does not know,
        // and with no baseline or no contributing row there is nothing to deduct.
        if (baselineChoiceOffered() && deductFromBaseline())
            request.insert(QStringLiteral("deduct_from_baseline"), true);
    }
    QList<int> rowNumbers;
    const QJsonArray requestedNumbers = request.value(QStringLiteral("row_numbers")).toArray();
    for (const auto &number : requestedNumbers)
        rowNumbers.append(number.toInt());
    const quint64 generation = m_generation;
    m_phase = QStringLiteral("commit");
    m_error.clear();
    Q_EMIT changed();
    QPointer<BackendReply> reply = m_backend->commitRunImport(request.value(QStringLiteral("preview_id")).toString(),
        rowNumbers, request.value(QStringLiteral("deduct_from_baseline")).toBool(), m_commitRequestId);
    reply->whenDone(this, [this, generation, request, reply, confirmingPreviousCommit](bool ok, const QVariantMap &payload, const QString &, const QString &message) {
            if (generation != m_generation)
                return;
            m_phase = QStringLiteral("editing");
            if (!ok) {
                // A retry that never left cannot resolve an earlier unanswered commit, and
                // neither can ERR_DB_BUSY for the same request id: the Collector is still
                // writing that commit (audit 2026-11-26, I5-1). Keep the original batch
                // frozen until the Collector answers it. Only the Collector's import-busy
                // answer (import.busy) says that commit is still running; a locked
                // database rolled the attempt back, so it gets the ordinary busy
                // sentence while the batch still stays frozen (re-review RD-3).
                // A commit that gave way to live capture is the exception: the Collector answers an
                // already saved commit from its receipt and a running one with import.busy before it
                // can yield, so a yielded answer proves the earlier commit was never applied, and the
                // batch is released (audit 2026-12-02, I3-1).
                const QString refusalKey = reply ? reply->errorRef().toMap().value(QStringLiteral("key")).toString()
                                                 : QString();
                const bool yielded = refusalKey == QLatin1String("import.commit.yielded_to_recording")
                    || refusalKey == QLatin1String("history.batch.yielded_to_recording");
                const bool busyRetry = confirmingPreviousCommit && reply && !yielded
                    && reply->errorCode() == QLatin1String("ERR_DB_BUSY");
                const bool stillRunning = busyRetry && refusalKey == QLatin1String("import.busy");
                const bool unanswered = !reply || reply->transportFailed() || busyRetry
                    || (reply->neverSent() && confirmingPreviousCommit);
                m_pendingCommitPayload = unanswered ? request : QJsonObject();
                fail(LiveText([stillRunning, refusal = collector_text::replyErrorText(reply, message)] {
                    if (stillRunning)
                        return tr("上一次保存仍在进行，这批记录保持不变。请稍后再点「重试确认保存」查看结果。");
                    return refusal.isEmpty() ? tr("尚未确认导入结果。输入已保留，可安全重试同一批次。") : refusal.text();
                }));
                return;
            }
            m_pendingCommitPayload = {};
            m_commitResult = payload;
            removeImportedRows(payload);
            m_batchCommitted = m_rows.isEmpty() || !payload.contains(QStringLiteral("rows"));
            invalidatePreview(false);
            m_phase = QStringLiteral("complete");
            Q_EMIT changed();
            Q_EMIT imported(payload);
        });
}

void ImportRecordsController::removeImportedRows(const QVariantMap &receipt)
{
    QSet<int> imported;
    const QVariantList receiptRows = receipt.value(QStringLiteral("rows")).toList();
    for (const QVariant &value : receiptRows) {
        const QVariantMap outcome = value.toMap();
        const int number = outcome.value(QStringLiteral("row_number")).toInt();
        if (outcome.value(QStringLiteral("status")).toString() == QLatin1String("imported")
            && m_selected.contains(number))
            imported.insert(number);
    }
    // 汇总数量不能证明具体哪条已保存；缺少逐行回执时保留候选。
    if (imported.isEmpty())
        return;

    QVariantList rows;
    QJsonArray candidates;
    QVariantList evidence;
    QVariantMap summary;
    QSet<QString> retainedImages;
    int current = -1;
    for (int i = 0; i < m_rows.size(); ++i) {
        const QVariantMap row = m_rows[i].toMap();
        if (imported.contains(row.value(QStringLiteral("row_number")).toInt()))
            continue;
        if (i == m_current)
            current = static_cast<int>(rows.size());
        rows.append(row);
        candidates.append(m_candidates[i]);
        const QVariantMap source = i < m_evidence.size() ? m_evidence[i].toMap() : QVariantMap();
        evidence.append(source);
        retainedImages.insert(source.value(QStringLiteral("source_image")).toString());
        const QString status = row.value(QStringLiteral("status")).toString();
        summary[status] = summary.value(status).toInt() + 1;
        if (row.value(QStringLiteral("incomplete")).toBool())
            summary[QStringLiteral("incomplete")] = summary.value(QStringLiteral("incomplete")).toInt() + 1;
    }
    summary.insert(QStringLiteral("total"), rows.size());
    m_rows = rows;
    m_candidates = std::move(candidates);
    m_evidence = evidence;
    m_summary = summary;
    if (rows.isEmpty())
        m_current = -1;
    else
        m_current = current >= 0 ? current : qBound(0, m_current, static_cast<int>(rows.size()) - 1);
    // 后续校验只发送剩余候选，不能重新读取完整来源而恢复已导入项。
    m_filePath.clear();
    m_text.clear();
    m_sourceImages.removeIf([&retainedImages](const QString &path) { return !retainedImages.contains(path); });
    m_screenshotSnapshots.removeIf([&retainedImages](const auto &item) { return !retainedImages.contains(item.key()); });
    if (m_sourceKind == QLatin1String("SCREENSHOT"))
        m_sourceName = screenshotSourceName(m_sourceImages);
    if (rows.isEmpty()) {
        m_sourceKind.clear();
        m_sourceName.clear();
        m_columnMapping.clear();
        m_ownConfirmed = false;
        m_hasAcceptedPreview = false;
        m_deductChosen = false;
        m_deduct = false;
    }
}

void ImportRecordsController::cancel()
{
    if (committing() || pendingCommitConfirmation())
        return;
    ++m_generation;
    if (m_pendingScreenshots) {
        m_pendingScreenshots.reset();
        m_componentJob->cancel();
        Q_EMIT changed();
        return;
    }
    m_previewClient->cancel();
    if (m_screenshotStaging.active()) {
        // 先退出 OCR/preview 阶段，使进程的迟到终结信号不会触碰旧批次。
        discardAppend(LiveText([] { return tr("追加已取消，原批次已保留。"); }));
        if (m_ocr->busy())
            m_ocr->cancel();
        return;
    }
    if (m_ocr->busy())
        m_ocr->cancel();
    if (m_rows.isEmpty())
        m_screenshotSnapshots.clear();
    invalidatePreview(false);
    m_phase = m_rows.isEmpty() ? QStringLiteral("empty") : QStringLiteral("editing");
    Q_EMIT changed();
}

void ImportRecordsController::fail(const LiveText &message)
{
    m_error = message;
    if (!busy())
        m_phase = QStringLiteral("editing");
    Q_EMIT changed();
}

void ImportRecordsController::setOwnRecordsConfirmed(bool confirmed)
{
    if (committing() || pendingCommitConfirmation() || m_ownConfirmed == confirmed)
        return;
    m_ownConfirmed = confirmed;
    Q_EMIT changed();
}

void ImportRecordsController::setBaselineCount(int count)
{
    count = qMax(0, count);
    if (m_baselineCount == count)
        return;
    m_baselineCount = count;
    Q_EMIT changed();
}

void ImportRecordsController::setBaselineLoaded(bool loaded)
{
    if (m_baselineLoaded == loaded)
        return;
    m_baselineLoaded = loaded;
    Q_EMIT changed();
}

int ImportRecordsController::contributingSelectedCount() const
{
    // Mirrors docs/statistics-definitions.md §4 on the preview the Collector rendered: the
    // Collector decides at commit; this count only sizes the question and the preview.
    return static_cast<int>(std::ranges::count_if(m_rows, [](const QVariant &value) {
        return selectedRowContributesToGoal(value.toMap());
    }));
}

void ImportRecordsController::setAchievements(const QVariantList &values)
{
    if (m_achievements == values)
        return;
    m_achievements = values;
    Q_EMIT changed();
}

QVariantList ImportRecordsController::baselinePreviews() const
{
    QMap<QString, int> counts;
    for (const QVariant &value : m_rows) {
        const QVariantMap row = value.toMap();
        if (!selectedRowContributesToGoal(row))
            continue;
        const QVariantMap run = row.value(QStringLiteral("run")).toMap();
        const QString region = run.value(QStringLiteral("region"), QStringLiteral("UNKNOWN")).toString();
        ++counts[region.isEmpty() ? QStringLiteral("UNKNOWN") : region];
    }
    QVariantList previews;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        // Missing is unread, never an inferred zero. The scalar belongs only
        // to CN on legacy backends and is reliable only after this connection
        // has loaded it. Other regions require their own explicit snapshot.
        int baseline = 0;
        bool known = false;
        if (m_baselineLoaded) {
            if (m_achievements.isEmpty() && it.key() == QLatin1String("CN")) {
                baseline = m_baselineCount;
                known = true;
            }
            for (const QVariant &value : m_achievements) {
                const QVariantMap achievement = value.toMap();
                if (achievement.value(QStringLiteral("region")).toString() == it.key()) {
                    known = import_reply::boundedInteger(achievement.value(QStringLiteral("baseline_completed_count")),
                                           0, std::numeric_limits<int>::max(), baseline);
                    break;
                }
            }
        }
        const int deducted = qMin(baseline, it.value());
        const QString label = regionName(it.key());
        previews.append(QVariantMap{{QStringLiteral("region"), it.key()}, {QStringLiteral("label"), label},
            {QStringLiteral("baseline_known"), known},
            {QStringLiteral("baseline_count"), known ? QVariant(baseline) : QVariant()},
            {QStringLiteral("contributing_count"), it.value()},
            {QStringLiteral("deducted_count"), known ? QVariant(deducted) : QVariant()},
            {QStringLiteral("remaining_baseline"), known ? QVariant(baseline - deducted) : QVariant()}});
    }
    return previews;
}

bool ImportRecordsController::waitingForBaseline() const
{
    if (!previewValid())
        return false;
    const QVariantList previews = baselinePreviews();
    return std::ranges::any_of(previews, [](const QVariant &value) {
        return !value.toMap().value(QStringLiteral("baseline_known")).toBool();
    });
}

bool ImportRecordsController::baselineChoiceOffered() const
{
    if (!previewValid() || waitingForBaseline())
        return false;
    const QVariantList previews = baselinePreviews();
    return std::ranges::any_of(previews, [](const QVariant &value) {
        return value.toMap().value(QStringLiteral("deducted_count")).toInt() > 0;
    });
}

int ImportRecordsController::baselineDeductionPreview() const
{
    if (waitingForBaseline())
        return -1;
    int count = 0;
    const QVariantList previews = baselinePreviews();
    for (const QVariant &value : previews)
        count += value.toMap().value(QStringLiteral("deducted_count")).toInt();
    return count;
}

bool ImportRecordsController::deductFromBaseline() const
{
    if (m_deductChosen)
        return m_deduct;
    // A backup or this software's own JSON export holds runs recorded after installation, which
    // the baseline never included. Spreadsheets, pasted tables, screenshots and the JSON template
    // usually carry the history the game's achievement panel - and so the baseline - already
    // counted. An export is recognised by its rows: each carries the recorded run_id and source
    // (audit H2-8); one row without them makes the file a filled template.
    if (m_sourceKind == QLatin1String("BACKUP"))
        return false;
    if (m_sourceKind != QLatin1String("JSON") || m_candidates.isEmpty())
        return true;
    return std::ranges::any_of(m_candidates, [](const auto &value) {
        const QJsonObject candidate = value.toObject();
        return candidate.value(QStringLiteral("run_id")).toString().isEmpty()
            || candidate.value(QStringLiteral("source")).toString().isEmpty();
    });
}

void ImportRecordsController::setDeductFromBaseline(bool deduct)
{
    if (committing() || pendingCommitConfirmation() || (m_deductChosen && m_deduct == deduct))
        return;
    m_deductChosen = true;
    m_deduct = deduct;
    Q_EMIT changed();
}

void ImportRecordsController::setCurrentRow(int row)
{
    if (row < -1 || row >= m_rows.size() || row == m_current)
        return;
    m_current = row;
    Q_EMIT choicesChanged();
    Q_EMIT changed();
}

QVariantMap ImportRecordsController::currentCandidate() const
{
    if (m_current < 0 || m_current >= m_candidates.size())
        return {};
    const auto original = m_candidates[m_current].toObject();
    QVariantMap candidate = original.toVariantMap();
    const auto recorded = sourceRecordedAt(original);
    if (!recorded.isUndefined())
        candidate.insert(QStringLiteral("source_recorded_at"), recorded.toVariant());
    if (m_current < m_rows.size() && !candidate.contains(QStringLiteral("job_id"))) {
        const QVariantMap run = m_rows[m_current].toMap().value(QStringLiteral("run")).toMap();
        if (run.contains(QStringLiteral("job_id"))) {
            candidate.insert(QStringLiteral("job_id"), run.value(QStringLiteral("job_id")));
            candidate.insert(QStringLiteral("job_name"), run.value(QStringLiteral("job_name")));
        }
    }
    if (m_current < m_rows.size() && candidate.value(QStringLiteral("duty_category")).toString().isEmpty()) {
        const QVariantMap run = m_rows[m_current].toMap().value(QStringLiteral("run")).toMap();
        const QString category = run.value(QStringLiteral("duty_category")).toString();
        // 展示 Collector 已推导的类别；保持 wire candidate 省略字段语义，
        // 避免把展示投影误作来源明确提供的字段参与重复/冲突比较。
        if (!category.isEmpty())
            candidate.insert(QStringLiteral("duty_category"), category);
    }
    return candidate;
}

QVariantMap ImportRecordsController::currentEvidence() const
{
    QVariantMap evidence = m_current >= 0 && m_current < m_evidence.size() ? m_evidence[m_current].toMap() : QVariantMap();
    const auto snapshot = m_screenshotSnapshots.constFind(evidence.value(QStringLiteral("source_image")).toString());
    if (snapshot != m_screenshotSnapshots.cend())
        evidence.insert(QStringLiteral("source_url"), QUrl::fromLocalFile(snapshot->path()));
    return evidence;
}

QString ImportRecordsController::defaultTimeZone()
{
    return DisplayTimeZone::followsSystem()
        ? QStringLiteral("+08:00")
        : DisplayTimeZone::offsetText(DisplayTimeZone::current());
}

void ImportRecordsController::setTimeZone(const QString &zone)
{
    if (busy() || pendingCommitConfirmation() || m_timeZone == zone)
        return;
    // A zone change re-checks every row: never for a batch that could not be re-checked.
    if (!m_candidates.isEmpty() && !revalidationFits(-1, {}, static_cast<qint64>(zone.toUtf8().size()) - m_timeZone.toUtf8().size())) {
        fail(LiveText([] { return tr("这批记录太大，更改地区后无法重新校验，地区没有更改。"); }));
        return;
    }
    m_timeZone = zone;
    m_timeZoneChosen = true;
    static const QRegularExpression explicitOffset(QStringLiteral(R"((?:Z|[+-]\d{2}:\d{2})$)"));
    for (int i = 0; i < m_candidates.size(); ++i) {
        if (i < m_rows.size() && m_rows.at(i).toMap().value(QStringLiteral("source_error")).toBool())
            continue;
        QJsonObject candidate = m_candidates[i].toObject();
        QJsonObject metadata = candidate.value(QStringLiteral("import_metadata")).toObject();
        const QString recorded = sourceRecordedAt(candidate).toString().trimmed();
        // Only an explicit zone change invalidates local-time derivatives.
        // Native UTC-only provenance and offsets embedded in the raw value
        // retain their authority; date-only text stays raw and remains pending.
        if (recorded.isEmpty() || explicitOffset.match(recorded).hasMatch())
            continue;
        candidate.remove(QStringLiteral("source_recorded_at_utc"));
        if (candidate.value(QStringLiteral("import_metadata")).isObject()) {
            metadata.remove(QStringLiteral("source_recorded_at_utc"));
            candidate.insert(QStringLiteral("import_metadata"), metadata);
        }
        m_candidates[i] = candidate;
        patchRow(i, [&candidate](QVariantMap &display) {
            display.insert(QStringLiteral("candidate"), candidate.toVariantMap());
        });
    }
    invalidatePreview();
    Q_EMIT changed();
}

void ImportRecordsController::setColumnMapping(const QVariantMap &mapping)
{
    if (busy() || pendingCommitConfirmation() || m_columnMapping == mapping)
        return;
    m_columnMapping = mapping;
    if (!m_filePath.isEmpty() || !m_text.isEmpty()) {
        m_candidates = {};
        m_rows.clear();
        m_current = -1;
        // The source is read again from scratch: its rows are new ones, to be preselected and
        // given the default region like a first reading (audit 2026-11-10 I3-1).
        m_hasAcceptedPreview = false;
    }
    invalidatePreview();
    Q_EMIT changed();
}

QVariantList ImportRecordsController::jobChoices() const
{
    JobCatalog jobs;
    QVariantList choices{{QVariantMap{{QStringLiteral("job_id"), QVariant()}, {QStringLiteral("job_name"), tr("职业未知 / 待补充")}}}};
    choices.append(jobs.battleJobs());
    return choices;
}

QVariantList ImportRecordsController::dutyChoices() const
{
    return DutyCatalog::shared()->allDuties(currentCandidate().value(QStringLiteral("region"), QStringLiteral("UNKNOWN")).toString());
}

} // namespace mr
