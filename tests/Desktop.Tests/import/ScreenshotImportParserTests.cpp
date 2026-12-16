// The screenshot parser on phone cards (titles, timestamps, notes, job icons and duty names) and
// its limits on a whole batch. The web page's rows are ScreenshotWebRowsTests.cpp and their delete
// button ScreenshotWebRowDeleteMarkTests.cpp.

#include "DesktopTestRunner.h"
#include "OcrStubSupport.h"
#include "ScreenshotLayoutSupport.h"
#include "ScreenshotParserTestSupport.h"
#include "ScreenshotImportParser.h"
#include "JobCatalog.h"
#include "JobIconClassifier.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QPainter>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <QVariantMap>

#include <algorithm>

namespace {

/** @brief 白底截图上一张手机卡片的深色底（x 30..569，自 y=70 起，高 cardHeight）。 */
QImage cardScreenshot(int cardHeight = 180)
{
    QImage image = screenshot();
    {
        QPainter painter(&image);
        painter.fillRect(QRect(30, 70, 540, cardHeight), QColor(85, 45, 45));
    }
    return image;
}

} // namespace

namespace {
class ScreenshotImportParserTests final : public QObject
{
    Q_OBJECT

private slots:
    void separatesCardsAndPreservesLineOrder();
    void sparseBlocksOnTheSameRowFormOneTitleAndTimestamp();
    void mobileAdjacentDateAndTimeBoxesKeepTheSourceTimestamp_data();
    void mobileAdjacentDateAndTimeBoxesKeepTheSourceTimestamp();
    void timestampAndCardBorderKeepAMissedTitleSeparate();
    void blueDutyIconIsNotTitleText();
    void ignoresDeleteAndPagingAndDoesNotInventRunFacts();
    void clippedCardStaysVisibleForCorrection();
    void invalidDateAndLowConfidenceRequireCorrection();
    void boundedInputsRejectWholeBatch();
    void candidateLimitRejectsWholeBatch();
    void localTemplateMatchRemainsReviewable();
    void differentGoldArtworkRemainsUnknown();
    void jobTemplatesExcludeBaseCraftingAndLimitedJobs();
    void missingLevelPrefixRequiresCardAndBlueIconAtTheTop();
    void dutyCandidatesRequireUniqueSameLevelChineseMatches();
    void mobileCardWithCloseFooterIsNotAWebRow();
    void mobileCardWithFooterRightUnderTheTitleIsNotAWebRow();
    void mobileBodyLineStartingWithLevelAndDateIsNotAWebRow();
    void mobileWatermarkLookingLikeALevelIsNotText();
};
} // namespace

void ScreenshotImportParserTests::separatesCardsAndPreservesLineOrder()
{
    QString error;
    // TSV order intentionally differs from screen order.
    const QByteArray tsv = ocrTsvHeader() + card(350, 10, QStringLiteral("2026-10-01 12:30:00"))
        + card(100);
    const QVariantList rows = mr::ScreenshotImportParser::parse(screenshot(), tsv,
                                                               QStringLiteral("C:/synthetic.png"), &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(rows.size(), 2);
    const QVariantMap first = rows[0].toMap();
    const QVariantMap second = rows[1].toMap();
    QCOMPARE(first.value(QStringLiteral("duty_name")).toString(), QStringLiteral("合成副本"));
    QCOMPARE(first.value(QStringLiteral("duty_level")).toInt(), 50);
    QCOMPARE(first.value(QStringLiteral("reflection_text")).toString(), QStringLiteral("合成心得第一行\n合成心得第二行"));
    QCOMPARE(first.value(QStringLiteral("source_recorded_at")).toString(), QStringLiteral("2026-10-01 12:34:56"));
    QCOMPARE(second.value(QStringLiteral("source_recorded_at")).toString(), QStringLiteral("2026-10-01 12:30:00"));
    QCOMPARE(first.value(QStringLiteral("source_image")).toString(), QStringLiteral("C:/synthetic.png"));
    QVERIFY(first.value(QStringLiteral("needs_review")).toBool());
    const QVariantMap rect = first.value(QStringLiteral("source_rect")).toMap();
    QVERIFY(rect.value(QStringLiteral("y")).toInt() <= 100);
    QVERIFY(rect.value(QStringLiteral("y")).toInt() + rect.value(QStringLiteral("height")).toInt() > 215);
    QVERIFY(rect.value(QStringLiteral("y")).toInt() + rect.value(QStringLiteral("height")).toInt() < 350);
}

void ScreenshotImportParserTests::sparseBlocksOnTheSameRowFormOneTitleAndTimestamp()
{
    const QByteArray tsv = ocrTsvHeader()
        + word(1, 150, 100, 35, 20, QStringLiteral("Lv."), 95, 1)
        + word(1, 185, 102, 30, 20, QStringLiteral("50"), 95, 2)
        + word(1, 250, 101, 220, 20, QStringLiteral("合成 副本"), 95, 3)
        + word(1, 150, 140, 200, 20, QStringLiteral("合成正文"), 95, 4)
        + word(1, 350, 200, 105, 15, QStringLiteral("2026-10-01"), 95, 5)
        + word(1, 462, 201, 90, 15, QStringLiteral("12:34:56"), 95, 6);
    const QVariantList rows = mr::ScreenshotImportParser::parse(screenshot(), tsv, {});
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("duty_name")).toString(), QStringLiteral("合成 副本"));
    QCOMPARE(rows[0].toMap().value(QStringLiteral("source_recorded_at")).toString(), QStringLiteral("2026-10-01 12:34:56"));
}

void ScreenshotImportParserTests::mobileAdjacentDateAndTimeBoxesKeepTheSourceTimestamp_data()
{
    QTest::addColumn<int>("gap");
    QTest::addColumn<QString>("date");
    QTest::addColumn<QString>("time");
    QTest::newRow("touching-boxes") << 0 << QStringLiteral("2026-10-01") << QStringLiteral("12:34:56");
    QTest::newRow("overlapping-boxes") << -4 << QStringLiteral("2026-10-01") << QStringLiteral("12:34:56");
    QTest::newRow("small-gap-boxes") << 2 << QStringLiteral("2026-10-01") << QStringLiteral("12:34:56");
    QTest::newRow("fullwidth-timestamp-separators") << 0 << QStringLiteral("2026－10－01") << QStringLiteral("12：34：56");
}

void ScreenshotImportParserTests::mobileAdjacentDateAndTimeBoxesKeepTheSourceTimestamp()
{
    QFETCH(int, gap);
    QFETCH(QString, date);
    QFETCH(QString, time);
    // 检测框的外扩可能吞掉原图中的日期/时间间距；完整字段仍须保留结构分隔。
    // 同张卡片里拆成相邻框的数字颜文字则必须继续合成 030，不能普遍补空格。
    const QByteArray tsv = ocrTsvHeader()
        + word(1, 150, 100, 280, 20, QStringLiteral("Lv.50 合成副本"), 96, 1)
        + word(2, 150, 140, 10, 20, QStringLiteral("0"), 96, 2)
        + word(2, 160, 140, 20, 20, QStringLiteral("30"), 96, 3)
        + word(3, 350, 200, 105, 15, date, 96, 4)
        + word(3, 455 + gap, 201, 90, 15, time, 96, 5);
    const QVariantList rows = mr::ScreenshotImportParser::parse(screenshot(300), tsv, {});
    QCOMPARE(rows.size(), 1);
    const QVariantMap row = rows[0].toMap();
    QCOMPARE(row.value(QStringLiteral("source_recorded_at")).toString(), QStringLiteral("2026-10-01 12:34:56"));
    QCOMPARE(row.value(QStringLiteral("reflection_text")).toString(), QStringLiteral("030"));
}

void ScreenshotImportParserTests::ignoresDeleteAndPagingAndDoesNotInventRunFacts()
{
    const QByteArray tsv = ocrTsvHeader()
        + word(1, 60, 30, 180, 20, QStringLiteral("返回首页"))
        + word(2, 150, 100, 280, 20, QStringLiteral("Lv.50 合成副本"))
        + word(3, 150, 140, 340, 20, QStringLiteral("合成正文"))
        + word(3, 530, 140, 20, 20, QStringLiteral("X"), 99, 1, 2)
        + word(4, 380, 200, 190, 15, QStringLiteral("2026-10-01 12:34:56"))
        + word(5, 60, 240, 350, 20, QStringLiteral("共719条记录 10/page 1 of 72"))
        + word(6, 180, 740, 350, 20, QStringLiteral("dlog.luyulight.cn"));
    const QVariantList rows = mr::ScreenshotImportParser::parse(screenshot(), tsv, {});
    QCOMPARE(rows.size(), 1);
    const QVariantMap row = rows[0].toMap();
    QCOMPARE(row.value(QStringLiteral("reflection_text")).toString(), QStringLiteral("合成正文"));
    QVERIFY(!row.contains(QStringLiteral("result")));
    QVERIFY(!row.contains(QStringLiteral("duration_seconds")));
    QVERIFY(!row.contains(QStringLiteral("entered_at_utc")));
    QVERIFY(!row.contains(QStringLiteral("ended_at_utc")));
    QVERIFY(!row.contains(QStringLiteral("confidence")));
    QVERIFY(row.value(QStringLiteral("job_id")).isNull());
    QVERIFY(hasWarning(row, QStringLiteral("删除按钮")));
    QVERIFY(hasWarning(row, QStringLiteral("时区")));
}

void ScreenshotImportParserTests::timestampAndCardBorderKeepAMissedTitleSeparate()
{
    QImage image = cardScreenshot();
    {
        QPainter painter(&image);
        painter.fillRect(QRect(30, 320, 540, 180), QColor(85, 45, 45));
    }
    const QByteArray tsv = ocrTsvHeader() + card(100)
        + word(10, 150, 350, 300, 20, QStringLiteral("unrecognised header"), 0)
        + word(11, 150, 390, 260, 20, QStringLiteral("合成第二卡正文"))
        + word(12, 380, 450, 190, 15, QStringLiteral("2026-10-01 12:30:00"));
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("source_recorded_at")).toString(), QStringLiteral("2026-10-01 12:34:56"));
    const QVariantMap missed = rows[1].toMap();
    QVERIFY(missed.value(QStringLiteral("duty_name")).toString().isEmpty());
    QVERIFY(missed.value(QStringLiteral("duty_level")).isNull());
    QCOMPARE(missed.value(QStringLiteral("reflection_text")).toString(), QStringLiteral("合成第二卡正文"));
    QCOMPARE(missed.value(QStringLiteral("source_recorded_at")).toString(), QStringLiteral("2026-10-01 12:30:00"));
    QVERIFY(hasWarning(missed, QStringLiteral("未能识别副本标题")));
}

void ScreenshotImportParserTests::blueDutyIconIsNotTitleText()
{
    QImage image = screenshot();
    {
        QPainter painter(&image);
        painter.fillRect(QRect(225, 98, 30, 25), QColor(15, 180, 230));
    }
    const QByteArray tsv = ocrTsvHeader()
        + word(1, 150, 100, 65, 20, QStringLiteral("Lv.50"))
        + word(1, 225, 100, 30, 20, QStringLiteral("(A)"), 40, 1, 2)
        + word(1, 270, 100, 200, 20, QStringLiteral("合成副本"), 96, 1, 3)
        + word(2, 150, 140, 260, 20, QStringLiteral("合成正文"))
        + word(3, 380, 200, 190, 15, QStringLiteral("2026-10-01 12:34:56"));
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("duty_name")).toString(), QStringLiteral("合成副本"));
}

void ScreenshotImportParserTests::clippedCardStaysVisibleForCorrection()
{
    const QByteArray tsv = ocrTsvHeader() + card(100)
        + word(10, 150, 640, 280, 20, QStringLiteral("Lv.59 合成裁切副本"))
        + word(11, 150, 690, 350, 20, QStringLiteral("10/page 1 of 72"))
        + word(12, 180, 740, 350, 20, QStringLiteral("dlog.luyulight.cn"));
    const QVariantList rows = mr::ScreenshotImportParser::parse(screenshot(), tsv, {});
    QCOMPARE(rows.size(), 2);
    const QVariantMap row = rows[1].toMap();
    QCOMPARE(row.value(QStringLiteral("duty_name")).toString(), QStringLiteral("合成裁切副本"));
    QVERIFY(row.value(QStringLiteral("reflection_text")).toString().isEmpty());
    QVERIFY(row.value(QStringLiteral("source_recorded_at")).toString().isEmpty());
    QVERIFY(row.value(QStringLiteral("needs_review")).toBool());
    QVERIFY(hasWarning(row, QStringLiteral("裁切")));
}

void ScreenshotImportParserTests::invalidDateAndLowConfidenceRequireCorrection()
{
    const QByteArray tsv = ocrTsvHeader()
        + word(1, 150, 100, 280, 20, QStringLiteral("Lv.50 合成副本"), 30)
        + word(2, 150, 140, 260, 20, QStringLiteral("合成正文"), 20)
        + word(3, 380, 200, 190, 15, QStringLiteral("2026-02-30 25:61:00"), 20);
    const QVariantList rows = mr::ScreenshotImportParser::parse(screenshot(), tsv, {});
    QCOMPARE(rows.size(), 1);
    const QVariantMap row = rows[0].toMap();
    QCOMPARE(row.value(QStringLiteral("source_recorded_at")).toString(), QStringLiteral("2026-02-30 25:61:00"));
    QVERIFY(hasWarning(row, QStringLiteral("原记录时间无法识别")));
    QVERIFY(hasWarning(row, QStringLiteral("文字识别可能不准")));
    QVERIFY(row.value(QStringLiteral("ocr_confidence")).toDouble() < 0.3);
}

void ScreenshotImportParserTests::boundedInputsRejectWholeBatch()
{
    QString error;
    const QImage image = screenshot();
    QVERIFY(mr::ScreenshotImportParser::parse({}, ocrTsvHeader() + card(100), {}, &error).isEmpty());
    QVERIFY(!error.isEmpty());
    // Mono storage keeps this 50,010,000-pixel limit test small in memory.
    const QImage tooLarge(10'000, 5001, QImage::Format_Mono);
    QVERIFY(!tooLarge.isNull());
    QVERIFY(mr::ScreenshotImportParser::parse(tooLarge, ocrTsvHeader() + card(100), {}, &error).isEmpty());
    QVERIFY(error.contains(QStringLiteral("5000")));
    QVERIFY(mr::ScreenshotImportParser::parse(image, QByteArray(mr::ScreenshotImportParser::MaxTsvBytes + 1, 'x'), {}, &error).isEmpty());
    QVERIFY(!error.isEmpty());
    QVERIFY(mr::ScreenshotImportParser::parse(image, QByteArray("not-tsv"), {}, &error).isEmpty());
    QVERIFY(!error.isEmpty());
    QVERIFY(mr::ScreenshotImportParser::parse(image, ocrTsvHeader() + card(100)
                                               + word(10, 590, 600, 40, 20, QStringLiteral("越界")), {}, &error).isEmpty());
    QVERIFY(error.contains(QStringLiteral("文字位置超出原图范围")));
    QVERIFY(mr::ScreenshotImportParser::parse(image, ocrTsvHeader() + card(100)
                                               + word(10, 150, 600, 40, 20, QStringLiteral("非法分值"), 101), {}, &error).isEmpty());
    QVERIFY(error.contains(QStringLiteral("文字评分异常")));
    QVERIFY(mr::ScreenshotImportParser::parse(image, ocrTsvHeader() + word(1, 150, 100, 200, 20, QStringLiteral("无卡片正文")), {}, &error).isEmpty());
    QVERIFY(error.contains(QStringLiteral("没有识别到带副本等级和名称，或完整记录时间的卡片")));
}

void ScreenshotImportParserTests::candidateLimitRejectsWholeBatch()
{
    QImage image(600, 50'000, QImage::Format_RGB32);
    image.fill(Qt::white);
    QByteArray tsv = ocrTsvHeader();
    for (int i = 0; i <= mr::ScreenshotImportParser::MaxCandidates; ++i)
        tsv += word(i + 1, 150, 10 + (i * 40), 280, 20, QStringLiteral("Lv.50 合成副本"));
    QString error;
    QVERIFY(mr::ScreenshotImportParser::parse(image, tsv, {}, &error).isEmpty());
    QVERIFY(error.contains(QStringLiteral("1000")));
}

void ScreenshotImportParserTests::localTemplateMatchRemainsReviewable()
{
    // Public builds exercise local template fallback with a synthetic glyph;
    // personal classifier builds reuse the corresponding existing icon resource.
    // MentorRecorderDesktopLib always embeds the icons; without them this is a linking regression.
    QVERIFY2(QFile::exists(QStringLiteral(":/resources/icons/manifest.json")),
             "The host test target must link the existing mr_icons resource.");
    const LocalJobIcons localIcons;
    QVERIFY(localIcons.isValid());
    const QImage icon = templateIcon19();
    QVERIFY(!icon.isNull());
    QVERIFY(localIcons.save(19, icon));
    QImage image = cardScreenshot();
    {
        QPainter painter(&image);
        painter.drawImage(QRect(50, 110, 72, 72), icon);
    }
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, ocrTsvHeader() + card(100), {});
    QCOMPARE(rows.size(), 1);
    const QVariantMap row = rows[0].toMap();
    QCOMPARE(row.value(QStringLiteral("job_id")).toInt(), 19);
    QCOMPARE(row.value(QStringLiteral("job_candidate_id")).toInt(), 19);
    QVERIFY(!row.value(QStringLiteral("job_candidate_name")).toString().isEmpty());
    QVERIFY(row.value(QStringLiteral("icon_confidence")).toDouble() >= 0.82);
    QVERIFY(row.value(QStringLiteral("needs_review")).toBool());
    const QVariantMap rect = row.value(QStringLiteral("source_rect")).toMap();
    QVERIFY(rect.value(QStringLiteral("y")).toInt() >= 65);
    QVERIFY(rect.value(QStringLiteral("y")).toInt() <= 75);
    QVERIFY(rect.value(QStringLiteral("height")).toInt() >= 170);
}

void ScreenshotImportParserTests::differentGoldArtworkRemainsUnknown()
{
    QImage image = cardScreenshot();
    {
        QPainter painter(&image);
        // A solid rectangle is intentionally unlike a job glyph.
        painter.fillRect(QRect(50, 110, 72, 72), QColor(220, 185, 75));
    }
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, ocrTsvHeader() + card(100), {});
    QCOMPARE(rows.size(), 1);
    QVERIFY(rows[0].toMap().value(QStringLiteral("job_id")).isNull());
    // 已知输出低分时可以给出待核对候选，但不能变成可靠职业。
    // 无候选（包括未打包游戏图标的构建）保留未知，不强制制造建议。
    if (!rows[0].toMap().value(QStringLiteral("job_candidate_id")).isNull()) {
        QVERIFY(rows[0].toMap().value(QStringLiteral("needs_review")).toBool());
        QVERIFY(!rows[0].toMap().value(QStringLiteral("job_candidate_name")).toString().isEmpty());
    } else {
        QVERIFY(rows[0].toMap().value(QStringLiteral("job_candidate_name")).toString().isEmpty());
    }
    QVERIFY(rows[0].toMap().value(QStringLiteral("icon_runner_up_confidence")).toDouble()
            <= rows[0].toMap().value(QStringLiteral("icon_confidence")).toDouble());
    QVERIFY(hasWarning(rows[0].toMap(), QStringLiteral("职业图标")));
}

void ScreenshotImportParserTests::jobTemplatesExcludeBaseCraftingAndLimitedJobs()
{
    // MentorRecorderDesktopLib always embeds the icons; without them this is a linking regression.
    QVERIFY2(QFile::exists(QStringLiteral(":/resources/icons/manifest.json")),
             "The host test target must link the existing mr_icons resource.");
    const LocalJobIcons localIcons;
    QVERIFY(localIcons.isValid());
    QImage icon(56, 56, QImage::Format_ARGB32);
    icon.fill(Qt::transparent);
    {
        QPainter painter(&icon);
        painter.fillRect(QRect(5, 5, 8, 45), QColor(220, 185, 75));
        painter.fillRect(QRect(5, 5, 45, 8), QColor(220, 185, 75));
        painter.fillRect(QRect(20, 25, 30, 8), QColor(220, 185, 75));
        painter.fillRect(QRect(42, 25, 8, 25), QColor(220, 185, 75));
    }
    // 即使非导随职业的本地图标与截图完全一致，也不能进入候选排名。
    for (int excluded : {1, 8, 36, 43})
        QVERIFY(localIcons.save(excluded, icon));
    QImage image = cardScreenshot();
    {
        QPainter painter(&image);
        painter.drawImage(QRect(50, 110, 72, 72), icon);
    }
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, ocrTsvHeader() + card(100), {});
    QCOMPARE(rows.size(), 1);
    QSet<int> eligible;
    const QVariantList battleJobs = mr::JobCatalog().battleJobs();
    for (const QVariant &job : battleJobs)
        eligible.insert(job.toMap().value(QStringLiteral("job_id")).toInt());
    const QVariantMap row = rows[0].toMap();
    for (const QString &key : {QStringLiteral("job_id"), QStringLiteral("job_candidate_id"), QStringLiteral("icon_runner_up_id")}) {
        const int id = row.value(key).toInt();
        QVERIFY2(id == 0 || eligible.contains(id), qPrintable(key));
        QVERIFY(id != 1 && id != 8 && id != 36 && id != 43);
    }
}

void ScreenshotImportParserTests::missingLevelPrefixRequiresCardAndBlueIconAtTheTop()
{
    const QByteArray missingTitle = ocrTsvHeader()
        + word(1, 150, 100, 65, 20, QStringLiteral("v.55"))
        + word(1, 225, 98, 30, 25, QStringLiteral("(A)"), 40, 1, 2)
        + word(1, 270, 100, 200, 20, QStringLiteral("合成副本"), 96, 1, 3)
        + word(2, 150, 140, 260, 20, QStringLiteral("裁切正文"));
    QImage bounded = cardScreenshot();
    {
        QPainter painter(&bounded);
        painter.fillRect(QRect(225, 98, 30, 25), QColor(15, 180, 230));
    }
    const QVariantList rows = mr::ScreenshotImportParser::parse(bounded, missingTitle, {});
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("duty_level")).toInt(), 55);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("duty_name")).toString(), QStringLiteral("合成副本"));
    QVERIFY(rows[0].toMap().value(QStringLiteral("needs_review")).toBool());
    QVERIFY(hasWarning(rows[0].toMap(), QStringLiteral("副本等级标记未识别完整")));
    QVERIFY(rows[0].toMap().value(QStringLiteral("source_recorded_at")).toString().isEmpty());

    QImage noCard = screenshot();
    {
        QPainter painter(&noCard);
        painter.fillRect(QRect(225, 98, 30, 25), QColor(15, 180, 230));
    }
    QVERIFY(mr::ScreenshotImportParser::parse(noCard, missingTitle, {}).isEmpty());
    const QImage noBlue = cardScreenshot();
    QVERIFY(mr::ScreenshotImportParser::parse(noBlue, missingTitle, {}).isEmpty());

    // 正文即使有类似前缀和蓝色图形，远离卡片上沿也不能分裂出新记录。
    QImage bodyImage = cardScreenshot(250);
    {
        QPainter painter(&bodyImage);
        painter.fillRect(QRect(225, 228, 30, 25), QColor(15, 180, 230));
    }
    const QByteArray bodyPrefix = ocrTsvHeader()
        + word(1, 150, 100, 280, 20, QStringLiteral("Lv.55 合成副本"))
        + word(2, 150, 230, 65, 20, QStringLiteral("v.90"))
        + word(2, 225, 228, 30, 25, QStringLiteral("(A)"), 40, 1, 2)
        + word(2, 270, 230, 200, 20, QStringLiteral("正文版本"), 96, 1, 3);
    const QVariantList bodyRows = mr::ScreenshotImportParser::parse(bodyImage, bodyPrefix, {});
    QCOMPARE(bodyRows.size(), 1);
    QCOMPARE(bodyRows[0].toMap().value(QStringLiteral("duty_level")).toInt(), 55);
    QVERIFY(bodyRows[0].toMap().value(QStringLiteral("reflection_text")).toString().contains(QStringLiteral("v.90")));
}

void ScreenshotImportParserTests::dutyCandidatesRequireUniqueSameLevelChineseMatches()
{
    QVERIFY(QFile::exists(QStringLiteral(":/data/duties/cn.2026-09-04.json")));
    const auto parseTitle = [](const QString &name, int level, bool hasBlue = true, bool hasCard = true) {
        QImage image = hasCard ? cardScreenshot() : screenshot();
        if (hasBlue) {
            QPainter painter(&image);
            painter.fillRect(QRect(225, 98, 30, 25), QColor(15, 180, 230));
        }
        const QByteArray tsv = ocrTsvHeader()
            + word(1, 150, 100, 65, 20, QStringLiteral("Lv.%1").arg(level))
            + word(1, 225, 98, 30, 25, QStringLiteral("(A)"), 40, 1, 2)
            + word(1, 270, 100, 280, 20, name, 96, 1, 3)
            + word(2, 150, 140, 260, 20, QStringLiteral("天然要寒沙斯塔夏溶洞"));
        const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
        return rows.isEmpty() ? QVariantMap() : rows[0].toMap();
    };
    const QString canonical = QStringLiteral("天然要害沙斯塔夏溶洞");
    const QString misspelled = QStringLiteral("天然要寒沙斯塔夏溶洞");
    const QVariantMap unique = parseTitle(misspelled, 15);
    QCOMPARE(unique.value(QStringLiteral("duty_name")).toString(), canonical);
    QCOMPARE(unique.value(QStringLiteral("duty_candidate_name")).toString(), canonical);
    QCOMPARE(unique.value(QStringLiteral("ocr_duty_name")).toString(), misspelled);
    QVERIFY(unique.value(QStringLiteral("duty_candidate_pending")).toBool());
    QVERIFY(unique.value(QStringLiteral("needs_review")).toBool());
    QVERIFY(!unique.contains(QStringLiteral("content_id")));
    QVERIFY(!unique.contains(QStringLiteral("duty_category")));
    QVERIFY(hasWarning(unique, QStringLiteral("已按同等级副本预填可能的名称")));
    QCOMPARE(parseTitle(QStringLiteral("天然 要寒沙斯塔夏·溶同"), 15)
                 .value(QStringLiteral("duty_candidate_name")).toString(), canonical);

    const auto noCandidate = [&](const QString &name, int level, bool blue = true, bool surface = true) {
        const QVariantMap row = parseTitle(name, level, blue, surface);
        QVERIFY(!row.isEmpty());
        QVERIFY(row.value(QStringLiteral("duty_candidate_name")).toString().isEmpty());
        QVERIFY(!row.value(QStringLiteral("duty_candidate_pending")).toBool());
        // 无蓝图标时图标 OCR 文字仍按旧规则属于标题原文，不能被猜成目录事实。
        if (blue)
            QCOMPARE(row.value(QStringLiteral("duty_name")).toString(), name);
    };
    noCandidate(misspelled, 50); // 相似的逆转要害是 50 级，不能跨等级套用。
    noCandidate(QStringLiteral("天然要寒沙斯塔夏熔同"), 15); // 三个误字越界。
    noCandidate(QStringLiteral("伊弗利特歼某战"), 50); // 歼灭/歼殛两个同距候选。
    noCandidate(QStringLiteral("伊弗利特歼灭某"), 50); // 最近/次近仅差一个误字。
    noCandidate(QStringLiteral("泰坦歼某战"), 50); // 短文字不靠目录补齐。
    noCandidate(QStringLiteral("abcdefg"), 15); // 非中文 OCR 不近似改名。
    noCandidate(misspelled, 15, false);
    noCandidate(misspelled, 15, true, false);
    noCandidate(QStringLiteral("合成副本"), 15); // 正文内的相似副本字串不能改变标题。
}

void ScreenshotImportParserTests::mobileCardWithCloseFooterIsNotAWebRow()
{
    // 手机卡片即使正文为空、页脚日期紧接标题，也不按网页单行记录拆列。
    const QImage image = cardScreenshot(120);
    const QByteArray tsv = ocrTsvHeader()
        + word(1, 150, 100, 65, 20, QStringLiteral("Lv.50"))
        + word(1, 225, 100, 200, 20, QStringLiteral("合成副本"), 96, 1, 2)
        + word(2, 380, 150, 190, 15, QStringLiteral("2026-10-01 12:34:56"));
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("duty_name")).toString(), QStringLiteral("合成副本"));
    QCOMPARE(rows[0].toMap().value(QStringLiteral("source_recorded_at")).toString(), QStringLiteral("2026-10-01 12:34:56"));
    QVERIFY(rows[0].toMap().value(QStringLiteral("reflection_text")).toString().isEmpty());
    QVERIFY(mr::ScreenshotImportParser::rowFields(image, tsv).isEmpty());
}

void ScreenshotImportParserTests::mobileCardWithFooterRightUnderTheTitleIsNotAWebRow()
{
    // 手机卡片正文为空、页脚日期距标题不到一个等级字高：日期不与等级或副本名称同行，仍是卡片。
    const QImage image = cardScreenshot(100);
    const QByteArray tsv = ocrTsvHeader()
        + word(1, 150, 100, 65, 20, QStringLiteral("Lv.50"))
        + word(1, 225, 100, 200, 20, QStringLiteral("合成副本"), 96, 1, 2)
        + word(2, 380, 125, 190, 15, QStringLiteral("2026-10-01 12:34:56"));
    QVERIFY(mr::ScreenshotImportParser::rowFields(image, tsv).isEmpty());
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("duty_name")).toString(), QStringLiteral("合成副本"));
    QCOMPARE(rows[0].toMap().value(QStringLiteral("source_recorded_at")).toString(), QStringLiteral("2026-10-01 12:34:56"));
}

void ScreenshotImportParserTests::mobileBodyLineStartingWithLevelAndDateIsNotAWebRow()
{
    // 手机卡片正文恰好以「Lv.70 … 日期」开头：同一卡片底色内已有标题等级，这一行仍是正文。
    const QImage image = cardScreenshot();
    const QByteArray tsv = ocrTsvHeader()
        + word(1, 150, 100, 280, 20, QStringLiteral("Lv.50 合成副本"))
        + word(2, 150, 140, 65, 20, QStringLiteral("Lv.70"))
        + word(2, 225, 140, 60, 20, QStringLiteral("打完"), 96, 1, 2)
        + word(2, 300, 142, 105, 15, QStringLiteral("2024-09-01"), 96, 1, 3)
        + word(3, 150, 165, 260, 20, QStringLiteral("合成心得第二行"))
        + word(4, 380, 200, 190, 15, QStringLiteral("2026-10-01 12:34:56"));
    QVERIFY(mr::ScreenshotImportParser::rowFields(image, tsv).isEmpty());
    // 卡片标题不被并入一条「Lv.70」单行记录；远离卡片上沿的这一行也不另起一张假卡片，
    // 正文和时间仍归原卡片。
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 1);
    const QVariantMap row = rows[0].toMap();
    QCOMPARE(row.value(QStringLiteral("duty_level")).toInt(), 50);
    QCOMPARE(row.value(QStringLiteral("duty_name")).toString(), QStringLiteral("合成副本"));
    QCOMPARE(row.value(QStringLiteral("reflection_text")).toString(), QStringLiteral("Lv.70打完2024-09-01\n合成心得第二行"));
    QCOMPARE(row.value(QStringLiteral("source_recorded_at")).toString(), QStringLiteral("2026-10-01 12:34:56"));

    // 两张卡片的底色相连、中间看不到边框时，前一张卡片页脚时间之下的标题仍另起一张卡片。
    const QVariantList joined = mr::ScreenshotImportParser::parse(
        cardScreenshot(430), ocrTsvHeader() + card(100) + card(300, 10, QStringLiteral("2026-10-01 12:30:00")), {});
    QCOMPARE(joined.size(), 2);
    QCOMPARE(joined[0].toMap().value(QStringLiteral("source_recorded_at")).toString(), QStringLiteral("2026-10-01 12:34:56"));
    QCOMPARE(joined[1].toMap().value(QStringLiteral("duty_name")).toString(), QStringLiteral("合成副本"));
    QCOMPARE(joined[1].toMap().value(QStringLiteral("source_recorded_at")).toString(), QStringLiteral("2026-10-01 12:30:00"));
}

void ScreenshotImportParserTests::mobileWatermarkLookingLikeALevelIsNotText()
{
    // 卡片左侧水印被识别成「V8」这类等级字样时仍是图像证据，不能把两行正文并成一行。
    const QImage image = cardScreenshot();
    const QByteArray tsv = ocrTsvHeader() + card(100) + word(9, 40, 130, 60, 80, QStringLiteral("V8"), 60, 9);
    const QVariantList rows = mr::ScreenshotImportParser::parse(image, tsv, {});
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows[0].toMap().value(QStringLiteral("reflection_text")).toString(),
             QStringLiteral("合成心得第一行\n合成心得第二行"));
}

MR_DESKTOP_TEST_SUITE(ScreenshotImportParser)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    ScreenshotImportParserTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ScreenshotImportParserTests.moc"
