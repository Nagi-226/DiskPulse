#pragma once

#include <QProcess>
#include <QProcessEnvironment>
#include <QTimer>

class SidecarManager : public QObject
{
    Q_OBJECT
public:
    explicit SidecarManager(QObject *parent = nullptr);
    ~SidecarManager() override;

    QByteArray sessionToken() const;
    /// @brief 本次启动实际使用的 webd 端口（launch() 里探到的空闲端口）。
    ///        探不到时为 0，调用方应回退到默认值。
    quint16 port() const { return m_port; }
    /// @brief 每 launch 一次递增。客户端据此判断"是不是换了一个新进程"，
    ///        从而重置事件游标（新进程的事件序号从 1 重新开始）。
    int generation() const { return m_generation; }
    bool isRunning() const;
    void start();
    void stop();
    void killForTest();

signals:
    void processStarted();
    void restartScheduled(int delayMs);
    void stopped();

private:
    void launch();
    QByteArray generateSecret() const;
    static quint16 pickFreePort();

    QProcess m_process;
    QByteArray m_secret;
    quint16 m_port = 0;
    int m_generation = 0;
    int m_launchCount = 0;
    QTimer m_restartTimer;
    bool m_intentionalStop = false;
    int m_restartAttempt = 0;
};
