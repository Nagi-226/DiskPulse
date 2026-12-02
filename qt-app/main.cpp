#include "main_window.h"
#include "board_page.h"
#include "task_page.h"
#include "rule_page.h"
#include "theme.h"
#include <QApplication>
#include <QCommandLineParser>
#include <QDebug>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTimer>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    // ---------------- 单实例守卫 ----------------
    // 双击两次图标时，第二个进程直接退出并把已有窗口抬起来，而不是再起一个
    // MainWindow —— 之前第二个实例的 webd 绑不上固定端口会 exit(1)，它的请求
    // 全打到第一个实例的 sidecar 上，secret 不符 → 满屏 403「桌面通道未就绪」，
    // 用户看到的就是一个死壳窗口。
    //
    // 用 QLocalServer 而不是 QSharedMemory：需要"能通知旧实例抬窗"这个能力。
    // 不调 removeServer()：那会把正在运行的主实例的 socket 一起清掉。
    static const QString kInstanceKey = QStringLiteral("DiskPulse-Desktop-SingleInstance");
    QLocalSocket probe;
    probe.connectToServer(kInstanceKey);
    if (probe.waitForConnected(200)) {   // 200ms 足够，不能再长，否则正常启动也被拖慢
        probe.write("raise");
        probe.flush();
        probe.waitForBytesWritten(200);
        probe.disconnectFromServer();
        return 0;                        // 不建窗口，直接退
    }

    QLocalServer instanceGuard;
    if (!instanceGuard.listen(kInstanceKey)) {
        // 极少见：监听失败但又连不上旧实例。宁可让用户打开程序，也不要卡在"打不开"。
        qWarning("single instance guard failed: %s", qPrintable(instanceGuard.errorString()));
    }

    // 深色极光主题：一次性设到 QApplication，所有子控件继承。
    // 样式表内容来自 resources/theme.qrc 里的 diskpulse-dark.qss。
    app.setApplicationName("DiskPulse");
    app.setStyleSheet(Theme::stylesheet());
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/diskpulse.ico")));

    QCommandLineParser parser;
    parser.addHelpOption();
    QCommandLineOption scanAfter("scan-after", "Start scan after N ms", "ms", "0");
    QCommandLineOption cancelAfter("cancel-after", "Cancel scan after N ms", "ms", "0");
    QCommandLineOption killAfter("kill-after", "Kill sidecar after N ms", "ms", "0");
    QCommandLineOption drillAfter("drill-after", "Scan directory after N ms", "ms", "0");
    QCommandLineOption drillPath("drill-path", "Directory for drill-after", "path", "");
    QCommandLineOption grabAfter("grab-after", "Save screenshot and close after N ms", "ms", "0");
    QCommandLineOption grabPath("grab-path", "Screenshot path", "path", "qt-app/build/smoke.png");
    QCommandLineOption cleanupAfter("cleanup-after", "Open cleanup page after N ms", "ms", "0");
    QCommandLineOption cleanEmptyAfter("clean-empty-after", "Run empty cleanup after N ms", "ms", "0");
    QCommandLineOption undoAfter("undo-after", "Run missing undo after N ms", "ms", "0");
    QCommandLineOption csvAfter("csv-after", "Export CSV after N ms", "ms", "0");
    QCommandLineOption ruleAfter("rule-after", "Run rule test after N ms", "ms", "0");
    QCommandLineOption boardAfter("board-after", "Open board page after N ms", "ms", "0");
    QCommandLineOption boardConnectAfter("board-connect-after", "Connect board after N ms", "ms", "0");
    QCommandLineOption ruleCrudAfter("rule-crud-after", "Run rule CRUD after N ms", "ms", "0");
    QCommandLineOption taskAfter("task-after", "Run task after N ms", "ms", "0");
    QCommandLineOption taskIndex("task-index", "Task index: 0 large, 1 duplicates, 2 aging, 3 fragmentation", "index", "0");
    QCommandLineOption taskCancelAfter("task-cancel-after", "Cancel task after N ms", "ms", "0");
    // 之前这里没有盘符参数，触发任务时把盘符硬编码成 "X"（不存在的盘），
    // 于是 --task-after 这条自测链路永远只能验证错误态，拿不到真实数据。
    QCommandLineOption taskDrive("task-drive", "Drive letter for --task-after", "drive", "D");
    // 让"调试输出"勾选框也能被 CLI 勾上：QA 没有 UI 自动化手段，
    // 而验"中文化之后英文原文仍可见"只能靠这个复选框。
    // 自动化验证用安全网：把 cleanAccepted() 限制在该前缀下，免得为了取证删真实数据
    QCommandLineOption cleanScope("clean-scope",
        "Restrict cleanAccepted() to paths under this prefix (test only)", "path", "");
    // 自动化验证用：到点直接执行 cleanAccepted()，跳过二次确认框
    QCommandLineOption cleanAcceptedAfter("clean-accepted-after",
        "Run cleanup of accepted items (skip confirm) after N ms", "ms", "0");
    QCommandLineOption debugToggleAfter("debug-toggle-after",
        "Check the debug output box after N ms", "ms", "0");
    parser.addOptions({scanAfter, cancelAfter, killAfter, drillAfter, drillPath, grabAfter, grabPath,
        cleanupAfter, cleanEmptyAfter, undoAfter, csvAfter, ruleAfter, boardAfter, boardConnectAfter, ruleCrudAfter,
        taskAfter, taskIndex, taskCancelAfter, taskDrive, debugToggleAfter, cleanAcceptedAfter, cleanScope});
    parser.process(app);

    MainWindow window;
    window.resize(1200, 800);
    window.show();

    // 第二个实例通过本地套接字请求"抬窗"
    QObject::connect(&instanceGuard, &QLocalServer::newConnection, [&window, &instanceGuard] {
        while (QLocalSocket *sock = instanceGuard.nextPendingConnection()) {
            sock->deleteLater();
        }
        window.raise();
        window.activateWindow();
    });
    const int scanMs = parser.value(scanAfter).toInt();
    const int cancelMs = parser.value(cancelAfter).toInt();
    const int killMs = parser.value(killAfter).toInt();
    const int drillMs = parser.value(drillAfter).toInt();
    const int grabMs = parser.value(grabAfter).toInt();
    if (scanMs > 0) {
        QTimer::singleShot(scanMs, &window, &MainWindow::startScan);
    }
    if (cancelMs > 0) {
        QTimer::singleShot(cancelMs, &window, &MainWindow::cancelScan);
    }
    if (killMs > 0) {
        QTimer::singleShot(killMs, &window, [&window] { window.killSidecarForTest(); });
    }
    if (drillMs > 0) {
        QTimer::singleShot(drillMs, &window, [&window, path = parser.value(drillPath)] {
            window.scanDirectory(path);
        });
    }
    if (parser.value(cleanupAfter).toInt() > 0) {
        QTimer::singleShot(parser.value(cleanupAfter).toInt(), &window, &MainWindow::showCleanup);
    }
    if (parser.value(cleanEmptyAfter).toInt() > 0) {
        QTimer::singleShot(parser.value(cleanEmptyAfter).toInt(), &window, [&window] {
            window.cleanupPage()->cleanEmpty();
        });
    }
    if (parser.value(undoAfter).toInt() > 0) {
        QTimer::singleShot(parser.value(undoAfter).toInt(), &window, [&window] {
            window.cleanupPage()->undoMissing();
        });
    }
    if (parser.value(csvAfter).toInt() > 0) {
        QTimer::singleShot(parser.value(csvAfter).toInt(), &window, [&window] {
            window.cleanupPage()->exportCsv();
        });
    }
    if (parser.value(ruleAfter).toInt() > 0) {
        QTimer::singleShot(parser.value(ruleAfter).toInt(), &window, [&window] {
            window.showRules();
            window.rulePage()->start();
        });
    }
    if (parser.value(boardAfter).toInt() > 0) {
        QTimer::singleShot(parser.value(boardAfter).toInt(), &window, &MainWindow::showBoard);
    }
    if (parser.value(boardConnectAfter).toInt() > 0) {
        QTimer::singleShot(parser.value(boardConnectAfter).toInt(), &window, [&window] {
            window.boardPage()->connectBoard();
        });
    }
    if (parser.value(ruleCrudAfter).toInt() > 0) {
        QTimer::singleShot(parser.value(ruleCrudAfter).toInt(), &window, [&window] {
            window.showRules();
            window.rulePage()->runCrud();
        });
    }
    if (parser.value(taskAfter).toInt() > 0) {
        QTimer::singleShot(parser.value(taskAfter).toInt(), &window,
            [&window, index = parser.value(taskIndex).toInt(), drive = parser.value(taskDrive)] {
            window.showTask(index);
            window.taskPage(index)->setDrive(drive);
            window.taskPage(index)->start();
        });
    }
    if (parser.value(cleanAcceptedAfter).toInt() > 0) {
        window.cleanupPage()->setCleanScope(parser.value(cleanScope));
        QTimer::singleShot(parser.value(cleanAcceptedAfter).toInt(), &window, [&window] {
            window.cleanupPage()->cleanAccepted(true);
        });
    }
    if (parser.value(debugToggleAfter).toInt() > 0) {
        QTimer::singleShot(parser.value(debugToggleAfter).toInt(), &window,
            [&window, index = parser.value(taskIndex).toInt()] {
            window.taskPage(index)->setDebugOutputVisible(true);
        });
    }
    if (parser.value(taskCancelAfter).toInt() > 0) {
        QTimer::singleShot(parser.value(taskCancelAfter).toInt(), &window, [&window, index = parser.value(taskIndex).toInt()] {
            window.taskPage(index)->cancelTask();
        });
    }
    if (grabMs > 0) {
        QTimer::singleShot(grabMs, &window, [&window, path = parser.value(grabPath)] {
            window.grab().save(path);
            window.close();
        });
    }
    return app.exec();
}
