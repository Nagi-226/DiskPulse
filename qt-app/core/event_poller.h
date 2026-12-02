#pragma once

#include "desk_api_client.h"

class EventPoller : public QObject
{
    Q_OBJECT
public:
    explicit EventPoller(DeskApiClient *client, QObject *parent = nullptr);
    quint64 since() const;
    void setBusy(bool busy);
    /// @brief 重置事件游标。sidecar 是**新进程**时序号空间会从 1 重来，
    ///        旧的 m_since 会让 `since=8` 永远匹配不到任何事件（实测 events 恒 0）。
    ///        同时抬高代次，丢弃旧进程那条还在飞的 poll 回包（否则它会把 m_since 写回旧值）。
    void resetCursor();

public slots:
    void start();
    void stop();

signals:
    void eventReceived(const QString &kind, const QJsonObject &data);
    void gapDetected(quint64 expected, quint64 actual);
    void pollError(const QString &error);

private:
    void poll();

    DeskApiClient *m_client;
    QTimer m_timer;
    quint64 m_since = 0;
    int m_emptyCount = 0;
    int m_interval = 1000;
    bool m_busy = false;
    bool m_running = false;
    bool m_inFlight = false;
    /// 游标代次：resetCursor() 递增；poll 回包若跨代则整包丢弃
    int m_cursorGeneration = 0;
};
