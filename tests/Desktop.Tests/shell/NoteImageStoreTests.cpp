// ---------------------------------------------------------------------------
// tst_noteimagestore - 备注图片.
//
// The store itself (where the root lands, what a run id may look like, what a
// file must be to get in, the copy / list / remove round trip, and that a
// removal can never reach outside the run's folder). The wizard on top of it
// is NoteImageWizardTests.cpp.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "FileTestSupport.h"
#include "NoteImageStoreFixture.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "NoteImageStore.h"

#include <QColor>
#include <QBuffer>
#include <QClipboard>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QMimeData>
#include <QQuickItem>
#include <QQuickStyle>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QVariantList>
#include <QVariantMap>
#include <utility>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {

/// A BMP header that announces 10000 x 10000 pixels with no pixel data behind it: a few
/// dozen bytes on disk, hundreds of megabytes decoded.
QByteArray bmpBombHeader()
{
    QByteArray bytes;
    QDataStream out(&bytes, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("BM", 2);
    out << static_cast<quint32>(54) << static_cast<quint32>(0) << static_cast<quint32>(54);     // file size, reserved, pixel offset
    out << static_cast<quint32>(40) << static_cast<qint32>(10000) << static_cast<qint32>(10000); // info size, width, height
    out << static_cast<quint16>(1) << static_cast<quint16>(24) << static_cast<quint32>(0) << static_cast<quint32>(0);
    out << static_cast<qint32>(2835) << static_cast<qint32>(2835) << static_cast<quint32>(0) << static_cast<quint32>(0);
    return bytes;
}

QStringList names(const QVariantList &rows)
{
    QStringList out;
    for (const QVariant &row : rows)
        out.append(row.toMap().value(QStringLiteral("name")).toString());
    return out;
}

} // namespace

namespace {
class NoteImageStoreTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
    }

    // ------------------------------------------------------------ 位置 --

    void rootIsBesideTheExecutableUnlessOverridden()
    {
        const QString appDir = QStringLiteral("D:/MentorRecorder");
        QCOMPARE(mr::NoteImageStore::resolveRoot(QString(), appDir),
                 QStringLiteral("D:/MentorRecorder/note-images"));
        QCOMPARE(mr::NoteImageStore::resolveRoot(QStringLiteral("   "), appDir),
                 QStringLiteral("D:/MentorRecorder/note-images"));
        // An override wins, cleaned and absolute, whatever slashes it came with.
        QCOMPARE(mr::NoteImageStore::resolveRoot(QStringLiteral(" E:\\pics\\..\\notes\\ "), appDir),
                 QStringLiteral("E:/notes"));
        // The production constructor honours the same rule through the environment.
        qputenv(mr::NoteImageStore::kRootVariable, QByteArrayLiteral("E:/elsewhere"));
        mr::NoteImageStore moved;
        QCOMPARE(moved.rootDirectory(), QStringLiteral("E:/elsewhere"));
        QCOMPARE(moved.rootDirectoryNative(), QStringLiteral("E:\\elsewhere"));
        qunsetenv(mr::NoteImageStore::kRootVariable);
        mr::NoteImageStore beside;
        QVERIFY(beside.rootDirectory().endsWith(QStringLiteral("/note-images")));
    }

    void runIdNamesAFolderSoOnlyAUuidIsAccepted()
    {
        StoreFixture fixture;
        QVERIFY(mr::NoteImageStore::isValidRunId(kRunId()));
        QVERIFY(mr::NoteImageStore::isValidRunId(kRunId().toUpper()));
        for (const QString &bad : {QString(), QStringLiteral("run-a"), QStringLiteral("../x"),
                                   QStringLiteral("0d3f6c2a-9b1e-4c7d-8a5f-1234567890ab/.."),
                                   QStringLiteral("0d3f6c2a9b1e4c7d8a5f1234567890ab")}) {
            QVERIFY2(!mr::NoteImageStore::isValidRunId(bad), qPrintable(bad));
            QVERIFY(fixture.store.runDirectory(bad).isEmpty());
            QVERIFY(fixture.store.imagesFor(bad).isEmpty());
            const QVariantMap result =
                fixture.store.commit(bad, {fixture.picture(QStringLiteral("a.png"))}, {});
            QVERIFY(!result.value(QStringLiteral("ok")).toBool());
            QVERIFY(!result.value(QStringLiteral("error")).toString().isEmpty());
        }
        // Nothing was created for any of them.
        QVERIFY(QDir(fixture.root.path())
                    .entryList(QDir::AllEntries | QDir::NoDotAndDotDot)
                    .isEmpty());
        // The folder name is the canonical lower-case form.
        QCOMPARE(fixture.store.runDirectory(kRunId().toUpper()),
                 QDir::cleanPath(fixture.root.path()) + QLatin1Char('/') + kRunId());
    }

    // ------------------------------------------------------------ 内容 --

    void onlyDecodableImagesOfASupportedFormatGetIn()
    {
        StoreFixture fixture;

        // The suffix says PNG; the bytes do not.
        const QString fake = QDir(fixture.pictures.path()).absoluteFilePath(QStringLiteral("fake.png"));
        QVERIFY(mrtest::writeFile(fake, "this is not an image"));
        QVariantMap look = fixture.store.inspect(fake);
        QVERIFY(!look.value(QStringLiteral("ok")).toBool());
        QVERIFY(look.value(QStringLiteral("error")).toString().contains(QString::fromUtf8("图片格式")));

        // Missing, empty, oversized.
        look = fixture.store.inspect(QStringLiteral("Z:/nowhere/none.png"));
        QVERIFY(!look.value(QStringLiteral("ok")).toBool());
        QVERIFY(look.value(QStringLiteral("error")).toString().contains(QString::fromUtf8("找不到")));

        const QString empty = QDir(fixture.pictures.path()).absoluteFilePath(QStringLiteral("empty.png"));
        QVERIFY(mrtest::writeFile(empty, {}));
        look = fixture.store.inspect(empty);
        QVERIFY(!look.value(QStringLiteral("ok")).toBool());
        QVERIFY(look.value(QStringLiteral("error")).toString().contains(QString::fromUtf8("空文件")));

        const QString huge = QDir(fixture.pictures.path()).absoluteFilePath(QStringLiteral("huge.png"));
        {
            QFile file(huge);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.resize(mr::NoteImageStore::kMaxImageBytes + 1));
        }
        look = fixture.store.inspect(huge);
        QVERIFY(!look.value(QStringLiteral("ok")).toBool());
        QVERIFY(look.value(QStringLiteral("error")).toString().contains(QString::fromUtf8("超过")));

        // A real one, whatever the suffix claims, is described by its bytes.
        const QString real = fixture.picture(QStringLiteral("shot.jpeg"));
        QVERIFY(!real.isEmpty());
        look = fixture.store.inspect(real);
        QVERIFY2(look.value(QStringLiteral("ok")).toBool(),
                 qPrintable(look.value(QStringLiteral("error")).toString()));
        QCOMPARE(look.value(QStringLiteral("format")).toString(), QStringLiteral("jpg"));
        QCOMPARE(look.value(QStringLiteral("name")).toString(), QStringLiteral("shot.jpeg"));
        QVERIFY(look.value(QStringLiteral("url")).toString().startsWith(QStringLiteral("file:")));
        QVERIFY(look.value(QStringLiteral("byte_count")).toLongLong() > 0);

        // commit checks every file before copying any: one bad file, no folder.
        const QVariantMap result = fixture.store.commit(kRunId(), {real, fake}, {});
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QVERIFY(!QDir(fixture.runDir()).exists());
        QVERIFY(fixture.store.imagesFor(kRunId()).isEmpty());
    }

    void truncatedImageDoesNotCommitAnyChanges()
    {
        StoreFixture fixture;
        const QString existing = fixture.picture(QStringLiteral("existing.png"));
        QVERIFY(fixture.store.addFile(kRunId(), existing).value(QStringLiteral("ok")).toBool());
        const QString stored = fixture.store.imagesFor(kRunId()).constFirst().toMap()
                                   .value(QStringLiteral("path")).toString();
        const QString damaged = fixture.picture(QStringLiteral("truncated.png"));
        QFile file(damaged);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.resize(45)); // Valid PNG signature and IHDR, incomplete pixel data.
        file.close();
        QVERIFY(QImage(damaged).isNull());
        QVERIFY(!fixture.store.inspect(damaged).value(QStringLiteral("ok")).toBool());
        const QVariantMap result = fixture.store.commit(kRunId(), {existing, damaged}, {stored});
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QVERIFY(QFileInfo::exists(stored));
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), 1);
        QVERIFY(result.value(QStringLiteral("added")).toStringList().isEmpty());
    }

    // ------------------------------------------------------------ 往返 --

    void commitCopiesListsAndRemovesInsideTheRunFolder()
    {
        StoreFixture fixture;
        QSignalSpy changed(&fixture.store, &mr::NoteImageStore::imagesChanged);
        const QString first = fixture.picture(QStringLiteral("one.png"), Qt::red);
        const QString second = fixture.picture(QStringLiteral("two.jpeg"), Qt::blue);
        QVERIFY(!first.isEmpty() && !second.isEmpty());

        QVariantMap result = fixture.store.commit(kRunId(), {first, second}, {});
        QVERIFY2(result.value(QStringLiteral("ok")).toBool(),
                 qPrintable(result.value(QStringLiteral("error")).toString()));
        QCOMPARE(result.value(QStringLiteral("added")).toStringList(), QStringList({first, second}));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.first().first().toString(), kRunId());

        // Copied, not moved; stored by the real format; in order; readable back.
        QVERIFY(QFileInfo::exists(first));
        QVariantList rows = fixture.store.imagesFor(kRunId());
        QCOMPARE(rows.size(), 2);
        const QStringList stored = names(rows);
        QVERIFY2(stored.at(0).endsWith(QStringLiteral("-01.png")), qPrintable(stored.at(0)));
        QVERIFY2(stored.at(1).endsWith(QStringLiteral("-02.jpg")), qPrintable(stored.at(1)));
        for (const QVariant &row : std::as_const(rows)) {
            const QVariantMap map = row.toMap();
            const QString path = map.value(QStringLiteral("path")).toString();
            QVERIFY2(path.startsWith(fixture.runDir() + QLatin1Char('/')), qPrintable(path));
            QVERIFY(!QImage(path).isNull());
            QCOMPARE(map.value(QStringLiteral("url")).toString(), QUrl::fromLocalFile(path).toString());
            QVERIFY(map.value(QStringLiteral("byte_count")).toLongLong() > 0);
        }
        QCOMPARE(QImage(rows.first().toMap().value(QStringLiteral("path")).toString()).pixelColor(0, 0),
                 QColor(Qt::red));

        // A second commit a moment later sorts after the first.
        QTest::qWait(5);
        const QString third = fixture.picture(QStringLiteral("three.bmp"), Qt::green);
        result = fixture.store.commit(kRunId(), {third}, {});
        QVERIFY(result.value(QStringLiteral("ok")).toBool());
        rows = fixture.store.imagesFor(kRunId());
        QCOMPARE(rows.size(), 3);
        QVERIFY(names(rows).at(2).endsWith(QStringLiteral(".bmp")));

        // Removal: a path outside the run folder is refused and left alone; the
        // others go; an already-missing one counts as removed.
        const QString outside = fixture.picture(QStringLiteral("outside.png"));
        const QString keep = rows.at(2).toMap().value(QStringLiteral("path")).toString();
        const QString goneOne = rows.at(0).toMap().value(QStringLiteral("path")).toString();
        const QString goneTwo = rows.at(1).toMap().value(QStringLiteral("path")).toString();
        result = fixture.store.commit(
            kRunId(), {},
            {outside, goneOne, fixture.runDir() + QStringLiteral("/../escape.png"), fixture.runDir()});
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QCOMPARE(result.value(QStringLiteral("removed")).toStringList(), QStringList({goneOne}));
        QVERIFY(QFileInfo::exists(outside));
        QVERIFY(!QFileInfo::exists(goneOne));
        QVERIFY(QFileInfo::exists(keep));
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), 2);

        result = fixture.store.commit(kRunId(), {}, {goneTwo, goneOne, keep});
        QVERIFY2(result.value(QStringLiteral("ok")).toBool(),
                 qPrintable(result.value(QStringLiteral("error")).toString()));
        QCOMPARE(result.value(QStringLiteral("removed")).toStringList().size(), 3);
        QVERIFY(fixture.store.imagesFor(kRunId()).isEmpty());
        // The empty run folder is gone with its last image.
        QVERIFY(!QDir(fixture.runDir()).exists());
        QCOMPARE(changed.count(), 4);

        // Nothing to do is not a change.
        result = fixture.store.commit(kRunId(), {}, {});
        QVERIFY(result.value(QStringLiteral("ok")).toBool());
        QCOMPARE(changed.count(), 4);

        // A folder whose path holds "%3" keeps it in the copy's path (one QString::arg call).
        mr::NoteImageStore percentStore{QDir(fixture.root.path()).filePath(QStringLiteral("a%3b"))};
        result = percentStore.commit(kRunId(), {third}, {});
        QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(result.value(QStringLiteral("error")).toString()));
        QVERIFY(names(percentStore.imagesFor(kRunId())).value(0).endsWith(QStringLiteral("-01.bmp")));
    }

    void clipboardImagesUseTheExistingCopyAndDecodeBoundary_data()
    {
        QTest::addColumn<bool>("encoded");
        QTest::newRow("native-screenshot") << false;
        QTest::newRow("encoded-png") << true;
    }

    void clipboardImagesUseTheExistingCopyAndDecodeBoundary()
    {
        QFETCH(bool, encoded);
        StoreFixture fixture;
        QSignalSpy changed(&fixture.store, &mr::NoteImageStore::imagesChanged);
        QSignalSpy clipboardChanged(&fixture.store, &mr::NoteImageStore::clipboardChanged);
        QImage image(32, 24, QImage::Format_ARGB32);
        image.fill(QColor(12, 34, 56, 160));
        if (encoded) {
            QByteArray bytes;
            QBuffer buffer(&bytes);
            QVERIFY(buffer.open(QIODevice::WriteOnly));
            QVERIFY(image.save(&buffer, "PNG"));
            auto *mime = new QMimeData;
            mime->setData(QStringLiteral("image/png"), bytes);
            QGuiApplication::clipboard()->setMimeData(mime);
        } else {
            QGuiApplication::clipboard()->setImage(image);
        }
        QVERIFY(fixture.store.clipboardHasImage());
        QVERIFY(clipboardChanged.count() > 0);
        const QVariantMap result = fixture.store.addClipboard(kRunId());
        QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(result.value(QStringLiteral("error")).toString()));
        QCOMPARE(changed.count(), 1);
        const auto rows = fixture.store.imagesFor(kRunId());
        QCOMPARE(rows.size(), 1);
        const QImage stored(rows.first().toMap().value(QStringLiteral("path")).toString());
        QCOMPARE(stored.size(), image.size());
        QCOMPARE(stored.pixelColor(0, 0), image.pixelColor(0, 0));
        // The run owns only the committed copy; the bounded conversion file is gone.
        const QStringList added = result.value(QStringLiteral("added")).toStringList();
        for (const QString &source : added)
            QVERIFY(!QFileInfo::exists(source));
    }

    void imageFilesCopiedInExplorerAreAddedAsPicturesAndTheirSourcesStay()
    {
        // Tester report, 2026-11-19: a copied screenshot file was not a picture to
        // the note field, which pasted its file:/// address as text instead.
        StoreFixture fixture;
        QTemporaryDir sources;
        QVERIFY(sources.isValid());
        QImage image(20, 10, QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        const QString first = sources.filePath(QStringLiteral("ffxiv_1.png"));
        const QString second = sources.filePath(QStringLiteral("ffxiv_2.JPG"));
        const QString text = sources.filePath(QStringLiteral("notes.txt"));
        QVERIFY(image.save(first, "PNG") && image.save(second, "JPG"));
        QFile plain(text);
        QVERIFY(plain.open(QIODevice::WriteOnly) && plain.write("text") == 4);
        plain.close();
        auto *clipboard = QGuiApplication::clipboard();
        const auto copyFiles = [clipboard](const QStringList &paths) {
            QList<QUrl> urls;
            for (const QString &path : paths)
                urls.append(QUrl::fromLocalFile(path));
            auto *mime = new QMimeData;
            mime->setUrls(urls);
            clipboard->setMimeData(mime);
        };

        copyFiles({first, second});
        QVERIFY(fixture.store.clipboardHasImage());
        const QVariantMap result = fixture.store.addClipboard(kRunId());
        QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(result.value(QStringLiteral("error")).toString()));
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), 2);
        QVERIFY(QFileInfo::exists(first) && QFileInfo::exists(second));

        // A file that is not a picture, alone or among pictures, leaves Ctrl+V to the text field.
        copyFiles({text});
        QVERIFY(!fixture.store.clipboardHasImage());
        copyFiles({first, text});
        QVERIFY(!fixture.store.clipboardHasImage());
        QVERIFY(!fixture.store.addClipboard(kRunId()).value(QStringLiteral("ok")).toBool());
        auto *remote = new QMimeData;
        remote->setUrls({QUrl(QStringLiteral("https://example.invalid/picture.png"))});
        clipboard->setMimeData(remote);
        QVERIFY(!fixture.store.clipboardHasImage());
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), 2);
        clipboard->clear();
    }

    void emptyTextCorruptOversizedAndBombClipboardsNeverWrite()
    {
        StoreFixture fixture;
        auto *clipboard = QGuiApplication::clipboard();
        clipboard->clear();
        QVERIFY(!fixture.store.clipboardHasImage());
        QVERIFY(!fixture.store.addClipboard(kRunId()).value(QStringLiteral("ok")).toBool());
        clipboard->setText(QStringLiteral("ordinary reflection text"));
        QVERIFY(!fixture.store.clipboardHasImage());
        QVERIFY(!fixture.store.addClipboard(kRunId()).value(QStringLiteral("ok")).toBool());
        const auto setEncoded = [&](const QString &format, const QByteArray &bytes) {
            auto *mime = new QMimeData;
            mime->setData(format, bytes);
            clipboard->setMimeData(mime);
        };
        setEncoded(QStringLiteral("image/png"), QByteArrayLiteral("truncated png"));
        QVERIFY(fixture.store.clipboardHasImage());
        QVERIFY(!fixture.store.addClipboard(kRunId()).value(QStringLiteral("ok")).toBool());
        setEncoded(QStringLiteral("image/png"), QByteArray(mr::NoteImageStore::kMaxImageBytes + 1, '\0'));
        auto result = fixture.store.addClipboard(kRunId());
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QVERIFY(result.value(QStringLiteral("error")).toString().contains(QStringLiteral("超过")));
        setEncoded(QStringLiteral("image/bmp"), bmpBombHeader());
        result = fixture.store.addClipboard(kRunId());
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QVERIFY(result.value(QStringLiteral("error")).toString().contains(QStringLiteral("分辨率")));
        QVERIFY(fixture.store.imagesFor(kRunId()).isEmpty());
        QVERIFY(!QDir(fixture.runDir()).exists());
        QVERIFY(!fixture.store.addClipboard(QStringLiteral("../outside")).value(QStringLiteral("ok")).toBool());
        clipboard->clear();
    }

    void clipboardCopyFailureCanRetryWithoutLeavingCopiesOrTemporaryFiles()
    {
        StoreFixture fixture;
        QImage image(24, 16, QImage::Format_RGB32);
        image.fill(Qt::cyan);
        QGuiApplication::clipboard()->setImage(image);
        QString temporarySource;
        fixture.store.setCopyFunctionForTesting([&](const QString &source, const QString &) {
            temporarySource = source;
            return false;
        });
        const auto failed = fixture.store.addClipboard(kRunId());
        QVERIFY(!failed.value(QStringLiteral("ok")).toBool());
        QVERIFY(!temporarySource.isEmpty());
        QVERIFY(!QFileInfo::exists(temporarySource));
        QVERIFY(fixture.store.imagesFor(kRunId()).isEmpty());
        fixture.store.setCopyFunctionForTesting({});
        QVERIFY(fixture.store.addClipboard(kRunId()).value(QStringLiteral("ok")).toBool());
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), 1);
        QGuiApplication::clipboard()->clear();
    }

    void clipboardAddsRespectTheSamePerRunImageLimit()
    {
        StoreFixture fixture;
        const QString picture = fixture.picture(QStringLiteral("existing.png"));
        QStringList sources;
        for (int i = 0; i < mr::NoteImageStore::kMaxImagesPerRun; ++i)
            sources.append(picture);
        QVERIFY(fixture.store.commit(kRunId(), sources, {}).value(QStringLiteral("ok")).toBool());
        QImage image(24, 16, QImage::Format_RGB32);
        image.fill(Qt::yellow);
        QGuiApplication::clipboard()->setImage(image);
        const auto result = fixture.store.addClipboard(kRunId());
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QVERIFY(result.value(QStringLiteral("error")).toString().contains(QString::number(mr::NoteImageStore::kMaxImagesPerRun)));
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), mr::NoteImageStore::kMaxImagesPerRun);
        QGuiApplication::clipboard()->clear();
    }

    void oneStepAddAndRemoveAreCommitsOfOne()
    {
        StoreFixture fixture;
        QSignalSpy changed(&fixture.store, &mr::NoteImageStore::imagesChanged);
        const QString shot = fixture.picture(QStringLiteral("shot.png"));

        QVariantMap result = fixture.store.addFile(kRunId(), shot);
        QVERIFY2(result.value(QStringLiteral("ok")).toBool(),
                 qPrintable(result.value(QStringLiteral("error")).toString()));
        QCOMPARE(result.value(QStringLiteral("added")).toStringList(), QStringList{shot});
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), 1);
        QCOMPARE(changed.count(), 1);

        result = fixture.store.addFile(kRunId(), QStringLiteral("Z:/nowhere/none.png"));
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), 1);

        const QString stored =
            fixture.store.imagesFor(kRunId()).constFirst().toMap().value(QStringLiteral("path")).toString();
        result = fixture.store.removeOne(kRunId(), fixture.pictures.path() + QStringLiteral("/shot.png"));
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QVERIFY(QFileInfo::exists(shot));
        result = fixture.store.removeOne(kRunId(), stored);
        QVERIFY2(result.value(QStringLiteral("ok")).toBool(),
                 qPrintable(result.value(QStringLiteral("error")).toString()));
        QVERIFY(fixture.store.imagesFor(kRunId()).isEmpty());
        QCOMPARE(changed.count(), 2);
    }

    void aRunHoldsAtMostTwentyImages()
    {
        StoreFixture fixture;
        QStringList adds;
        for (int i = 0; i < mr::NoteImageStore::kMaxImagesPerRun; ++i)
            adds.append(fixture.picture(QStringLiteral("p%1.png").arg(i)));
        QVariantMap result = fixture.store.commit(kRunId(), adds, {});
        QVERIFY2(result.value(QStringLiteral("ok")).toBool(),
                 qPrintable(result.value(QStringLiteral("error")).toString()));
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), mr::NoteImageStore::kMaxImagesPerRun);

        const QString extra = fixture.picture(QStringLiteral("extra.png"));
        result = fixture.store.commit(kRunId(), {extra}, {});
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QVERIFY(result.value(QStringLiteral("error")).toString().contains(QString::fromUtf8("最多")));
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), mr::NoteImageStore::kMaxImagesPerRun);

        // A removal in the same commit frees the slot.
        const QString oldest =
            fixture.store.imagesFor(kRunId()).constFirst().toMap().value(QStringLiteral("path")).toString();
        result = fixture.store.commit(kRunId(), {extra}, {oldest});
        QVERIFY2(result.value(QStringLiteral("ok")).toBool(),
                 qPrintable(result.value(QStringLiteral("error")).toString()));
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), mr::NoteImageStore::kMaxImagesPerRun);
    }

    void aCopyThatFailsMidBatchRollsBackAndReportsNothingAdded()
    {
        StoreFixture fixture;
        QSignalSpy changed(&fixture.store, &mr::NoteImageStore::imagesChanged);
        const QString first = fixture.picture(QStringLiteral("one.png"));
        const QString second = fixture.picture(QStringLiteral("two.png"), Qt::blue);

        // The first copy lands, the second is refused by the file system.
        int copies = 0;
        fixture.store.setCopyFunctionForTesting([&copies](const QString &source, const QString &target) {
            return ++copies == 1 && QFile::copy(source, target);
        });
        const QVariantMap result = fixture.store.commit(kRunId(), {first, second}, {});
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QVERIFY(result.value(QStringLiteral("error")).toString().contains(QString::fromUtf8("无法把图片复制")));
        QCOMPARE(copies, 2);

        // All-or-nothing on disk, and the report says so: a caller that trusted
        // `added` would otherwise drop the first image from its staging list
        // although its copy was just rolled back.
        QVERIFY(result.value(QStringLiteral("added")).toStringList().isEmpty());
        QVERIFY(fixture.store.imagesFor(kRunId()).isEmpty());
        QVERIFY(!QDir(fixture.runDir()).exists());
        QCOMPARE(changed.count(), 0);
        QVERIFY(QFileInfo::exists(first));
        QVERIFY(QFileInfo::exists(second));

        // Back to the real copy, the same batch goes through.
        fixture.store.setCopyFunctionForTesting({});
        const QVariantMap retry = fixture.store.commit(kRunId(), {first, second}, {});
        QVERIFY2(retry.value(QStringLiteral("ok")).toBool(),
                 qPrintable(retry.value(QStringLiteral("error")).toString()));
        QCOMPARE(retry.value(QStringLiteral("added")).toStringList(), QStringList({first, second}));
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), 2);
    }

#ifdef Q_OS_WIN
    void partialRollbackReportsOnlyTheSourceOfTheLockedCopy()
    {
        StoreFixture fixture;
        QSignalSpy changed(&fixture.store, &mr::NoteImageStore::imagesChanged);
        const QString first = fixture.picture(QStringLiteral("one.png"));
        const QString second = fixture.picture(QStringLiteral("two.png"), Qt::blue);
        const QString third = fixture.picture(QStringLiteral("three.png"), Qt::green);
        HANDLE lock = INVALID_HANDLE_VALUE;
        const auto release = qScopeGuard([&] { if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock); });
        fixture.store.setCopyFunctionForTesting([&](const QString &source, const QString &target) {
            if (source == third || !QFile::copy(source, target))
                return false;
            if (source == second)
                lock = CreateFileW(reinterpret_cast<LPCWSTR>(target.utf16()), GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            return true;
        });
        const QVariantMap result = fixture.store.commit(kRunId(), {first, second, third}, {});
        QVERIFY(lock != INVALID_HANDLE_VALUE);
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QCOMPARE(result.value(QStringLiteral("added")).toStringList(), QStringList{second});
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), 1);
        QCOMPARE(changed.count(), 1);
        fixture.store.setCopyFunctionForTesting({});
        QVERIFY(fixture.store.commit(kRunId(), {first, third}, {}).value(QStringLiteral("ok")).toBool());
        QCOMPARE(fixture.store.imagesFor(kRunId()).size(), 3);
    }
#endif

    void aDeclaredCanvasBeyondTheCapIsRefusedBeforeDecoding()
    {
        StoreFixture fixture;

        const QString bomb = QDir(fixture.pictures.path()).absoluteFilePath(QStringLiteral("bomb.bmp"));
        QVERIFY(mrtest::writeFile(bomb, bmpBombHeader()));
        const QVariantMap look = fixture.store.inspect(bomb);
        QVERIFY(!look.value(QStringLiteral("ok")).toBool());
        QVERIFY2(look.value(QStringLiteral("error")).toString().contains(QString::fromUtf8("分辨率")),
                 qPrintable(look.value(QStringLiteral("error")).toString()));

        // Refused before any copy, so the folder never appears.
        const QVariantMap result = fixture.store.commit(kRunId(), {bomb}, {});
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QVERIFY(!QDir(fixture.runDir()).exists());

        // An ordinary screenshot-sized canvas is fine (the byte cap governs it).
        const QString shot = fixture.picture(QStringLiteral("shot.png"));
        QVERIFY(fixture.store.inspect(shot).value(QStringLiteral("ok")).toBool());
    }

    void aRunFolderThatIsAJunctionIsNeverWrittenOrDeletedThrough()
    {
        StoreFixture fixture;
        QVERIFY(QDir().mkpath(fixture.store.rootDirectory()));

        // Somewhere else on the disk, with a file in it, and the run folder
        // planted as a junction pointing there.
        QTemporaryDir elsewhere;
        const QString victim = QDir(elsewhere.path()).absoluteFilePath(QStringLiteral("victim.png"));
        QVERIFY(writeImage(victim));
        if (!mrtest::makeJunction(fixture.runDir(), elsewhere.path()))
            QSKIP("mklink /J is unavailable here");
        const QFileInfo planted(fixture.runDir());
        QVERIFY(planted.exists());
        QVERIFY(planted.isJunction());
        // Whatever happens below, the junction goes before the fixtures do, or
        // QTemporaryDir would clean the target through it.
        auto unlink = qScopeGuard([&] { QDir(fixture.store.rootDirectory()).rmdir(kRunId()); });

        // The file shows through the junction, and its path lies inside the run
        // folder on paper; deleting it must still be refused.
        const QString throughJunction = fixture.runDir() + QStringLiteral("/victim.png");
        QVERIFY(QFileInfo::exists(throughJunction));
        QVariantMap result = fixture.store.removeOne(kRunId(), throughJunction);
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QVERIFY2(result.value(QStringLiteral("error")).toString().contains(QString::fromUtf8("重定向")),
                 qPrintable(result.value(QStringLiteral("error")).toString()));
        QVERIFY(QFileInfo::exists(victim));

        // Nor is anything written through it.
        const QString shot = fixture.picture(QStringLiteral("shot.png"));
        result = fixture.store.addFile(kRunId(), shot);
        QVERIFY(!result.value(QStringLiteral("ok")).toBool());
        QCOMPARE(QDir(elsewhere.path()).entryList(QDir::Files).size(), 1);
        QVERIFY(planted.exists());
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(NoteImageStore)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    NoteImageStoreTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "NoteImageStoreTests.moc"
