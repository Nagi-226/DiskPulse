#pragma once

#include "types.h"
#include <QWidget>

class DriveRingWidget : public QWidget
{
    Q_OBJECT
public:
    explicit DriveRingWidget(QWidget *parent = nullptr);
    void setDrive(const DriveInfo &drive);

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    DriveInfo m_drive;
};
