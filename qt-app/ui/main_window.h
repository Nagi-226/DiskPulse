#pragma once

#include "desk_api_client.h"
#include "event_poller.h"
#include "sidecar_manager.h"
#include "types.h"
#include "cleanup_page.h"
#include "rule_page.h"
#include <QMainWindow>
#include <QStackedWidget>

class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class DriveRingWidget;
class TreemapWidget;
class DirectoryTablePage;
class CleanupPage;
class QStackedWidget;
class TaskPage;
class BoardPage;

class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;
    void killSidecarForTest() { m_sidecar.killForTest(); }
    void showCleanup() { m_pages->setCurrentIndex(1); }
    void showRules() { m_pages->setCurrentIndex(6); }
    CleanupPage *cleanupPage() const { return m_cleanupPage; }
    RulePage *rulePage() const { return m_rulePage; }
    BoardPage *boardPage() const { return m_boardPage; }
    TaskPage *taskPage(int index) const { return m_taskPages.at(index); }
    void showTask(int index) { m_pages->setCurrentIndex(index + 2); }
    void showBoard() { m_pages->setCurrentIndex(7); }

protected:
    void closeEvent(QCloseEvent *event) override;

public slots:
    void waitForHealth();
    void loadDrives();
    void loadDriveMeta();
    void startScan();
    void scanDirectory(const QString &path);
    void cancelScan();
    void setBusy(bool busy);
    void handleResult(QNetworkReply *reply, const DeskApiClient::Result &result);

private:
    SidecarManager m_sidecar;
    DeskApiClient m_api;
    EventPoller *m_poller;
    bool m_ready = false;
    bool m_busy = false;
    bool m_taskActive = false;
    bool m_serviceInterrupted = false;  // 服务刚崩过：恢复后要提示"任务需重试"
    int m_lastSidecarGeneration = -1;   // 记录已同步过的 sidecar 代次（变化即重置事件游标）  // 任务页正在跑：期间底栏归任务页，不被盘扫描抢占
    QString m_currentDrive;
    QList<DirInfo> m_items;

    QComboBox *m_driveCombo;
    QPushButton *m_scanButton;
    QPushButton *m_cancelButton;
    QPushButton *m_restartTestButton;
    QLabel *m_status;
    QProgressBar *m_progress;

    // 总览页顶部三张指标卡
    QLabel *m_metricUsed = nullptr;
    QLabel *m_metricUsedNote = nullptr;
    QLabel *m_metricFree = nullptr;
    QLabel *m_metricFreeNote = nullptr;
    QLabel *m_metricUsage = nullptr;
    QLabel *m_metricUsageNote = nullptr;

    DriveRingWidget *m_ring;
    TreemapWidget *m_treemap;
    DirectoryTablePage *m_tablePage;
    QStackedWidget *m_pages;
    CleanupPage *m_cleanupPage;
    RulePage *m_rulePage;
    BoardPage *m_boardPage;
    QList<TaskPage *> m_taskPages;
};
