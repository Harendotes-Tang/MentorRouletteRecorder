// The delete button at the end of a dlog web row: found by its pixels or its OCR word and kept out
// of the note, while a cross or an x that belongs to the note stays. The rest of the web rows is
// ScreenshotWebRowsTests.cpp.

#include "DesktopTestRunner.h"
#include "ScreenshotParserTestSupport.h"
#include "ScreenshotImportParser.h"

#include <QGuiApplication>
#include <QTest>
#include <QVariantMap>

namespace {
class ScreenshotWebRowDeleteMarkTests final : public QObject
{
    Q_OBJECT

private slots:
    void webRowDeleteMarkIsNeverNoteText();
    void webRowDeleteMarkFusedWithTheLastGlyphIsStripped();
    void webRowDeleteWordNearTheRowEndOnANarrowPage();
    void webRowDeleteMarkIsFoundByPixelsEvenWhenTouchingTheNote();
    void webRowCrossReadAsAGlyphAtTheRowEndIsNotNoteText();
    void webRowEndGlyphThatIsNotACrossStaysNoteText();
    void webRowThinAntialiasedDeleteMarkIsFound();
    void webRowLatinXIsStrippedOnlyWithAButtonBehindIt();
    void webRowLiteralCrossBesideAPixelLocatedButtonIsPreserved_data();
    void webRowLiteralCrossBesideAPixelLocatedButtonIsPreserved();
};
} // namespace

void ScreenshotWebRowDeleteMarkTests::webRowDeleteMarkIsNeverNoteText()
{
    // 行尾白色叉号是删除按钮。心得紧贴叉号时提示遮挡；短心得不提示，叉号都不进入正文。
    QImage image = webPage(1848, 230, {QRect(7, 10, 1823, 93), QRect(7, 120, 1823, 93)});
    const QByteArray tsv = ocrTsvHeader()
        + word(1, 145, 50, 44, 15, QStringLiteral("Lv.90"), 96, 1)
        + word(1, 330, 48, 140, 20, QStringLiteral("间歇灵泉哈姆岛"), 96, 2)
        + word(1, 520, 50, 106, 15, QStringLiteral("2024-09-19"), 96, 3)
        + word(1, 634, 50, 76, 15, QStringLiteral("23:05:12"), 96, 4)
        + word(1, 760, 48, 1020, 20, QStringLiteral("很长的心得一直写到删除按钮旁边我是天才"), 96, 5)
        + word(1, 1786, 48, 20, 20, QStringLiteral("×"), 90, 6)
        + word(1, 145, 160, 44, 15, QStringLiteral("Lv.90"), 96, 7)
        + word(1, 330, 158, 160, 20, QStringLiteral("雪山奥窟冥魂石洞"), 96, 8)
        + word(1, 520, 160, 106, 15, QStringLiteral("2024-09-20"), 96, 9)
        + word(1, 634, 160, 74, 15, QStringLiteral("12:40:33"), 96, 10)
        + word(1, 760, 158, 80, 20, QStringLiteral("无事发生"), 96, 11)
        + word(1, 1786, 158, 20, 20, QStringLiteral("×"), 90, 12);
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 2);
    const QVariantMap touching = rows[0].toMap();
    QCOMPARE(touching.value(QStringLiteral("reflection_text")).toString(),
             QStringLiteral("很长的心得一直写到删除按钮旁边我是天才"));
    QVERIFY(hasWarning(touching, QStringLiteral("删除按钮")));
    const QVariantMap apart = rows[1].toMap();
    QCOMPARE(apart.value(QStringLiteral("reflection_text")).toString(), QStringLiteral("无事发生"));
    QVERIFY(!hasWarning(apart, QStringLiteral("删除按钮")));
    for (const QVariant &value : rows) {
        QVERIFY(!value.toMap().value(QStringLiteral("reflection_text")).toString().contains(QStringLiteral("×")));
        QVERIFY(!hasWarning(value.toMap(), QStringLiteral("未识别到心得正文")));
        QCOMPARE(value.toMap().value(QStringLiteral("duty_level")).toInt(), 90);
    }
}

void ScreenshotWebRowDeleteMarkTests::webRowDeleteMarkFusedWithTheLastGlyphIsStripped()
{
    // 删除叉号与心得末字连成一个识别单词时，行尾的叉号仍不是正文，并提示可能遮挡。
    // × 本身不会是字母；末尾的 X 只有其后确有叉号笔画时才去掉（第二行画出了按钮）。
    QImage image = webPage(1848, 230, {QRect(7, 10, 1823, 93), QRect(7, 120, 1823, 93)});
    paintDeleteMark(image, QRect(1775, 159, 17, 17));
    const QByteArray tsv = ocrTsvHeader()
        + word(1, 145, 50, 44, 15, QStringLiteral("Lv.90"), 96, 1)
        + word(1, 330, 48, 140, 20, QStringLiteral("间歇灵泉哈姆岛"), 96, 2)
        + word(1, 520, 50, 106, 15, QStringLiteral("2024-09-19"), 96, 3)
        + word(1, 634, 50, 76, 15, QStringLiteral("23:05:12"), 96, 4)
        + word(1, 760, 48, 1030, 20, QStringLiteral("很长的心得一直写到删除按钮旁边我是天才×"), 96, 5)
        + word(1, 145, 160, 44, 15, QStringLiteral("Lv.90"), 96, 6)
        + word(1, 330, 158, 160, 20, QStringLiteral("雪山奥窟冥魂石洞"), 96, 7)
        + word(1, 520, 160, 106, 15, QStringLiteral("2024-09-20"), 96, 8)
        + word(1, 634, 160, 74, 15, QStringLiteral("12:40:33"), 96, 9)
        + word(1, 760, 158, 1032, 20, QStringLiteral("另一条写满整行的心得最后一个字母X"), 96, 10);
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("reflection_text")).toString(),
             QStringLiteral("很长的心得一直写到删除按钮旁边我是天才"));
    QCOMPARE(rows[1].toMap().value(QStringLiteral("reflection_text")).toString(),
             QStringLiteral("另一条写满整行的心得最后一个字母"));
    for (const QVariant &value : rows)
        QVERIFY(hasWarning(value.toMap(), QStringLiteral("删除按钮")));
}

void ScreenshotWebRowDeleteMarkTests::webRowDeleteWordNearTheRowEndOnANarrowPage()
{
    // 网页内容区较窄时行尾不在截图右侧 83% 之外；行尾的叉号仍按删除按钮处理。
    QImage image = webPage(1848, 120, {QRect(7, 10, 1093, 93)});
    const QByteArray tsv = ocrTsvHeader()
        + word(1, 145, 50, 44, 15, QStringLiteral("Lv.90"), 96, 1)
        + word(1, 330, 48, 140, 20, QStringLiteral("间歇灵泉哈姆岛"), 96, 2)
        + word(1, 520, 50, 106, 15, QStringLiteral("2024-09-19"), 96, 3)
        + word(1, 634, 50, 76, 15, QStringLiteral("23:05:12"), 96, 4)
        + word(1, 760, 48, 80, 20, QStringLiteral("无事发生"), 96, 5)
        + word(1, 1066, 48, 20, 20, QStringLiteral("×"), 90, 6);
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("reflection_text")).toString(), QStringLiteral("无事发生"));
    QVERIFY(!hasWarning(rows[0].toMap(), QStringLiteral("删除按钮")));
    const QList<mr::ScreenshotImportParser::RowGeometry> geometry = mr::ScreenshotImportParser::rowFields(image, tsv);
    QCOMPARE(geometry.size(), 1);
    QVERIFY(geometry[0].body.right() < 1066);
}

void ScreenshotWebRowDeleteMarkTests::webRowDeleteMarkIsFoundByPixelsEvenWhenTouchingTheNote()
{
    // 行尾删除叉号按像素认出（细笔画、抗锯齿），与心得末字相连时同样认出。
    // 叉号位置上的识别单词（这里被读成「Y」）不进入心得；紧贴心得时提示可能遮挡，分开时不提示。
    QImage image = webPage(1845, 230, {QRect(2, 7, 1829, 92), QRect(2, 115, 1829, 92)});
    {
        QPainter painter(&image);
        painter.fillRect(QRect(1765, 44, 15, 18), QColor(225, 232, 224)); // 「才」，右缘碰到叉号笔画。
    }
    paintDeleteMark(image, QRect(1779, 45, 17, 17));
    paintDeleteMark(image, QRect(1781, 153, 17, 17));
    const QByteArray tsv = ocrTsvHeader()
        + word(1, 140, 47, 44, 15, QStringLiteral("Lv.50"), 92, 1)
        + word(1, 281, 44, 209, 20, QStringLiteral("剑斗领域日影地修炼所"), 93, 2)
        + word(1, 521, 46, 105, 15, QStringLiteral("2024-09-13"), 97, 3)
        + word(1, 635, 46, 72, 15, QStringLiteral("17:45:11"), 97, 4)
        + word(1, 1700, 43, 60, 20, QStringLiteral("我是天"), 97, 5, 1)
        + word(1, 1765, 43, 14, 20, QStringLiteral("才"), 93, 5, 2)
        + word(1, 1781, 45, 17, 17, QStringLiteral("Y"), 83, 5, 3)
        + rowHead(115, QStringLiteral("Lv.44"), 6)
        + word(1, 720, 151, 40, 20, QStringLiteral("伤心"), 93, 10, 1)
        + word(1, 1781, 153, 17, 17, QStringLiteral("Y"), 83, 10, 2);
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("reflection_text")).toString(), QStringLiteral("我是天才"));
    QVERIFY(hasWarning(rows[0].toMap(), QStringLiteral("删除按钮")));
    QCOMPARE(rows[1].toMap().value(QStringLiteral("reflection_text")).toString(), QStringLiteral("伤心"));
    QVERIFY(!hasWarning(rows[1].toMap(), QStringLiteral("删除按钮")));
    // 分区识别用到的叉号是像素证据，心得列可越过它（擦除后读叉号右侧溢出的文字）。
    const QList<mr::ScreenshotImportParser::RowGeometry> geometry = mr::ScreenshotImportParser::rowFields(image, tsv);
    QCOMPARE(geometry.size(), 2);
    QVERIFY(geometry[0].deleteMark.contains(QPoint(1788, 53)));
    QVERIFY(geometry[1].deleteMark.contains(QPoint(1789, 161)));
}

void ScreenshotWebRowDeleteMarkTests::webRowCrossReadAsAGlyphAtTheRowEndIsNotNoteText()
{
    // 行尾单独一个「义」「久」「二」之类的字，只有字框里确有叉号笔画（两条对角线）时才是被误读的删除按钮。
    // 第一行的叉号中心偏淡，整体叉号检测认不出，由字框核对去掉；真正的「二」和没有叉号笔画的「久」保留。
    QImage image = webPage(1845, 440, {QRect(2, 7, 1829, 92), QRect(2, 115, 1829, 92),
                                        QRect(2, 223, 1829, 92), QRect(2, 331, 1829, 92)});
    {
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(QColor(235, 240, 235), 2.0));
        // 叉号的四段笔画，中心一段未画出。
        painter.drawLine(QPointF(1781, 45), QPointF(1787, 51));
        painter.drawLine(QPointF(1791, 55), QPointF(1797, 61));
        painter.drawLine(QPointF(1781, 61), QPointF(1787, 55));
        painter.drawLine(QPointF(1791, 51), QPointF(1797, 45));
        // 真正的「二」：两条横笔。
        painter.setRenderHint(QPainter::Antialiasing, false);
        painter.fillRect(QRect(1783, 157, 13, 2), QColor(235, 240, 235));
        painter.fillRect(QRect(1781, 166, 17, 2), QColor(235, 240, 235));
    }
    QByteArray tsv = ocrTsvHeader();
    for (int i = 0; i < 4; ++i)
        tsv += rowHead(7 + (108 * i), QStringLiteral("Lv.44"), (10 * i) + 1);
    tsv += word(1, 720, 44, 40, 20, QStringLiteral("伤心"), 93, 5, 1) + word(1, 1781, 45, 17, 17, QStringLiteral("义"), 83, 5, 2);
    tsv += word(1, 720, 152, 20, 20, QStringLiteral("第"), 93, 15, 1) + word(1, 1781, 153, 17, 17, QStringLiteral("二"), 93, 15, 2);
    tsv += word(1, 720, 260, 20, 20, QStringLiteral("好"), 93, 25, 1) + word(1, 1781, 261, 17, 17, QStringLiteral("久"), 93, 25, 2);
    tsv += word(1, 720, 368, 40, 20, QStringLiteral("很有"), 93, 35, 1) + word(1, 1745, 368, 36, 20, QStringLiteral("意义"), 93, 35, 2);
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 4);
    QVERIFY(mr::ScreenshotImportParser::rowFields(image, tsv).value(0).deleteMark.isNull());
    QCOMPARE(rows[0].toMap().value(QStringLiteral("reflection_text")).toString(), QStringLiteral("伤心"));
    QCOMPARE(rows[1].toMap().value(QStringLiteral("reflection_text")).toString(), QStringLiteral("第二"));
    QCOMPARE(rows[2].toMap().value(QStringLiteral("reflection_text")).toString(), QStringLiteral("好久"));
    QCOMPARE(rows[3].toMap().value(QStringLiteral("reflection_text")).toString(), QStringLiteral("很有意义"));
}

void ScreenshotWebRowDeleteMarkTests::webRowEndGlyphThatIsNotACrossStaysNoteText()
{
    // 行尾一个实心方块字的两条对角线也被笔画覆盖，但上、下、右三边中段不空，它不是删除叉号。
    QImage image = webPage(1845, 120, {QRect(2, 7, 1829, 92)});
    {
        QPainter painter(&image);
        painter.fillRect(QRect(1781, 45, 17, 17), QColor(225, 232, 224));
    }
    const QByteArray tsv = ocrTsvHeader() + rowHead(7, QStringLiteral("Lv.44"), 1)
        + word(1, 720, 43, 40, 20, QStringLiteral("伤心"), 93, 5, 1)
        + word(1, 1781, 45, 17, 17, QStringLiteral("口"), 90, 5, 2);
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("reflection_text")).toString(), QStringLiteral("伤心口"));
    QVERIFY(!hasWarning(rows[0].toMap(), QStringLiteral("删除按钮")));
    QVERIFY(mr::ScreenshotImportParser::rowFields(image, tsv).value(0).deleteMark.isNull());
}

void ScreenshotWebRowDeleteMarkTests::webRowThinAntialiasedDeleteMarkIsFound()
{
    // 浏览器缩小或截图缩放后叉号笔画只有约 1.2 像素：亮色笔画只在对角方向相连，仍须认出整个叉号。
    QImage image = webPage(1845, 120, {QRect(2, 7, 1829, 92)});
    paintDeleteMark(image, QRect(1781, 45, 17, 17), 1.2);
    const QByteArray tsv = ocrTsvHeader() + rowHead(7, QStringLiteral("Lv.44"), 1)
        + word(1, 720, 44, 40, 20, QStringLiteral("伤心"), 93, 10, 1)
        + word(1, 1781, 45, 17, 17, QStringLiteral("Y"), 83, 10, 2);
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("reflection_text")).toString(), QStringLiteral("伤心"));
    QVERIFY(mr::ScreenshotImportParser::rowFields(image, tsv).value(0).deleteMark.contains(QPoint(1789, 53)));
}

void ScreenshotWebRowDeleteMarkTests::webRowLatinXIsStrippedOnlyWithAButtonBehindIt()
{
    // 行尾心得以「thx」结尾、行尾没有删除按钮：x 是正文，不提示遮挡。
    // 有删除按钮且识别成「thx×」时只去掉 ×，不再把 x 也当成叉号去掉。
    QImage image = webPage(1845, 230, {QRect(2, 7, 1829, 92), QRect(2, 115, 1829, 92)});
    paintDeleteMark(image, QRect(1781, 153, 17, 17));
    const QByteArray tsv = ocrTsvHeader() + rowHead(7, QStringLiteral("Lv.44"), 1)
        + word(1, 720, 44, 40, 20, QStringLiteral("很好"), 93, 10, 1)
        + word(1, 1745, 45, 40, 17, QStringLiteral("thx"), 90, 10, 2)
        + rowHead(115, QStringLiteral("Lv.44"), 20)
        + word(1, 720, 152, 40, 20, QStringLiteral("很好"), 93, 30, 1)
        + word(1, 1745, 153, 52, 17, QStringLiteral("thx×"), 90, 30, 2);
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("reflection_text")).toString(), QStringLiteral("很好thx"));
    QVERIFY(!hasWarning(rows[0].toMap(), QStringLiteral("删除按钮")));
    QCOMPARE(rows[1].toMap().value(QStringLiteral("reflection_text")).toString(), QStringLiteral("很好thx"));
    QVERIFY(hasWarning(rows[1].toMap(), QStringLiteral("删除按钮")));
}

void ScreenshotWebRowDeleteMarkTests::webRowLiteralCrossBesideAPixelLocatedButtonIsPreserved_data()
{
    QTest::addColumn<QString>("literal");
    QTest::newRow("lowercase-x") << QStringLiteral("x");
    QTest::newRow("uppercase-x") << QStringLiteral("X");
    QTest::newRow("multiplication-sign") << QStringLiteral("×");
    QTest::newRow("cross-sign") << QStringLiteral("✕");
}

void ScreenshotWebRowDeleteMarkTests::webRowLiteralCrossBesideAPixelLocatedButtonIsPreserved()
{
    QFETCH(QString, literal);
    // 正文里的单独 x/× 靠近行尾，但与更右侧、已按像素确认的按钮不相交。
    // 既要保留正文符号，也要剔除真正的按钮，不能只看右缘位置或字符形状。
    QImage image = webPage(1845, 120, {QRect(2, 7, 1829, 92)});
    paintDeleteMark(image, QRect(1810, 45, 17, 17));
    const QByteArray tsv = ocrTsvHeader() + rowHead(7, QStringLiteral("Lv.44"), 1)
        + word(1, 720, 44, 40, 20, QStringLiteral("正文"), 93, 10)
        + word(1, 1770, 45, 17, 17, literal, 93, 11)
        + word(1, 1810, 45, 17, 17, QStringLiteral("X"), 90, 12);
    const auto geometry = mr::ScreenshotImportParser::rowFields(image, tsv);
    QCOMPARE(geometry.size(), 1);
    QVERIFY(geometry[0].deleteMark.contains(QPoint(1818, 53)));
    QVERIFY(!geometry[0].deleteMark.intersects(QRect(1770, 45, 17, 17)));
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("reflection_text")).toString(), QStringLiteral("正文") + literal);
}

MR_DESKTOP_TEST_SUITE(ScreenshotWebRowDeleteMark)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    ScreenshotWebRowDeleteMarkTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ScreenshotWebRowDeleteMarkTests.moc"
