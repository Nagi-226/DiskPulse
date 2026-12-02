#include "treemap_widget.h"

#include "theme.h"

#include <QMouseEvent>
#include <QPainter>
#include <QtMath>

TreemapWidget::TreemapWidget(QWidget *parent)
    : QWidget(parent)
{
    setMinimumSize(420, 280);
    setMouseTracking(true);
}

void TreemapWidget::setItems(const QList<DirInfo> &items)
{
    m_items = items;
    std::sort(m_items.begin(), m_items.end(), [](const DirInfo &a, const DirInfo &b) {
        return a.sizeBytes > b.sizeBytes;
    });
    if (m_items.size() > 20) {
        m_items = m_items.mid(0, 20);
    }
    m_rects.clear();
    if (!m_items.isEmpty()) {
        layoutItems(m_items, QRectF(rect()), m_rects, 0);
    }
    update();
}

void TreemapWidget::layoutItems(const QList<DirInfo> &items, const QRectF &rect,
    QList<RectItem> &output, int depth) const
{
    if (items.isEmpty() || rect.width() <= 1 || rect.height() <= 1 || depth > 32) {
        return;
    }
    if (items.size() == 1) {
        output.append({rect, items.first()});
        return;
    }

    double total = 0;
    for (const auto &item : items) {
        total += qMax<quint64>(item.sizeBytes, 1);
    }
    const double side = qMin(rect.width(), rect.height());
    int bestCount = 1;
    double bestRatio = std::numeric_limits<double>::max();
    for (int count = 1; count < items.size(); ++count) {
        double rowTotal = 0;
        double largest = 0;
        double smallest = std::numeric_limits<double>::max();
        for (int i = 0; i < count; ++i) {
            const double weight = qMax<quint64>(items[i].sizeBytes, 1);
            rowTotal += weight;
            largest = qMax(largest, weight);
            smallest = qMin(smallest, weight);
        }
        const double scale = side * side / (rowTotal * rowTotal);
        const double ratio = qMax(largest * scale, 1.0 / (smallest * scale));
        if (ratio <= bestRatio) {
            bestRatio = ratio;
            bestCount = count;
        } else {
            break;
        }
    }

    const auto row = items.mid(0, bestCount);
    const auto rest = items.mid(bestCount);
    double rowTotal = 0;
    for (const auto &item : row) {
        rowTotal += qMax<quint64>(item.sizeBytes, 1);
    }
    const double area = rect.width() * rect.height() * rowTotal / total;
    QPointF next = rect.topLeft();
    if (rect.width() >= rect.height()) {
        const double rowWidth = area / rect.height();
        double y = rect.y();
        for (const auto &item : row) {
            const double itemHeight = rect.height() * qMax<quint64>(item.sizeBytes, 1) / rowTotal;
            output.append({QRectF(next.x(), y, rowWidth, itemHeight), item});
            y += itemHeight;
        }
        layoutItems(rest, QRectF(rect.x() + rowWidth, rect.y(), rect.width() - rowWidth, rect.height()), output, depth + 1);
    } else {
        const double rowHeight = area / rect.width();
        double x = rect.x();
        for (const auto &item : row) {
            const double itemWidth = rect.width() * qMax<quint64>(item.sizeBytes, 1) / rowTotal;
            output.append({QRectF(x, next.y(), itemWidth, rowHeight), item});
            x += itemWidth;
        }
        layoutItems(rest, QRectF(rect.x(), rect.y() + rowHeight, rect.width(), rect.height() - rowHeight), output, depth + 1);
    }
}

void TreemapWidget::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.fillRect(rect(), Theme::Color::Surface);

    // 按面积排名取色，不随机：排名 1~4 用主色/次色系，其后统一中性色。
    // 随机彩块会让人以为是"分类"，其实这里只有大小之分。
    static const QColor palette[5] = {
        Theme::Color::Accent,              // #6366f1
        Theme::Color::AccentDeep,          // #4f46e5
        QColor(0x08, 0x91, 0xb2),          // 青·深
        QColor(0x0e, 0x74, 0x90),          // 青·更深
        QColor(0x33, 0x41, 0x55),          // 中性
    };

    m_rects.clear();
    // 内容区留 6px 内边距：块不贴卡片边缘，密集时也不闷
    const QRectF content = QRectF(rect()).adjusted(6, 6, -6, -6);
    if (!m_items.isEmpty()) {
        layoutItems(m_items, content, m_rects, 0);
    }

    painter.setFont(Theme::fontSmall());
    for (int i = 0; i < m_rects.size(); ++i) {
        const auto &item = m_rects[i];
        const QRectF box = item.rect.adjusted(1, 1, -1, -1);
        if (box.width() < 2 || box.height() < 2) {
            continue;
        }
        const QColor fill = palette[qMin(i, 4)];
        painter.setPen(Qt::NoPen);
        painter.setBrush(fill);
        painter.drawRoundedRect(box, 4, 4);

        // 极淡的内描边：大色块之间靠这道边分层，不然糊成一整片
        QColor edge = fill.lighter(135);
        edge.setAlpha(70);
        painter.setPen(QPen(edge, 1));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);

        // 只有块够大才写字：宁可不标，也不要叠字
        if (box.width() > 72 && box.height() > 28) {
            painter.setPen(QColor(0xf1, 0xf5, 0xf9));
            painter.drawText(box.adjusted(8, 5, -8, -5), Qt::AlignLeft | Qt::AlignTop, item.info.name);
        }
    }

    if (m_items.isEmpty()) {
        painter.setPen(Theme::Color::TextMuted);
        painter.setFont(Theme::fontBody());
        painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("扫描后显示目录占比"));
    }
}

void TreemapWidget::mouseReleaseEvent(QMouseEvent *event)
{
    for (const auto &item : m_rects) {
        if (item.rect.contains(event->position())) {
            emit directoryActivated(item.info.path);
            return;
        }
    }
}
