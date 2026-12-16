#include "DesktopTestRunner.h"
#include "OcrStubSupport.h"
#include "ScreenshotLayoutSupport.h"
#include "ScreenshotNoteReread.h"

#include <QGuiApplication>
#include <QJsonObject>
#include <QTest>

namespace {
using mr::screenshot::NoteReread;
using mr::screenshot::Word;
using mrtest::word;

QImage noteImage()
{
    QImage image(500, 320, QImage::Format_RGB32);
    image.fill(QColor(97, 51, 51));
    QPainter painter(&image);
    painter.setPen(Qt::white);
    for (int y = 10; y < 300; y += 24)
        painter.drawText(20, y + 13, QStringLiteral("hello :)"));
    return image;
}

QString preview(const NoteReread &retry, const QImage &image, const QString &source, const QByteArray &votes)
{
    QJsonArray candidates{QJsonObject{{"reflection_text", source}}};
    const QVariantList evidence{QVariantMap{{"source_rect", QVariantMap{{"y", 0}}}}};
    retry.apply(mrtest::ocrTsvHeader() + votes, retry.sheet(image).size(), candidates, evidence);
    return candidates.first().toObject().value("reflection_text").toString();
}

QByteArray pair(int sample, const QString &first, const QString &second, double score = 99, int x = 15)
{
    const int y = (sample * 120) + 16;
    return word(y, x, y, 65, 20, first, score) + word(y + 60, x, y + 60, 65, 20, second);
}

class ScreenshotNoteRereadTests final : public QObject
{
    Q_OBJECT

private slots:
    void agreement_data()
    {
        QTest::addColumn<QString>("source");
        QTest::addColumn<QString>("read");
        QTest::addColumn<bool>("accept");
        QTest::newRow("lowercase") << QStringLiteral("helo") << QStringLiteral("hello") << true;
        QTest::newRow("smile") << QStringLiteral("hello :") << QStringLiteral("hello :)") << true;
        QTest::newRow("missing-colon") << QStringLiteral("hello )") << QStringLiteral("hello :)") << true;
        QTest::newRow("missing-smile") << QStringLiteral("hello") << QStringLiteral("hello :)") << true;
        QTest::newRow("weak-line") << QStringLiteral("最后行") << QStringLiteral("最后一行") << true;
        QTest::newRow("width") << QStringLiteral("你好：)") << QStringLiteral("你好:)") << false;
        QTest::newRow("unrelated") << QStringLiteral("helo") << QStringLiteral("help") << false;
        QTest::newRow("digit") << QStringLiteral("lv2") << QStringLiteral("lv22") << false;
        QTest::newRow("case") << QStringLiteral("helo") << QStringLiteral("Hello") << false;
        QTest::newRow("invented") << QStringLiteral("hello") << QStringLiteral("hello!") << false;
    }

    void agreement()
    {
        QFETCH(QString, source);
        QFETCH(QString, read);
        QFETCH(bool, accept);
        const auto image = noteImage();
        NoteReread retry;
        retry.add(image, image.rect(), {{.rect = QRect(18, 10, 70, 16), .text = source, .confidence = 0.75}}, source);
        QCOMPARE(preview(retry, image, source, pair(0, read, read)), accept ? read : source);
        QCOMPARE(preview(retry, image, source, pair(0, source, read)), source);
        QCOMPARE(preview(retry, image, source, pair(0, read, read, 67)), source);
        QCOMPARE(preview(retry, image, source, pair(0, read, read, 99, 700)), source);
    }

    void onlyTheMissingParenthesisNeedsAgreement()
    {
        const auto image = noteImage();
        for (const auto &source : {QStringLiteral("谢谢:"), QStringLiteral("谢谢：")}) {
            NoteReread retry;
            retry.add(image, image.rect(), {{.rect = QRect(18, 10, 70, 16), .text = source, .confidence = 0.74}}, source);
            const auto views = pair(0, QStringLiteral("谢谢:)"), QStringLiteral("谢谢：)"), 84);
            QCOMPARE(preview(retry, image, source, views), source + u')');
            QCOMPARE(preview(retry, image, source, pair(0, QStringLiteral("谢谢:)"), QStringLiteral("谢：)"))), source);
            QCOMPARE(preview(retry, image, source, pair(0, QStringLiteral("谢谢:)"), QStringLiteral("谢谢:)"), 63)), source);
        }
    }

    void duplicateBoxesCannotInventLetters()
    {
        const auto image = noteImage();
        NoteReread retry;
        retry.add(image, image.rect(), {{.rect = QRect(18, 10, 70, 16), .text = "ok", .confidence = 0.72}}, "ok");
        const auto duplicate = pair(0, "ok", "ok") + pair(0, "ok", "ok");
        QCOMPARE(preview(retry, image, "ok", duplicate), QStringLiteral("ok"));
        const auto adjacent = pair(0, "ok", "ok") + pair(0, ":)", ":)", 99, 81);
        QCOMPARE(preview(retry, image, "ok", adjacent), QStringLiteral("ok:)"));
    }

    void conflictingSlotDoesNotDiscardNextLine()
    {
        const auto image = noteImage();
        const QString source = QStringLiteral("helo\nhelo");
        NoteReread retry;
        retry.add(image, image.rect(), {{.rect = QRect(18, 10, 70, 16), .text = "helo", .confidence = 0.72},
                                         {.rect = QRect(18, 34, 70, 16), .text = "helo", .confidence = 0.85}}, source);
        const auto votes = pair(0, "hello", "hello") + pair(1, "hello", "hello");
        QCOMPARE(preview(retry, image, source, votes), QStringLiteral("hello\nhello"));
        for (int y : {3, 40, 54}) {
            const auto conflict = word(500, 20, y, 42, 10, "help", 30);
            QCOMPARE(preview(retry, image, source, votes + conflict), QStringLiteral("helo\nhello"));
        }
    }

    void weakLastLineSurvivesLimit()
    {
        const auto image = noteImage();
        NoteReread retry;
        QList<Word> lines;
        for (int i = 0; i < 10; ++i)
            lines.append({.rect = QRect(18, 10 + (24 * i), 70, 20), .text = "hello", .confidence = 0.99});
        lines.append({.rect = QRect(18, 250, 70, 16), .text = "helo", .confidence = 0.72});
        const auto prefix = QStringLiteral("hello\n").repeated(10);
        retry.add(image, image.rect(), lines, prefix + "helo");
        QCOMPARE(retry.sheet(image).height(), 1200);
        QCOMPARE(preview(retry, image, prefix + "helo", pair(9, "hello", "hello")), prefix + "hello");
    }

    void bottomLineWinsEvenWhenRegisteredFirst()
    {
        const auto image = noteImage();
        NoteReread retry;
        retry.add(image, image.rect(), {{.rect = QRect(18, 250, 70, 16), .text = "helo", .confidence = 0.72}}, "helo");
        for (int i = 0; i < 10; ++i)
            retry.add(image, image.rect(),
                      {{.rect = QRect(18, 10 + (i * 24), 70, 16), .text = "hello", .confidence = 0.72}}, "hello");
        QCOMPARE(preview(retry, image, "helo", pair(0, "hello", "hello")), QStringLiteral("hello"));
    }

    void restoredTextCannotExceedImportLimit()
    {
        const auto image = noteImage();
        for (int length : {1999, 2000}) {
            NoteReread retry;
            const QString prefix = QString(length - 5, u'字') + u'\n';
            const QString original = prefix + "helo";
            retry.add(image, image.rect(), {{.rect = QRect(18, 10, 70, 16), .text = "helo", .confidence = 0.72}}, original);
            QCOMPARE(preview(retry, image, original, pair(0, "hello", "hello")),
                     length == 2000 ? original : prefix + "hello");
        }
    }

    void blankClippedAndTimeAreSkipped()
    {
        const auto image = noteImage();
        NoteReread retry;
        for (const QRect &rect : {QRect(200, 10, 80, 16), QRect(18, 0, 70, 16), QRect(18, 10, 500, 16)})
            retry.add(image, image.rect(), {{.rect = rect, .text = "hello", .confidence = 0.6}}, "hello");
        const QString time = QStringLiteral("2024-08-27 14:31:57");
        retry.add(image, image.rect(), {{.rect = QRect(18, 10, 70, 16), .text = time, .confidence = 0.6}}, time);
        QVERIFY(retry.sheet(image).isNull());
    }
};
} // namespace

MR_DESKTOP_QTEST_SUITE(ScreenshotNoteReread, ScreenshotNoteRereadTests, QGuiApplication)
#include "ScreenshotNoteRereadTests.moc"
