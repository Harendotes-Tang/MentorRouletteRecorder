#include "DesktopTestRunner.h"
#include "OcrStubSupport.h"
#include "ScreenshotImportParser.h"
#include "ScreenshotLayoutSupport.h"

#include <QGuiApplication>
#include <QTest>

namespace {
using mrtest::word;

QByteArray webLine(int n, bool withLevel, const QString &time)
{
    const int y = 45 + 108 * n;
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
            bands.append(QRect(7, 7 + 108 * i, 1500, 93));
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
};
} // namespace

MR_DESKTOP_QTEST_SUITE(ScreenshotMixedLayout, ScreenshotMixedLayoutTests, QGuiApplication)
#include "ScreenshotMixedLayoutTests.moc"
