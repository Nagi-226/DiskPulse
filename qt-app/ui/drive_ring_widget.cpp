#include "drive_ring_widget.h"

#include "theme.h"

#include <QPainter>

DriveRingWidget::DriveRingWidget(QWidget *parent)
    : QWidget(parent)
{
    setMinimumSize(200, 200);
}

void DriveRingWidget::setDrive(const DriveInfo &drive)
{
    m_drive = drive;
    update();
}

void DriveRingWidget::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    // 背景与卡片同色，避免在 Card 里出现一块更深/更浅的方形
    painter.fillRect(rect(), Theme::Color::Surface);

    // 关键：按短边取正方形再居中。
    // 直接用 rect() 画弧会在宽高不等时得到一个椭圆 —— 卡片一拉高圆环就"被压扁"。
    const int side = qMin(width(), height()) - 28;
    const qreal x = (width() - side) / 2.0;
    const qreal y = (height() - side) / 2.0;
    const QRectF ringRect(x, y, side, side);
    const qreal stroke = qMax(12.0, side * 0.105);

    // 轨道：用边框色，比背景亮一档即可，不抢戏
    painter.setPen(QPen(Theme::Color::Border, stroke, Qt::SolidLine, Qt::RoundCap));
    painter.drawArc(ringRect, 0, 360 * 16);

    if (m_drive.totalBytes <= 0) {
        painter.setPen(Theme::Color::TextSecondary);
        painter.setFont(Theme::fontBody());
        painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("未加载磁盘"));
        return;
    }

    const double used = double(m_drive.usedBytes) / double(m_drive.totalBytes);

    // 已用弧：主色靛蓝，顺时针从 12 点起（与 Windows 磁盘属性一致）
    painter.setPen(QPen(Theme::Color::Accent, stroke, Qt::SolidLine, Qt::RoundCap));
    painter.drawArc(ringRect, 90 * 16, -int(360 * 16 * used));

    // 中心三行：盘符 / 百分比 / 余量 —— 层级靠字号与颜色区分，不靠加粗
    const int cy = int(ringRect.center().y());
    const int w = width();

    painter.setPen(Theme::Color::TextMuted);
    painter.setFont(Theme::fontTiny());
    painter.drawText(QRect(0, cy - 44, w, 18), Qt::AlignCenter, m_drive.drive);

    painter.setPen(Theme::Color::TextPrimary);
    painter.setFont(Theme::fontMonoLarge());
    painter.drawText(QRect(0, cy - 24, w, 32), Qt::AlignCenter,
                     QStringLiteral("%1%").arg(QString::number(used * 100.0, 'f', 0)));

    painter.setPen(Theme::Color::TextSecondary);
    painter.setFont(Theme::fontTiny());
    painter.drawText(QRect(0, cy + 12, w, 18), Qt::AlignCenter,
                     QStringLiteral("%1 GiB 可用")
                         .arg(QString::number(double(m_drive.freeBytes) / 1073741824.0, 'f', 1)));
}
