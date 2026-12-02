#pragma once

#include "desk_api_client.h"
#include <QWidget>

class QComboBox;
class QLabel;
class QProgressBar;
class QTableWidget;
class QTimer;

class BoardPage : public QWidget
{
    Q_OBJECT
public:
    explicit BoardPage(DeskApiClient *api, QWidget *parent = nullptr);

public slots:
    void listPorts();
    void connectBoard();
    void disconnectBoard();

protected:
    void showEvent(QShowEvent *event) override;

private:
    void requestStatus();
    void renderStatus(const QJsonObject &status);
    void handleResult(QNetworkReply *reply, const DeskApiClient::Result &result);
    void setPill(const QString &text, const QString &variant);
    static QString bytes(quint64 value);

    DeskApiClient *m_api;
    QComboBox *m_ports;
    QLabel *m_status;      // 顶部连接pill：绿=已连、红=断开
    QLabel *m_heapLabel;
    QLabel *m_heapNote;
    QLabel *m_psramLabel;
    QLabel *m_psramNote;
    QLabel *m_heapPct;
    QLabel *m_psramPct;
    QProgressBar *m_heapBar;
    QProgressBar *m_psramBar;
    QTableWidget *m_flash;
    QTableWidget *m_tasks;
    QLabel *m_taskCount;
    QLabel *m_flashNote;
    QLabel *m_fileCard;    // 底部小卡：SD / 文件
    QLabel *m_portCard;    // 底部小卡：串口
    QTimer *m_timer;
    bool m_connected = false;
    bool m_statusInFlight = false;
    int m_portRetries = 0;   // 枚举端口的重试次数（sidecar 可能还没起来）
};
