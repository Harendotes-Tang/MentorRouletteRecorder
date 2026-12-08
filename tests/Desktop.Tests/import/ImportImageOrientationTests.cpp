// Loads both real Image objects from ImportRecordsDialog and supplies synthetic EXIF JPEGs.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QPainter>
#include <QQuickItemGrabResult>
#include <QQuickWindow>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QTemporaryDir>
#include <QTest>
#include <memory>

namespace {
class ImportImageOrientationTests final : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
    }
    void sourceAndWholeImageUseTheSameOrientationAsOcr_data()
    {
        QTest::addColumn<int>("orientation");
        QTest::addColumn<QSize>("expectedSize");
        QTest::addColumn<int>("filenameDpr");
        for (int dpr : {1, 2})
            for (int orientation = 0; orientation <= 8; ++orientation) {
                const QByteArray name = (orientation == 0 ? QStringLiteral("png")
                    : QStringLiteral("jpeg-exif-%1").arg(orientation)).toUtf8()
                    + "-dpr" + QByteArray::number(dpr);
                const QSize size = orientation >= 5 ? QSize(80, 160) : QSize(160, 80);
                QTest::newRow(name.constData()) << orientation << size << dpr;
            }
    }
    void sourceAndWholeImageUseTheSameOrientationAsOcr()
    {
        QFETCH(int, orientation);
        QFETCH(QSize, expectedSize);
        QFETCH(int, filenameDpr);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage raw(160, 80, QImage::Format_RGB32);
        raw.fill(Qt::red);
        {
            QPainter painter(&raw);
            painter.fillRect(QRect(80, 0, 80, 80), Qt::green);
            painter.fillRect(QRect(0, 40, 80, 40), Qt::blue);
            painter.fillRect(QRect(80, 40, 80, 40), Qt::yellow);
        }
        QByteArray encoded;
        QBuffer buffer(&encoded);
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(raw.save(&buffer, orientation == 0 ? "PNG" : "JPEG"));
        QByteArray exif = QByteArray::fromHex("45786966000049492a0008000000010012010300010000000100000000000000");
        exif[24] = static_cast<char>(orientation);
        const qsizetype length = exif.size() + 2;
        if (orientation != 0)
            encoded.insert(2, QByteArray::fromHex("ffe1") + static_cast<char>(length >> 8) + static_cast<char>(length & 255) + exif);
        const QString suffix = filenameDpr == 1 ? QString() : QStringLiteral("@2x");
        const QString path = directory.filePath(orientation == 0
            ? QStringLiteral("plain%1.png").arg(suffix) : QStringLiteral("oriented%1.jpg").arg(suffix));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(encoded), encoded.size());
        file.close();
        QImageReader reader(path);
        reader.setAutoTransform(true); // Same policy used by the OCR/controller source readers.
        const QImage oriented = reader.read();
        QCOMPARE(oriented.size(), expectedSize);
        QCOMPARE(oriented.devicePixelRatio(), qreal(filenameDpr));

        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 120; height: 160; visible: true
    ImportRecordsDialog { controller: null }
})", QUrl::fromLocalFile(QString::fromUtf8(MR_DESKTOP_QML_DIR) + "/dialogs/OrientationProbe.qml"));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root != nullptr, qPrintable(component.errorString()));
        auto *crop = root->findChild<QQuickItem *>(QStringLiteral("importSourceImage"));
        auto *whole = root->findChild<QQuickItem *>(QStringLiteral("importWholeImage"));
        QVERIFY(crop && whole);
        for (QQuickItem *image : {crop, whole}) {
            QVERIFY2(image->property("autoTransform").toBool(), qPrintable(image->objectName()));
            QVERIFY(image->setProperty("sourceClipRect", QRectF()));
            QVERIFY(image->setProperty("source", QUrl::fromLocalFile(path)));
            QTRY_COMPARE(image->property("status").toInt(), 1); // Image.Ready
            // @2x changes logical implicit dimensions, never the OCR pixel
            // rectangle. Keep sourceSize at its default full decoded resolution.
            QCOMPARE(image->property("sourceSize").toSize(), expectedSize);
            QCOMPARE(qRound(image->implicitWidth() * filenameDpr), expectedSize.width());
            QCOMPARE(qRound(image->implicitHeight() * filenameDpr), expectedSize.height());
        }
        auto *viewport = root->findChild<QQuickItem *>(QStringLiteral("importSourceCrop"));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(viewport && window);
        // Display the real crop visual independently of row selection. Its image
        // is still the production Image from the production import dialog.
        viewport->setParentItem(window->contentItem());
        viewport->setVisible(true);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        const QRect sourceRect(10, 20, 30, 40);
        QVERIFY(viewport->setProperty("sourceRect", QRectF(sourceRect)));
        QCOMPARE(viewport->property("cropRect").toRectF(), QRectF(sourceRect));
        const qreal scale = viewport->property("imageScale").toReal();
        QVERIFY(scale > 0);
        QCOMPARE(viewport->width(), sourceRect.width() * scale);
        QCOMPARE(viewport->height(), sourceRect.height() * scale);
        QCOMPARE(crop->x(), -sourceRect.x() * scale);
        QCOMPARE(crop->y(), -sourceRect.y() * scale);
        QTest::qWait(50);
        const auto grabbed = viewport->grabToImage();
        QVERIFY(grabbed);
        QTRY_VERIFY(!grabbed->image().isNull());
        const QImage actual = grabbed->image();
        const QImage expected = oriented.copy(sourceRect);
        for (qreal fx : {0.25, 0.75})
            for (qreal fy : {0.25, 0.75}) {
                const QColor a = actual.pixelColor(static_cast<int>(actual.width() * fx), static_cast<int>(actual.height() * fy));
                const QColor e = expected.pixelColor(static_cast<int>(expected.width() * fx), static_cast<int>(expected.height() * fy));
                QVERIFY2(qAbs(a.red() - e.red()) + qAbs(a.green() - e.green()) + qAbs(a.blue() - e.blue()) < 20,
                         qPrintable(QStringLiteral("orientation %1: actual %2 expected %3").arg(orientation).arg(a.name(), e.name())));
            }
        const QString evidence = qEnvironmentVariable("MR_DESKTOP_FIX_SCREENSHOTS");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            QVERIFY(actual.save(QDir(evidence).filePath(QStringLiteral("crop-exif-%1-dpr%2.png").arg(orientation).arg(filenameDpr))));
        }
        // Out-of-image OCR rectangles are intersected; unset source images have
        // no size yet and must not produce infinities or negative geometry.
        QVERIFY(viewport->setProperty("sourceRect", QRectF(-10, -20, 30, 40)));
        QCOMPARE(viewport->property("cropRect").toRectF(), QRectF(0, 0, 20, 20));
        QVERIFY(viewport->setProperty("sourceRect", QRectF(500, 500, 30, 40)));
        QCOMPARE(viewport->width(), 0.0);
        QCOMPARE(viewport->height(), 0.0);
        QVERIFY(crop->setProperty("source", QUrl()));
        QTRY_COMPARE(crop->property("status").toInt(), 0);
        QCOMPARE(viewport->width(), 0.0);
        QCOMPARE(viewport->height(), 0.0);
    }
    // 「第 %1 条」 and 「已勾选 %1 条」 are whole sentences: one plain text that elides, not a
    // rolling figure that clips mid-glyph and rolls the words beside the number
    // (audit 2026-12-02, L2-3).
    void rowAndSelectionSentencesAreOneElidingText()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 120; height: 160; visible: true
    ImportRecordsDialog { controller: null }
})", QUrl::fromLocalFile(QString::fromUtf8(MR_DESKTOP_QML_DIR) + "/dialogs/SentenceProbe.qml"));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root != nullptr, qPrintable(component.errorString()));
        for (const char *name : {"importRowNumber", "importSelectedCount"}) {
            auto *text = root->findChild<QQuickItem *>(QString::fromLatin1(name));
            QVERIFY2(text && text->inherits("QQuickText"), name);
            QCOMPARE(text->property("elide").toInt(), int(Qt::ElideRight));
            QCOMPARE(text->property("textFormat").toInt(), 0); // Text.PlainText
        }
        QCOMPARE(root->findChild<QQuickItem *>(QStringLiteral("importSelectedCount"))->property("text").toString(),
                 QString::fromUtf8("还没有勾选记录"));
    }
    // 耗时（毫秒）: digits, thousands separators allowed, are read as the number; anything else is
    // kept as typed, so the Collector refuses the row instead of the duration silently becoming
    // empty, as Number() made it (audit 2026-12-06, L2-1).
    void aTypedDurationIsReadOrRefusedNeverErased()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 120; height: 160; visible: true
    ImportRecordsDialog { controller: null }
})", QUrl::fromLocalFile(QString::fromUtf8(MR_DESKTOP_QML_DIR) + "/dialogs/DurationProbe.qml"));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root != nullptr, qPrintable(component.errorString()));
        QObject *dialog = root->findChild<QObject *>(QStringLiteral("importRecordsDialog"));
        QVERIFY(dialog);
        const auto read = [dialog](const QString &typed) {
            QVariant returned;
            QMetaObject::invokeMethod(dialog, "durationValue", Q_RETURN_ARG(QVariant, returned), Q_ARG(QVariant, typed));
            return returned;
        };
        QCOMPARE(read(QStringLiteral("1200000")).toDouble(), 1200000.0);
        QCOMPARE(read(QStringLiteral(" 1,200,000 ")).toDouble(), 1200000.0);
        QCOMPARE(read(QString::fromUtf8("1，200 000")).toDouble(), 1200000.0);
        for (const char *typed : {"20分钟", "20:00", "20 min"}) {
            const QVariant kept = read(QString::fromUtf8(typed));
            QCOMPARE(kept.typeId(), int(QMetaType::QString));
            QCOMPARE(kept.toString(), QString::fromUtf8(typed));
        }
        QVERIFY(read(QStringLiteral("  ")).isNull());
    }
    // The four filters are buttons without `text`: a screen reader is told each one's label and
    // count (audit 2026-12-06, L2-3).
    void theRecordFiltersAreNamedForScreenReaders()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 120; height: 160; visible: true
    ImportRecordsDialog { controller: null }
})", QUrl::fromLocalFile(QString::fromUtf8(MR_DESKTOP_QML_DIR) + "/dialogs/FilterNameProbe.qml"));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root != nullptr, qPrintable(component.errorString()));
        const QList<QPair<const char *, const char *>> filters{
            {"importFilterAll", "全部"}, {"importFilterAttention", "需处理"},
            {"importFilterUnknownJob", "职业未知"}, {"importFilterUnselected", "未勾选"}};
        for (const auto &[name, label] : filters) {
            auto *button = root->findChild<QQuickItem *>(QString::fromLatin1(name));
            QVERIFY2(button, name);
            QQmlExpression spoken(qmlContext(button), button, QStringLiteral("Accessible.name"));
            const QString text = spoken.evaluate().toString();
            QVERIFY2(!spoken.hasError(), qPrintable(spoken.error().toString()));
            QCOMPARE(text, QString::fromUtf8(label) + QStringLiteral(" 0"));
        }
    }
};
} // namespace
MR_DESKTOP_TEST_SUITE(ImportImageOrientation)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    ImportImageOrientationTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "ImportImageOrientationTests.moc"
