#pragma once

#include "types.h"
#include <QWidget>

class TreemapWidget : public QWidget
{
    Q_OBJECT
public:
    explicit TreemapWidget(QWidget *parent = nullptr);
    void setItems(const QList<DirInfo> &items);

signals:
    void directoryActivated(const QString &path);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    struct RectItem {
        QRectF rect;
        DirInfo info;
    };
    void layoutItems(const QList<DirInfo> &items, const QRectF &rect, QList<RectItem> &output, int depth) const;

    QList<DirInfo> m_items;
    QList<RectItem> m_rects;
};
