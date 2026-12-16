#include "DesktopTestRunner.h"
#include "OcrStubSupport.h"
#include "ScreenshotImportParser.h"
#include "ScreenshotLayoutSupport.h"

#include <QGuiApplication>
#include <QTest>

#include <tuple>

namespace {
using mrtest::word;

QByteArray webLine(int n, bool withLevel, const QString &time)
{
    const int y = 45 + (108 * n);
    QByteArray words;
    if (withLevel)
        words += word(n + 1, 145, y, 44, 15, QStringLiteral("Lv.10"));
    return words + word(n + 1, 286, y, 171, 20, QStringLiteral("合成副本%1").arg(n))
        + word(n + 1, 484, y, 189, 15, time)
        + word(n + 1, 704, y, 80, 20, QStringLiteral("心得%1").arg(n));
}

class ScreenshotMixedLayoutTests final : public QObject
{
    Q_OBJECT
private slots:
    void dutySpelling_data()
    {
        QTest::addColumn<int>("level");
        QTest::addColumn<QString>("raw");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<bool>("pending");
        QTest::newRow("space") << 60 << QStringLiteral("亚历山大机神城律动之章1")
                               << QStringLiteral("亚历山大机神城 律动之章1") << false;
        QTest::newRow("width") << 20 << QStringLiteral("消灭恶徒团伙寄生蜂团!")
                               << QStringLiteral("消灭恶徒团伙寄生蜂团！") << false;
        QTest::newRow("short-width") << 15 << QStringLiteral("捕获金币龟!") << QStringLiteral("捕获金币龟！") << false;
        QTest::newRow("short-typo") << 15 << QStringLiteral("捕获金币归!") << QStringLiteral("捕获金币归!") << false;
        QTest::newRow("variant") << 83 << QStringLiteral("魔导神门巴別塔") << QStringLiteral("魔导神门巴别塔") << false;
        QTest::newRow("wrong-han") << 83 << QStringLiteral("魔导神门巴别搭") << QStringLiteral("魔导神门巴别塔") << true;
        QTest::newRow("missing-mark") << 20 << QStringLiteral("消灭恶徒团伙寄生蜂团")
                                      << QStringLiteral("消灭恶徒团伙寄生蜂团！") << true;
        QTest::newRow("duplicate") << 1 << QStringLiteral("陆行鸟竞赛:荒野大道")
                                   << QStringLiteral("陆行鸟竞赛：荒野大道") << true;
    }

    void dutySpelling()
    {
        QFETCH(int, level);
        QFETCH(QString, raw);
        QFETCH(QString, expected);
        QFETCH(bool, pending);
        const auto image = mrtest::webPage(1428, 124, {QRect(7, 7, 1500, 93)});
        const auto tsv = mrtest::ocrTsvHeader() + word(1, 145, 45, 44, 15, QStringLiteral("Lv.%1").arg(level))
            + word(1, 232, 45, 230, 20, raw)
            + word(1, 484, 45, 189, 15, QStringLiteral("2024-08-27 14:31:57"))
            + word(1, 704, 45, 130, 20, QStringLiteral("hello :) 別"));
        const auto rows = mr::ScreenshotImportParser::parse(image, tsv, {});
        QCOMPARE(rows.size(), 1);
        const auto row = rows.first().toMap();
        QCOMPARE(row.value("ocr_duty_name").toString(), raw);
        QCOMPARE(row.value("duty_name").toString(), expected);
        QCOMPARE(row.value("duty_candidate_pending").toBool(), pending);
        QCOMPARE(!row.value("warnings").toStringList().filter(QStringLiteral("已按同等级副本")).isEmpty(), pending);
        QCOMPARE(row.value("reflection_text").toString(), QStringLiteral("hello :) 別"));
        QVERIFY(row.value("needs_review").toBool());
    }

    void missingLevelKeepsOwnColumns_data()
    {
        QTest::addColumn<int>("missing");
        QTest::newRow("first") << 0;
        QTest::newRow("middle") << 4;
        QTest::newRow("last") << 9;
    }

    void missingLevelKeepsOwnColumns()
    {
        QFETCH(int, missing);
        QList<QRect> bands;
        QByteArray tsv = mrtest::ocrTsvHeader();
        QStringList times;
        for (int i = 0; i < 10; ++i) {
            bands.append(QRect(7, 7 + (108 * i), 1500, 93));
            times.append(QStringLiteral("2024-08-27 14:31:%1").arg(57 - i));
            tsv += webLine(i, i != missing, times.last());
        }
        const auto rows = mr::ScreenshotImportParser::parse(mrtest::webPage(1428, 1080, bands), tsv, {});
        QCOMPARE(rows.size(), 10);
        for (int i = 0; i < 10; ++i) {
            const auto row = rows[i].toMap();
            QCOMPARE(row.value("source_recorded_at").toString(), times[i]);
            QCOMPARE(row.value("ocr_duty_name").toString(), QStringLiteral("合成副本%1").arg(i));
            QCOMPARE(row.value("reflection_text").toString(), QStringLiteral("心得%1").arg(i));
            QCOMPARE(row.value("duty_level").toInt(), i == missing ? 0 : 10);
            QVERIFY(row.value("warnings").toStringList().filter(QStringLiteral("未能识别副本标题")).isEmpty());
        }
    }

    void titlelessCardDoesNotTakeTimeFromWebRow()
    {
        const auto image = mrtest::webPage(1428, 240, {QRect(7, 7, 1500, 93), QRect(7, 115, 1500, 93)});
        const QString time = QStringLiteral("2024-08-27 14:31:57");
        const auto tsv = mrtest::ocrTsvHeader() + word(1, 484, 45, 189, 15, time)
            + webLine(1, true, QStringLiteral("2024-08-25 16:57:22"));
        const auto rows = mr::ScreenshotImportParser::parse(image, tsv, {});
        QCOMPARE(rows.size(), 2);
        const auto first = rows.first().toMap();
        QCOMPARE(first.value("source_recorded_at").toString(), time);
        QVERIFY(first.value("duty_name").toString().isEmpty());
        QVERIFY(first.value("reflection_text").toString().isEmpty());
    }

    void noteTimestampDoesNotHideCardFooter()
    {
        const auto image = mrtest::webPage(1428, 430, {QRect(7, 7, 1500, 240), QRect(7, 331, 1500, 93)});
        const auto tsv = mrtest::ocrTsvHeader() + word(1, 310, 25, 250, 20, QStringLiteral("Lv.50 合成卡片"))
            + word(2, 310, 85, 320, 20, QStringLiteral("记于 2024-08-25 16:57:22"))
            + word(3, 310, 197, 240, 20, QStringLiteral("2024-08-27 12:35:14"))
            + webLine(3, true, QStringLiteral("2024-08-29 17:19:23"));
        const auto rows = mr::ScreenshotImportParser::parse(image, tsv, {});
        QCOMPARE(rows.size(), 2);
        const auto row = rows.first().toMap();
        QCOMPARE(row.value("source_recorded_at").toString(), QStringLiteral("2024-08-27 12:35:14"));
        QVERIFY(row.value("reflection_text").toString().contains(QStringLiteral("2024-08-25")));
        QVERIFY(!row.value("warnings").toStringList().filter(QStringLiteral("多个时间")).isEmpty());
    }

    void noTimeOnCardRemainsUnknown()
    {
        const auto image = mrtest::webPage(1428, 240, {QRect(7, 7, 1500, 93), QRect(7, 115, 1500, 93)});
        const auto tsv = mrtest::ocrTsvHeader() + word(1, 310, 25, 250, 20, QStringLiteral("Lv.50 合成卡片"))
            + webLine(1, true, QStringLiteral("2024-08-25 16:57:22"));
        const auto rows = mr::ScreenshotImportParser::parse(image, tsv, {});
        QCOMPARE(rows.size(), 2);
        QVERIFY(rows.first().toMap().value("source_recorded_at").toString().isEmpty());
        QVERIFY(rows.first().toMap().value("reflection_text").toString().isEmpty());
    }

    void titlelessCardKeepsANoteLineFarBelowItsTop()
    {
        // OCR 完全漏掉标题：远离卡片上沿的第一行是心得，不当作标题丢掉。
        const auto image = mrtest::webPage(600, 300, {QRect(30, 70, 540, 180)});
        const auto tsv = mrtest::ocrTsvHeader() + word(1, 150, 140, 260, 20, QStringLiteral("合成心得第一行"))
            + word(2, 150, 165, 260, 20, QStringLiteral("合成心得第二行"))
            + word(3, 380, 200, 190, 15, QStringLiteral("2026-10-01 12:34:56"));
        const auto rows = mr::ScreenshotImportParser::parse(image, tsv, {});
        QCOMPARE(rows.size(), 1);
        const auto row = rows.first().toMap();
        QVERIFY(row.value("duty_name").toString().isEmpty());
        QCOMPARE(row.value("reflection_text").toString(), QStringLiteral("合成心得第一行\n合成心得第二行"));
        QCOMPARE(row.value("source_recorded_at").toString(), QStringLiteral("2026-10-01 12:34:56"));
        QVERIFY(!row.value("warnings").toStringList().filter(QStringLiteral("未能识别副本标题")).isEmpty());
    }

    void missingLevelRowWithWrappedNoteKeepsOwnColumns()
    {
        // 等级漏读、心得又折成上下两行的网页行：副本名称、时间与两行心得都留在这一行。
        const auto image = mrtest::webPage(1428, 260, {QRect(7, 7, 1500, 93), QRect(7, 115, 1500, 131)});
        const QString time = QStringLiteral("2024-08-27 14:31:56");
        const auto tsv = mrtest::ocrTsvHeader() + webLine(0, true, QStringLiteral("2024-08-27 14:31:57"))
            + word(3, 704, 147, 80, 20, QStringLiteral("心得第一行"))
            + word(4, 286, 170, 171, 20, QStringLiteral("合成副本1")) + word(4, 484, 173, 189, 15, time)
            + word(5, 704, 193, 60, 20, QStringLiteral("第二行"));
        const auto rows = mr::ScreenshotImportParser::parse(image, tsv, {});
        QCOMPARE(rows.size(), 2);
        const auto row = rows[1].toMap();
        QCOMPARE(row.value("ocr_duty_name").toString(), QStringLiteral("合成副本1"));
        QCOMPARE(row.value("source_recorded_at").toString(), time);
        QCOMPARE(row.value("reflection_text").toString(), QStringLiteral("心得第一行\n第二行"));
        QCOMPARE(row.value("duty_level").toInt(), 0);
        QCOMPARE(row.value("source_rect").toMap().value("y").toInt(), 115);
        QVERIFY(row.value("warnings").toStringList().filter(QStringLiteral("未能识别副本标题")).isEmpty());
    }

    void tallRowWithAnUnreadDateKeepsItsRecord()
    {
        // 日期没认出、等级与副本名称居中在两行心得之间的高行（CR DB6）：标题离行底色上沿较远，
        // 但底色内它上方、与它同列的文字一行都没有，仍是这条记录的标题，记录不能整条消失。
        const auto image = mrtest::webPage(800, 260, {QRect(7, 115, 1500, 131)});
        const auto tsv = mrtest::ocrTsvHeader() + word(1, 520, 147, 80, 20, QStringLiteral("心得第一行"))
            + word(2, 145, 172, 44, 15, QStringLiteral("Lv.10")) + word(2, 286, 170, 171, 20, QStringLiteral("合成副本1"))
            + word(3, 520, 193, 60, 20, QStringLiteral("第二行"));
        const auto rows = mr::ScreenshotImportParser::parse(image, tsv, {});
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().toMap().value("duty_level").toInt(), 10);
        QCOMPARE(rows.first().toMap().value("ocr_duty_name").toString(), QStringLiteral("合成副本1"));
    }

    void levelLineUnderATitleCarryingItsTimeIsNoSecondCard()
    {
        // 标题自带完整记录时间时，这个时间不是前一张卡片的页脚（CR DB7）：
        // 卡片底色内偏下、以「Lv.」开头的正文不另起一张假卡片。
        const auto image = mrtest::webPage(600, 300, {QRect(30, 70, 540, 180)});
        const auto tsv = mrtest::ocrTsvHeader() + word(1, 150, 100, 65, 20, QStringLiteral("Lv.50"))
            + word(1, 225, 100, 120, 20, QStringLiteral("合成副本"), 96, 1, 2)
            + word(1, 380, 102, 190, 15, QStringLiteral("2026-10-01 12:34:56"), 96, 1, 3)
            + word(2, 150, 140, 200, 20, QStringLiteral("Lv.70 打完")) + word(3, 150, 165, 260, 20, QStringLiteral("合成心得第二行"));
        const auto rows = mr::ScreenshotImportParser::parse(image, tsv, {});
        QCOMPARE(rows.size(), 1);
        const auto row = rows.first().toMap();
        QCOMPARE(row.value("duty_level").toInt(), 50);
        QCOMPARE(row.value("ocr_duty_name").toString(), QStringLiteral("合成副本"));
        QCOMPARE(row.value("source_recorded_at").toString(), QStringLiteral("2026-10-01 12:34:56"));
        QCOMPARE(row.value("reflection_text").toString(), QStringLiteral("Lv.70 打完\n合成心得第二行"));
    }

    void titleCarryingItsTimeKeepsItsNote_data()
    {
        QTest::addColumn<bool>("measured");
        QTest::newRow("card") << true;
        QTest::newRow("blank") << false;
    }

    void titleCarryingItsTimeKeepsItsNote()
    {
        // 记录时间写在标题行时卡片没有页脚：标题下的心得照常读入。深色卡片不因标题行同时有等级、
        // 副本名称和日期就当作网页单行记录（心得会并进副本名称）；量不到卡片底色时，卡片也不在标题处截断。
        QFETCH(bool, measured);
        const auto image = mrtest::webPage(600, 300, measured ? QList<QRect>{QRect(30, 70, 540, 180)} : QList<QRect>{});
        const auto tsv = mrtest::ocrTsvHeader() + word(1, 150, 100, 65, 20, QStringLiteral("Lv.50"))
            + word(1, 225, 100, 120, 20, QStringLiteral("合成副本"), 96, 1, 2)
            + word(1, 380, 102, 190, 15, QStringLiteral("2026-10-01 12:34:56"), 96, 1, 3)
            + word(2, 150, 140, 260, 20, QStringLiteral("合成心得第一行")) + word(3, 150, 165, 260, 20, QStringLiteral("合成心得第二行"));
        QVERIFY(mr::ScreenshotImportParser::rowFields(image, tsv).isEmpty());
        const auto rows = mr::ScreenshotImportParser::parse(image, tsv, {});
        QCOMPARE(rows.size(), 1);
        const auto row = rows.first().toMap();
        QCOMPARE(row.value("duty_level").toInt(), 50);
        QCOMPARE(row.value("ocr_duty_name").toString(), QStringLiteral("合成副本"));
        QCOMPARE(row.value("source_recorded_at").toString(), QStringLiteral("2026-10-01 12:34:56"));
        QCOMPARE(row.value("reflection_text").toString(), QStringLiteral("合成心得第一行\n合成心得第二行"));
        QVERIFY(row.value("warnings").toStringList().filter(QStringLiteral("多个时间")).isEmpty());
    }

    void pagingWordsInsideARecordStayNoteText()
    {
        // 「2 of 4」与整行「>>>」写在卡片或行底色之内时是心得原文，不按分页控件丢弃。
        const auto page = mrtest::webPage(1428, 124, {QRect(7, 7, 1500, 93)});
        const auto webTsv = mrtest::ocrTsvHeader() + word(1, 145, 45, 44, 15, QStringLiteral("Lv.10"))
            + word(1, 286, 45, 171, 20, QStringLiteral("合成副本")) + word(1, 484, 45, 189, 15, QStringLiteral("2024-08-27 14:31:57"))
            + word(2, 704, 30, 130, 20, QStringLiteral("boss 2 of 4")) + word(3, 704, 62, 40, 20, QStringLiteral(">>>"));
        const auto card = mrtest::webPage(600, 300, {QRect(30, 70, 540, 180)});
        const auto cardTsv = mrtest::ocrTsvHeader() + word(1, 150, 100, 280, 20, QStringLiteral("Lv.50 合成副本"))
            + word(2, 150, 140, 260, 20, QStringLiteral("打了 2 of 4 个")) + word(3, 150, 165, 40, 20, QStringLiteral(">>>"))
            + word(4, 380, 200, 190, 15, QStringLiteral("2026-10-01 12:34:56"));
        for (const auto &[image, tsv, expected] : {std::tuple{page, webTsv, QStringLiteral("boss 2 of 4\n>>>")},
                                                   std::tuple{card, cardTsv, QStringLiteral("打了 2 of 4 个\n>>>")}}) {
            const auto rows = mr::ScreenshotImportParser::parse(image, tsv, {});
            QCOMPARE(rows.size(), 1);
            QCOMPARE(rows.first().toMap().value("reflection_text").toString(), expected);
            QVERIFY(rows.first().toMap().value("warnings").toStringList().filter(QStringLiteral("分页按钮")).isEmpty());
        }
        // 没有量到卡片底色时没有位置依据，「1 of 72」这类分页文字仍按页面控件处理。
        QImage blank(600, 300, QImage::Format_RGB32);
        blank.fill(Qt::white);
        const auto blankTsv = mrtest::ocrTsvHeader() + word(1, 150, 100, 280, 20, QStringLiteral("Lv.50 合成副本"))
            + word(2, 150, 140, 260, 20, QStringLiteral("合成正文")) + word(3, 150, 170, 120, 20, QStringLiteral("1 of 72"))
            + word(4, 380, 200, 190, 15, QStringLiteral("2026-10-01 12:34:56"));
        const auto rows = mr::ScreenshotImportParser::parse(blank, blankTsv, {});
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().toMap().value("reflection_text").toString(), QStringLiteral("合成正文"));
        QVERIFY(!rows.first().toMap().value("warnings").toStringList().filter(QStringLiteral("分页按钮")).isEmpty());
    }
};
} // namespace

MR_DESKTOP_QTEST_SUITE(ScreenshotMixedLayout, ScreenshotMixedLayoutTests, QGuiApplication)
#include "ScreenshotMixedLayoutTests.moc"
