#include "NoteImageStore.h"

#include <QCoreApplication>
#include <QBuffer>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QImageWriter>
#include <QGuiApplication>
#include <QMimeData>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrl>

#include <algorithm>

namespace mr {

namespace {

QString nativePath(const QString &path)
{
    return QDir::toNativeSeparators(path);
}

/// True when \a candidatePath is \a ancestorPath itself or lies below it. Both sides are
/// cleaned absolute paths; the comparison is case-insensitive because Windows is.
bool isInside(const QString &ancestorPath, const QString &candidatePath)
{
    const QString base = QDir::cleanPath(ancestorPath);
    const QString candidate = QDir::cleanPath(candidatePath);
    if (candidate.compare(base, Qt::CaseInsensitive) == 0)
        return true;
    return candidate.startsWith(base + QLatin1Char('/'), Qt::CaseInsensitive);
}

/// The drive ("C:/") or network share ("//server/share") \a path is on; empty when it names
/// neither.
QString volumeOf(const QString &path)
{
    const QString clean = QDir::cleanPath(path);
    if (clean.startsWith(QLatin1String("//"))) {
        const QStringList parts = clean.mid(2).split(QLatin1Char('/'), Qt::SkipEmptyParts);
        return parts.size() >= 2 ? QStringLiteral("//%1/%2").arg(parts.at(0), parts.at(1)) : QString();
    }
    if (clean.size() >= 2 && clean.at(1) == QLatin1Char(':'))
        return clean.left(2) + QLatin1Char('/');
    return {};
}

// A sync client can mark an owned copy read-only after it was saved.
bool removeOwnedFile(const QString &path)
{
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                | QFileDevice::ReadUser | QFileDevice::WriteUser);
    return QFile::remove(path);
}

const QStringList &clipboardImageFormats()
{
    static const QStringList formats{QStringLiteral("image/png"), QStringLiteral("image/jpeg"),
        QStringLiteral("image/gif"), QStringLiteral("image/bmp"), QStringLiteral("image/webp")};
    return formats;
}

/// True when the clipboard carries picture data itself (a screenshot, an image copied
/// from a browser or a chat window).
bool hasImageData(const QMimeData *mime)
{
    return mime->hasImage()
        || std::ranges::any_of(clipboardImageFormats(),
                               [mime](const QString &format) { return mime->hasFormat(format); });
}

/// The image files a clipboard names: what copying files in Explorer puts there. Without
/// this the note field pasted their addresses as text (tester report, 2026-11-19).
/// Only local files with a supported image suffix count; one other file among them
/// and the clipboard is not a set of pictures.
QStringList imageFilesOn(const QMimeData *mime)
{
    QStringList files;
    if (!mime->hasUrls())
        return files;
    const QStringList suffixes = NoteImageStore::supportedSuffixes();
    const QList<QUrl> urls = mime->urls();
    for (const QUrl &url : urls) {
        const QString path = url.isLocalFile() ? url.toLocalFile() : QString();
        if (path.isEmpty() || !suffixes.contains(QFileInfo(path).suffix().toLower()))
            return {};
        files.append(path);
    }
    return files;
}

} // namespace

// ---------------------------------------------------------------- 构造 --

NoteImageStore::NoteImageStore(QObject *parent)
    : NoteImageStore(resolveRoot(qEnvironmentVariable(kRootVariable),
                                 QCoreApplication::applicationDirPath()),
                     parent)
{
}

NoteImageStore::NoteImageStore(const QString &rootDirectory, QObject *parent)
    : QObject(parent)
    , m_root(QDir::cleanPath(QDir(rootDirectory).absolutePath()))
    , m_copy([](const QString &source, const QString &target) { return QFile::copy(source, target); })
{
    if (auto *clipboard = QGuiApplication::clipboard())
        connect(clipboard, &QClipboard::dataChanged, this, &NoteImageStore::clipboardChanged);
}

void NoteImageStore::setCopyFunctionForTesting(CopyFunction copy)
{
    m_copy = copy ? std::move(copy) : CopyFunction([](const QString &source, const QString &target) {
        return QFile::copy(source, target);
    });
}

QString NoteImageStore::resolveRoot(const QString &overrideDirectory,
                                    const QString &applicationDir)
{
    const QString chosen = overrideDirectory.trimmed();
    if (!chosen.isEmpty())
        return QDir::cleanPath(QDir(chosen).absolutePath());
    return QDir::cleanPath(QDir(applicationDir).absoluteFilePath(QLatin1String(kFolderName)));
}

bool NoteImageStore::isValidRunId(const QString &runId)
{
    static const QRegularExpression uuid(
        QStringLiteral("^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$"));
    return uuid.match(runId).hasMatch();
}

QStringList NoteImageStore::supportedSuffixes()
{
    return {QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
            QStringLiteral("gif"), QStringLiteral("bmp"), QStringLiteral("webp")};
}

QString NoteImageStore::nameFilter()
{
    QStringList globs;
    const QStringList suffixes = supportedSuffixes();
    for (const QString &suffix : suffixes)
        globs.append(QStringLiteral("*.") + suffix);
    return QCoreApplication::translate("mr::NoteImageStore", "图片文件 (%1)").arg(globs.join(QLatin1Char(' ')));
}

QString NoteImageStore::rootDirectoryNative() const
{
    return nativePath(m_root);
}

QString NoteImageStore::runDirectory(const QString &runId) const
{
    return runDirectoryUnder(m_root, runId);
}

QString NoteImageStore::runDirectoryUnder(const QString &root, const QString &runId)
{
    if (!isValidRunId(runId))
        return {};
    return root + QLatin1Char('/') + runId.toLower();
}

// ---------------------------------------------------------------- 读取 --

QVariantList NoteImageStore::imagesFor(const QString &runId) const
{
    QVariantList rows;
    const QString directory = runDirectory(runId);
    if (directory.isEmpty())
        return rows;

    QStringList globs;
    const QStringList suffixes = supportedSuffixes();
    for (const QString &suffix : suffixes)
        globs.append(QStringLiteral("*.") + suffix);

    const auto entries = QDir(directory).entryInfoList(globs, QDir::Files | QDir::Readable,
                                                       QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo &info : entries) {
        QVariantMap row;
        row.insert(QStringLiteral("path"), info.absoluteFilePath());
        row.insert(QStringLiteral("url"), urlFor(info.absoluteFilePath()));
        row.insert(QStringLiteral("name"), info.fileName());
        row.insert(QStringLiteral("byte_count"), info.size());
        rows.append(row);
    }
    return rows;
}

QString NoteImageStore::urlFor(const QString &path)
{
    if (path.isEmpty())
        return {};
    return QUrl::fromLocalFile(path).toString();
}

// ---------------------------------------------------------------- 检查 --

QString NoteImageStore::suffixForFormat(const QByteArray &format)
{
    QString lower = QString::fromLatin1(format).toLower();
    if (lower == QLatin1String("jpeg"))
        return QStringLiteral("jpg");
    return lower;
}

NoteImageStore::Inspection NoteImageStore::inspectFile(const QString &sourcePath)
{
    Inspection result;
    const QString trimmed = sourcePath.trimmed();
    if (trimmed.isEmpty()) {
        result.error = QCoreApplication::translate("mr::NoteImageStore", "没有选择图片。");
        return result;
    }

    const QFileInfo info(trimmed);
    if (!info.exists() || !info.isFile()) {
        result.error = QCoreApplication::translate("mr::NoteImageStore", "找不到这张图片：%1").arg(nativePath(trimmed));
        return result;
    }
    if (info.size() <= 0) {
        result.error = QCoreApplication::translate("mr::NoteImageStore", "这张图片是空文件：%1").arg(info.fileName());
        return result;
    }
    if (info.size() > kMaxImageBytes) {
        result.error = QCoreApplication::translate("mr::NoteImageStore", "图片超过 %1 MB，请先压缩：%2")
                           .arg(kMaxImageBytes / (1024LL * 1024))
                           .arg(info.fileName());
        return result;
    }

    QImageReader reader(info.absoluteFilePath());
    const QString suffix = reader.canRead() ? suffixForFormat(reader.format()) : QString();
    if (suffix.isEmpty() || !supportedSuffixes().contains(suffix)) {
        result.error = QCoreApplication::translate("mr::NoteImageStore", "不是支持的图片格式（支持 PNG、JPG、GIF、BMP、WebP）：%1")
                           .arg(info.fileName());
        return result;
    }

    // Check the canvas before decoding so a small compressed file cannot ask
    // the decoder to allocate an unbounded image.
    const QSize declared = reader.size();
    if (!declared.isValid()) {
        result.error = QCoreApplication::translate("mr::NoteImageStore", "图片已损坏或无法读取：%1").arg(info.fileName());
        return result;
    }
    if (static_cast<qint64>(declared.width()) * static_cast<qint64>(declared.height()) > kMaxImagePixels) {
        result.error = QCoreApplication::translate("mr::NoteImageStore", "图片分辨率过大（%1×%2，超过 %3 万像素），请先缩小：%4")
                           .arg(declared.width())
                           .arg(declared.height())
                           .arg(kMaxImagePixels / 10000)
                           .arg(info.fileName());
        return result;
    }

    // canRead() only recognizes a header. A truncated file can pass it while
    // both the thumbnail and viewer fail; reject it before applying any edits.
    if (reader.read().isNull()) {
        result.error = QCoreApplication::translate("mr::NoteImageStore", "图片已损坏或无法读取：%1").arg(info.fileName());
        return result;
    }

    result.ok = true;
    result.absolutePath = info.absoluteFilePath();
    result.suffix = suffix;
    result.byteCount = info.size();
    return result;
}

QVariantMap NoteImageStore::inspect(const QString &sourcePath) const
{
    const Inspection inspection = inspectFile(sourcePath);
    QVariantMap row;
    row.insert(QStringLiteral("ok"), inspection.ok);
    row.insert(QStringLiteral("error"), inspection.error);
    if (!inspection.ok)
        return row;
    row.insert(QStringLiteral("path"), inspection.absolutePath);
    row.insert(QStringLiteral("url"), urlFor(inspection.absolutePath));
    row.insert(QStringLiteral("name"), QFileInfo(inspection.absolutePath).fileName());
    row.insert(QStringLiteral("byte_count"), inspection.byteCount);
    row.insert(QStringLiteral("format"), inspection.suffix);
    return row;
}

QString NoteImageStore::pickImage()
{
    const QString pictures =
        QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    return QFileDialog::getOpenFileName(nullptr, QCoreApplication::translate("mr::NoteImageStore", "选择图片"), pictures, nameFilter());
}

// ---------------------------------------------------------------- 写入 --

void NoteImageStore::pruneEmptyFolder(const QString &directory)
{
    QDir folder(directory);
    if (!folder.exists())
        return;
    if (folder.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)
            .isEmpty()) {
        folder.removeRecursively();
    }
}

bool NoteImageStore::runFolderIsGenuine(const QString &root, const QString &directory)
{
    const QFileInfo folder(directory);
    if (!folder.exists())
        return true;
    if (folder.isJunction() || folder.isSymbolicLink())
        return false;
    // Both sides through the same resolution, so a root that itself sits on a
    // junction (an install directory the player relocated) still agrees with
    // its own children; only a reparse point *between* root and run folder
    // makes the two differ.
    const QString resolvedRoot = QFileInfo(root).canonicalFilePath();
    const QString resolved = folder.canonicalFilePath();
    if (resolvedRoot.isEmpty() || resolved.isEmpty())
        return false;
    const QString expected = resolvedRoot + QLatin1Char('/') + QFileInfo(directory).fileName();
    return QDir::cleanPath(resolved).compare(QDir::cleanPath(expected), Qt::CaseInsensitive) == 0;
}

QVariantMap NoteImageStore::cleanupRun(const QString &runId)
{
    bool removedFolder = false;
    const QVariantMap result = cleanupRunUnder(m_root, runId, &removedFolder);
    if (removedFolder)
        Q_EMIT imagesChanged(runId);
    return result;
}

QVariantMap NoteImageStore::cleanupRunUnder(const QString &rootDirectory, const QString &runId, bool *removedFolder)
{
    const auto refused = [](const QString &error) {
        return QVariantMap{{QStringLiteral("ok"), false}, {QStringLiteral("error"), error}};
    };
    const auto succeeded = [] {
        return QVariantMap{{QStringLiteral("ok"), true}, {QStringLiteral("error"), QString()}};
    };
    if (removedFolder)
        *removedFolder = false;
    const QString directory = runDirectoryUnder(rootDirectory, runId);
    if (directory.isEmpty() || QDir::cleanPath(directory) == QDir::cleanPath(rootDirectory)
        || !isInside(rootDirectory, directory))
        return refused(tr("无法确认图片属于哪条记录，尚未清理。"));
    const QFileInfo root(rootDirectory);
    const QFileInfo target(directory);
    if (root.isJunction() || root.isSymbolicLink() || target.isJunction() || target.isSymbolicLink())
        return refused(tr("图片文件夹指向了其他位置，为避免误删，尚未清理。"));
    if (!root.exists()) {
        // A folder never made holds nothing. One on a drive or share that is not there now (a
        // NAS asleep, a removable disk) may hold the run's images: the task stays until it can
        // be reached, rather than being reported done (review 2026-12-16, 4.2).
        const QString volume = volumeOf(rootDirectory);
        if (!volume.isEmpty() && !QFileInfo::exists(volume))
            return refused(tr("图片保存位置暂时无法访问，清理任务已保留，之后会重试。"));
        return succeeded();
    }
    if (!root.isDir())
        return refused(tr("图片保存位置不是文件夹，尚未清理。"));
    if (!target.exists())
        return succeeded();
    if (!target.isDir() || !runFolderIsGenuine(rootDirectory, directory))
        return refused(tr("这条记录的图片文件夹位置异常，为避免误删，尚未清理。"));
    QDir folder(directory);
    const QFileInfoList entries = folder.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    const QString resolved = target.canonicalFilePath();
    // 现有图片存储只建立文件，不创建子目录。意外目录或链接留给用户处理，
    // 禁止 removeRecursively，避免递归进入共享路径或重解析点。
    for (const QFileInfo &entry : entries) {
        if (entry.isDir() || entry.isJunction() || entry.isSymbolicLink() || !entry.isFile()
            || QFileInfo(entry.canonicalFilePath()).absolutePath().compare(resolved, Qt::CaseInsensitive) != 0)
            return refused(tr("图片文件夹中发现链接、子文件夹或其他异常文件，尚未清理，清理任务已保留。"));
    }
    for (const QFileInfo &entry : entries) {
        const QFileInfo fresh(entry.absoluteFilePath());
        if (!runFolderIsGenuine(rootDirectory, directory) || fresh.isJunction() || fresh.isSymbolicLink()
            || QFileInfo(fresh.canonicalFilePath()).absolutePath().compare(resolved, Qt::CaseInsensitive) != 0
            || !removeOwnedFile(fresh.absoluteFilePath()))
            return refused(tr("部分图片未能删除，清理任务已保留，之后会重试。"));
    }
    if (!runFolderIsGenuine(rootDirectory, directory) || !QDir(rootDirectory).rmdir(QFileInfo(directory).fileName()))
        return refused(tr("图片文件夹未能删除，清理任务已保留，之后会重试。"));
    if (removedFolder)
        *removedFolder = true;
    return succeeded();
}

QVariantMap NoteImageStore::commit(const QString &runId, const QStringList &adds,
                                   const QStringList &removes)
{
    QVariantMap result;
    QStringList added;
    QStringList removed;
    auto fail = [&](const QString &error) {
        result.insert(QStringLiteral("ok"), false);
        result.insert(QStringLiteral("error"), error);
        result.insert(QStringLiteral("added"), added);
        result.insert(QStringLiteral("removed"), removed);
        return result;
    };

    const QString directory = runDirectory(runId);
    if (directory.isEmpty())
        return fail(QCoreApplication::translate("mr::NoteImageStore", "这条记录还没有可用的编号，无法保存图片。"));

    // Every source is checked before anything is copied, so a bad file in the
    // middle of the batch does not leave half of it in the folder.
    QList<Inspection> inspections;
    for (const QString &source : adds) {
        const Inspection inspection = inspectFile(source);
        if (!inspection.ok)
            return fail(inspection.error);
        inspections.append(inspection);
    }

    // Cap on the folder after this commit; a removal that is queued frees a slot.
    if (!inspections.isEmpty()) {
        int remaining = 0;
        const QVariantList existing = imagesFor(runId);
        for (const QVariant &row : existing) {
            const QString path = row.toMap().value(QStringLiteral("path")).toString();
            if (!removes.contains(path, Qt::CaseInsensitive))
                ++remaining;
        }
        if (remaining + inspections.size() > kMaxImagesPerRun) {
            return fail(QCoreApplication::translate("mr::NoteImageStore", "一条记录最多保存 %1 张图片。").arg(kMaxImagesPerRun));
        }

        if (!QDir().mkpath(directory)) {
            return fail(QCoreApplication::translate("mr::NoteImageStore", "无法创建图片文件夹：%1（请检查是否有写入权限）")
                            .arg(nativePath(directory)));
        }
    }

    // A run folder that resolves somewhere else is not this run's folder. Checked
    // once for the whole call: the copies below would land there, and the
    // removals would delete from there.
    if (!runFolderIsGenuine(m_root, directory)) {
        return fail(QCoreApplication::translate("mr::NoteImageStore", "图片文件夹被重定向到了别处，已拒绝写入或删除：%1")
                        .arg(nativePath(directory)));
    }

    // Copies. One timestamp per commit, a running number per file, and a bump
    // past anything that already exists so two commits within a millisecond
    // cannot collide.
    const QString stamp =
        QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
    int sequence = 0;
    QStringList copied;
    for (int i = 0; i < inspections.size(); ++i) {
        const Inspection &inspection = inspections.at(i);
        QString target;
        do {
            ++sequence;
            // One arg() call: a chained one would also replace a "%3" in the folder's own path.
            target = QStringLiteral("%1/%2-%3.%4")
                         .arg(directory, stamp,
                              QString::number(sequence).rightJustified(2, QLatin1Char('0')),
                              inspection.suffix);
        } while (QFileInfo::exists(target));

        if (!m_copy(inspection.absolutePath, target)) {
            // Keep the source of any surviving copy in the result so the editor
            // will not stage a second copy of it on retry.
            for (qsizetype j = copied.size(); j > 0; --j) {
                const QString &partial = copied.at(j - 1);
                if (removeOwnedFile(partial) || !QFileInfo::exists(partial))
                    added.removeAt(j - 1);
            }
            pruneEmptyFolder(directory);
            if (!added.isEmpty())
                Q_EMIT imagesChanged(runId);
            return fail(QCoreApplication::translate("mr::NoteImageStore", "无法把图片复制到保存位置：%1（请检查是否有写入权限）")
                            .arg(nativePath(directory)));
        }
        // QFile::copy keeps a read-only source's attribute; the copy is ours and
        // must stay removable.
        QFile::setPermissions(target, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                          | QFileDevice::ReadUser | QFileDevice::WriteUser);
        copied.append(target);
        added.append(adds.at(i));
    }

    // Removals. Only paths inside this run's folder are touched; anything else
    // is a programming error on the caller's side and is refused, not deleted.
    QStringList failures;
    for (const QString &path : removes) {
        const QString absolute = QFileInfo(path).absoluteFilePath();
        if (!isInside(directory, absolute) || isInside(absolute, directory)) {
            failures.append(QCoreApplication::translate("mr::NoteImageStore", "不在这条记录的图片文件夹内：%1").arg(nativePath(path)));
            continue;
        }
        if (!QFileInfo::exists(absolute)) {
            removed.append(path);
            continue;
        }
        // The path is inside on paper; a symbolic link inside the folder would
        // resolve elsewhere. Deleting a link only removes the link, but nothing
        // that is not a plain file of this run is touched at all.
        const QString resolved = QFileInfo(absolute).canonicalFilePath();
        const QString resolvedDirectory = QFileInfo(directory).canonicalFilePath();
        if (resolved.isEmpty() || resolvedDirectory.isEmpty()
            || !isInside(resolvedDirectory, resolved) || isInside(resolved, resolvedDirectory)) {
            failures.append(QCoreApplication::translate("mr::NoteImageStore", "无法确认图片在这条记录的文件夹内，尚未删除：%1").arg(nativePath(path)));
            continue;
        }
        if (removeOwnedFile(absolute)) {
            removed.append(path);
            continue;
        }
        failures.append(QCoreApplication::translate("mr::NoteImageStore", "无法删除图片：%1").arg(nativePath(absolute)));
    }
    pruneEmptyFolder(directory);

    if (!added.isEmpty() || !removed.isEmpty())
        Q_EMIT imagesChanged(runId);

    if (!failures.isEmpty())
        return fail(failures.join(QLatin1Char('\n')));

    result.insert(QStringLiteral("ok"), true);
    result.insert(QStringLiteral("error"), QString());
    result.insert(QStringLiteral("added"), added);
    result.insert(QStringLiteral("removed"), removed);
    return result;
}

QVariantMap NoteImageStore::addFile(const QString &runId, const QString &sourcePath)
{
    return commit(runId, {sourcePath}, {});
}

QVariantMap NoteImageStore::addPicked(const QString &runId)
{
    const QString picked = pickImage();
    if (picked.isEmpty()) {
        return {{QStringLiteral("ok"), true},
                {QStringLiteral("error"), QString()},
                {QStringLiteral("added"), QStringList()},
                {QStringLiteral("removed"), QStringList()}};
    }
    return addFile(runId, picked);
}

bool NoteImageStore::clipboardHasImage() const
{
    const auto *clipboard = QGuiApplication::clipboard();
    const auto *mime = clipboard ? clipboard->mimeData() : nullptr;
    return mime && (hasImageData(mime) || !imageFilesOn(mime).isEmpty());
}

QVariantMap NoteImageStore::addClipboard(const QString &runId)
{
    const auto fail = [](const QString &error) -> QVariantMap {
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), error},
                {QStringLiteral("added"), QStringList()}, {QStringLiteral("removed"), QStringList()}};
    };
    if (!isValidRunId(runId))
        return fail(QCoreApplication::translate("mr::NoteImageStore", "这条记录还没有可用的编号，无法保存图片。"));
    if (imagesFor(runId).size() >= kMaxImagesPerRun)
        return fail(QCoreApplication::translate("mr::NoteImageStore", "一条记录最多保存 %1 张图片。").arg(kMaxImagesPerRun));
    const auto *clipboard = QGuiApplication::clipboard();
    const auto *mime = clipboard ? clipboard->mimeData() : nullptr;
    if (!mime || !clipboardHasImage())
        return fail(QCoreApplication::translate("mr::NoteImageStore", "剪贴板里没有图片，请先复制截图或图片。"));
    // Copied image files go the way of chosen ones: all of them, or none.
    if (!hasImageData(mime)) {
        const QStringList files = imageFilesOn(mime);
        if (imagesFor(runId).size() + files.size() > kMaxImagesPerRun)
            return fail(QCoreApplication::translate("mr::NoteImageStore", "一条记录最多保存 %1 张图片。").arg(kMaxImagesPerRun));
        return commit(runId, files, {});
    }

    QImage image;
    // Prefer an encoded image when available: its byte count and header canvas
    // can be checked before asking Qt to allocate decoded pixels.
    for (const QString &format : clipboardImageFormats()) {
        if (!mime->hasFormat(format))
            continue;
        QByteArray bytes = mime->data(format);
        if (bytes.size() > kMaxImageBytes)
            return fail(QCoreApplication::translate("mr::NoteImageStore", "剪贴板图片超过 %1 MB，请先压缩。").arg(kMaxImageBytes / (1024LL * 1024)));
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        const QSize canvas = reader.size();
        if (!reader.canRead() || !supportedSuffixes().contains(suffixForFormat(reader.format()))
                || !canvas.isValid())
            return fail(QCoreApplication::translate("mr::NoteImageStore", "剪贴板图片已损坏或无法读取，请重新复制。"));
        if (static_cast<qint64>(canvas.width()) * canvas.height() > kMaxImagePixels)
            return fail(QCoreApplication::translate("mr::NoteImageStore", "剪贴板图片分辨率过大，超过 %1 万像素，请先缩小。").arg(kMaxImagePixels / 10000));
        image = reader.read();
        if (image.isNull())
            return fail(QCoreApplication::translate("mr::NoteImageStore", "剪贴板图片已损坏或无法读取，请重新复制。"));
        break;
    }
    // Native Windows screenshot data may already be a decoded QImage. Its
    // actual canvas is still checked before encoding or storing any file.
    if (image.isNull() && mime->hasImage())
        image = clipboard->image();
    if (image.isNull())
        return fail(QCoreApplication::translate("mr::NoteImageStore", "剪贴板图片已损坏或无法读取，请重新复制。"));
    if (static_cast<qint64>(image.width()) * image.height() > kMaxImagePixels)
        return fail(QCoreApplication::translate("mr::NoteImageStore", "剪贴板图片分辨率过大，超过 %1 万像素，请先缩小。").arg(kMaxImagePixels / 10000));

    QTemporaryDir temporary(QDir::tempPath() + QStringLiteral("/MentorRecorder-clipboard-XXXXXX"));
    if (!temporary.isValid())
        return fail(QCoreApplication::translate("mr::NoteImageStore", "无法创建剪贴板图片临时文件，请检查临时目录是否可写。"));
    const QString source = temporary.filePath(QStringLiteral("clipboard.png"));
    QImageWriter writer(source, "png");
    if (!writer.write(image))
        return fail(QCoreApplication::translate("mr::NoteImageStore", "无法读取或转换剪贴板图片，请重新复制。"));
    // addFile rechecks the encoded PNG's byte limit, decode and genuine run
    // folder, then performs the same batch copy as a chosen file.
    return addFile(runId, source);
}

QVariantMap NoteImageStore::removeOne(const QString &runId, const QString &path)
{
    return commit(runId, {}, {path});
}

} // namespace mr
