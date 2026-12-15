#pragma once

#include <QPainter>

namespace mrtest {

/** @brief 创建不含真实用户正文的 TSV；block 用于模拟 sparse OCR 把同一行切成多块。 */
inline QByteArray word(int line, int left, int top, int width, int height, const QString &text,
                double confidence = 96, int block = 1, int position = 1)
{
    return QByteArray("5\t1\t") + QByteArray::number(block) + "\t1\t"
        + QByteArray::number(line) + '\t' + QByteArray::number(position) + '\t'
        + QByteArray::number(left) + '\t' + QByteArray::number(top) + '\t'
        + QByteArray::number(width) + '\t' + QByteArray::number(height) + '\t'
        + QByteArray::number(confidence) + '\t' + text.toUtf8() + '\n';
}

/**
 * @brief dlog 网页记录列表的合成画面：白底上的深绿圆角行，行可以伸出截图右缘。
 * antialiased 时另画一圈浅绿阴影，圆角混色与真实页面一样会通过金色笔画判定。
 */
inline QImage webPage(int width, int height, const QList<QRect> &rows, bool antialiased = false)
{
    QImage image(width, height, QImage::Format_ARGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, antialiased);
    painter.setPen(Qt::NoPen);
    if (antialiased) {
        painter.setBrush(QColor(215, 228, 208));
        for (const QRect &row : rows)
            painter.drawRoundedRect(QRectF(row).adjusted(-2.5, -2.5, 2.5, 2.5), 16, 16);
    }
    painter.setBrush(QColor(45, 69, 38));
    for (const QRect &row : rows)
        painter.drawRoundedRect(row, 14, 14);
    return image;
}

} // namespace mrtest
