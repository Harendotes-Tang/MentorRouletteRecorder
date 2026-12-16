// What the screenshot parser's suites share: blank and card screenshots with their OCR words, a
// web row's first words, a job-icon template folder of the test's own, and the web page's delete
// button. Everything is in an anonymous namespace: each suite gets its own copy.
#pragma once

#include "JobIconClassifier.h"
#include "OcrStubSupport.h"
#include "ScopedEnvironmentVariable.h"
#include "ScreenshotLayoutSupport.h"

#include <QByteArray>
#include <QColor>
#include <QDir>
#include <QImage>
#include <QPainter>
#include <QPen>
#include <QRect>
#include <QString>
#include <QTemporaryDir>
#include <QVariantMap>

#include <algorithm>

namespace {

using mrtest::ocrTsvHeader;
using mrtest::webPage;
using mrtest::word;

QImage screenshot(int height = 800)
{
    QImage image(600, height, QImage::Format_ARGB32);
    image.fill(Qt::white);
    return image;
}

QByteArray card(int top, int line = 1, const QString &time = QStringLiteral("2026-10-01 12:34:56"))
{
    return word(line, 150, top, 280, 20, QStringLiteral("Lv.50 合成副本"))
        + word(line + 1, 150, top + 40, 260, 20, QStringLiteral("合成心得第一行"))
        + word(line + 2, 150, top + 65, 260, 20, QStringLiteral("合成心得第二行"))
        + word(line + 3, 380, top + 100, 190, 15, time);
}

/** @brief 1845 宽网页的一条单行记录（行 2..1830 × top..top+91），返回等级、副本、日期与时间单词。 */
QByteArray rowHead(int top, const QString &level, int block)
{
    return word(1, 140, top + 40, 44, 15, level, 92, block)
        + word(1, 281, top + 37, 188, 20, QStringLiteral("山中战线泽梅尔要塞"), 93, block + 1)
        + word(1, 500, top + 39, 103, 15, QStringLiteral("2024-09-11"), 91, block + 2)
        + word(1, 613, top + 39, 76, 15, QStringLiteral("19:54:56"), 90, block + 3);
}

/**
 * @brief 一个只属于本测试的 LOCALAPPDATA，其中 MentorRecorder/icons/jobs 是解析器读取本地职业图标模板的空文件夹；
 * 析构时恢复原来的 LOCALAPPDATA。
 */
class LocalJobIcons
{
public:
    bool isValid() const { return m_ready; }
    bool save(int jobId, const QImage &icon) const
    {
        return icon.save(m_jobs.filePath(QStringLiteral("%1.png").arg(jobId)));
    }

private:
    QTemporaryDir m_directory;
    mrtest::ScopedEnvironmentVariable m_localAppData{"LOCALAPPDATA", m_directory.path().toUtf8()};
    QDir m_jobs{m_directory.filePath(QStringLiteral("MentorRecorder/icons/jobs"))};
    bool m_ready = m_directory.isValid() && QDir().mkpath(m_jobs.path());
};

/** @brief 本地模板里的 19 号职业图标：合成金色字形；构建带分类器时改用已打包的同号图标。 */
QImage templateIcon19()
{
    if (mr::JobIconClassifier().isAvailable())
        return QImage(QStringLiteral(":/resources/icons/jobs/19.png"));
    QImage icon(56, 56, QImage::Format_ARGB32);
    icon.fill(Qt::transparent);
    QPainter painter(&icon);
    painter.fillRect(QRect(8, 8, 8, 40), QColor(220, 185, 75));
    painter.fillRect(QRect(8, 40, 40, 8), QColor(220, 185, 75));
    painter.fillRect(QRect(40, 20, 8, 28), QColor(220, 185, 75));
    painter.fillRect(QRect(24, 8, 8, 12), QColor(220, 185, 75));
    painter.end();
    return icon;
}

bool hasWarning(const QVariantMap &row, const QString &part)
{
    return std::ranges::any_of(row.value(QStringLiteral("warnings")).toStringList(),
                               [&part](const QString &warning) { return warning.contains(part); });
}

/** @brief 网页删除按钮：两条白色细对角线，与样例截图一样只有笔画中心是纯白。 */
void paintDeleteMark(QImage &image, QRect box, double pen = 1.6)
{
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor(235, 240, 235), pen));
    painter.drawLine(box.topLeft(), box.bottomRight());
    painter.drawLine(box.bottomLeft(), box.topRight());
}

} // namespace
