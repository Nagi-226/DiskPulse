#include "sidecar_manager.h"

#include <QCoreApplication>
#include <QDir>
#include <QHostAddress>
#include <QRandomGenerator>
#include <QTcpServer>

SidecarManager::SidecarManager(QObject *parent)
    : QObject(parent), m_secret(generateSecret()), m_port(pickFreePort())
{
    m_restartTimer.setSingleShot(true);
    connect(&m_restartTimer, &QTimer::timeout, this, &SidecarManager::launch);
    connect(&m_process, &QProcess::started, this, [this] {
        m_restartAttempt = 0;
        emit processStarted();
    });
    connect(&m_process, &QProcess::finished, this, [this](int, QProcess::ExitStatus) {
        if (!m_intentionalStop) {
            m_restartAttempt = qMin(m_restartAttempt + 1, 5);
            const int delay = 1000 * (1 << (m_restartAttempt - 1));
            // 先发 stopped()：UI 需要知道"服务已经没了"，
            // 否则任务页会一直停在「运行中」等一个永远不会来的回包。
            // 原来 stopped() 只在 stop()（主动关闭）里发，意外死亡走的是 finished，
            // 所以界面对崩溃完全无感。
            emit stopped();
            emit restartScheduled(delay);
            m_restartTimer.start(delay);
        }
    });
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && !m_intentionalStop) {
            m_restartAttempt = qMin(m_restartAttempt + 1, 5);
            m_restartTimer.start(1000 * (1 << (m_restartAttempt - 1)));
        }
    });
}

SidecarManager::~SidecarManager()
{
    stop();
}

QByteArray SidecarManager::sessionToken() const
{
    return m_secret;
}

bool SidecarManager::isRunning() const
{
    return m_process.state() == QProcess::Running;
}

void SidecarManager::start()
{
    m_intentionalStop = false;
    launch();
}

void SidecarManager::stop()
{
    m_intentionalStop = true;
    m_restartTimer.stop();
    if (m_process.state() != QProcess::NotRunning) {
        m_process.kill();
        m_process.waitForFinished(3000);
    }
    emit stopped();
}

void SidecarManager::killForTest()
{
    if (isRunning()) {
        m_process.kill();
    }
}

void SidecarManager::launch()
{
    if (isRunning()) {
        return;
    }
    const QString root = QDir::cleanPath(QCoreApplication::applicationDirPath() + "/../..");
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("DISKPULSE_DESKTOP_SECRET", QString::fromLatin1(m_secret));
    m_process.setProcessEnvironment(environment);
    m_process.setWorkingDirectory(root);
    m_process.setProgram(root + "/src-tauri/target/release/diskpulse-webd.exe");
    // 端口策略：
    //   首次启动沿用构造函数里探好的端口 —— 那几个页面（清理/规则/板端）在构造期
    //   就已经发过请求了，client 的端口是那时候注入的，这里换掉会让它们打到空端口。
    //   重启时**必须换新端口**：崩溃的旧进程可能还没释放旧端口，新进程 bind 失败会
    //   exit(1)（bin/diskpulse-webd.rs），于是又一次 stopped() —— 实测两次 stopped
    //   正好间隔一个重启周期，就是这个原因。
    if (m_launchCount > 0) {
        m_port = pickFreePort();
        if (m_port == 0) {
            m_port = 19742;
        }
    }
    ++m_launchCount;
    ++m_generation;   // 新进程 = 新的事件序号空间
    m_process.setArguments({QString::number(m_port != 0 ? m_port : 19742)});
    m_process.setStandardOutputFile(root + "/qt-app/build/sidecar.log");
    m_process.setStandardErrorFile(root + "/qt-app/build/sidecar-error.log");
    // sidecar 是控制台程序，直接拉起会闪一个黑窗口。
    // CREATE_NO_WINDOW(0x08000000) 让它无窗口运行，日志仍走重定向。
    m_process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) {
        args->flags |= 0x08000000u;
    });
    m_process.start(QIODevice::ReadOnly);
}

quint16 SidecarManager::pickFreePort()
{
    // 固定 19742 时，只要还残留一个僵尸 webd，新 webd 就会绑不上端口直接
    // exit(1)（bin/diskpulse-webd.rs），新实例于是连到那个僵尸上、
    // secret 不符 → 全部 403「桌面通道未就绪」。换个空闲端口是唯一稳的办法。
    // webd 支持 argv[1] / DISKPULSE_WEB_PORT（bin/diskpulse-webd.rs:4-8）。
    QTcpServer probe;
    if (probe.listen(QHostAddress::LocalHost, 0)) {
        const quint16 port = probe.serverPort();
        probe.close();
        return port;
    }
    return 0;  // 探不到，调用方回退到默认端口
}

QByteArray SidecarManager::generateSecret() const
{
    const quint64 first = QRandomGenerator::system()->generate64();
    const quint64 second = QRandomGenerator::system()->generate64();
    QByteArray random;
    random.append(reinterpret_cast<const char *>(&first), sizeof(first));
    random.append(reinterpret_cast<const char *>(&second), sizeof(second));
    return random.toHex();
}
