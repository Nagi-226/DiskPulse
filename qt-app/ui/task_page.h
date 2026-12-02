#pragma once

#include "desk_api_client.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QWidget>

class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QStandardItemModel;
class QTableView;

class TaskPage : public QWidget
{
    Q_OBJECT
public:
    explicit TaskPage(DeskApiClient *api, const QString &title, const QString &command,
        const QJsonObject &payload, QWidget *parent = nullptr);
    // 这些方法名是 main.cpp 的 CLI 自测入口
    // （--task-after / --task-index / --task-cancel-after）驱动的，不要改名。
    void start();
    void cancelTask();
    void testRule();
    void setDrive(const QString &drive) { m_payload["drive"] = drive; }
    /// @brief 勾选/取消「调试输出」。走复选框自身的信号链（setChecked），
    ///        而不是直接 m_output->setVisible() —— 后者会绕开 toggled，验的就不是真实交互路径。
    void setDebugOutputVisible(bool visible);
    /// @brief sidecar 意外停止时由 MainWindow 调用。
    ///        任务若在跑，立刻判定失败，别让界面停在「运行中」等一个不会来的回包。
    void setServiceUnavailable();
    void handleEvent(const QString &kind, const QJsonObject &data);

signals:
    /// @brief 任务开始。MainWindow 用它挡住"事件断档 -> 自动重扫盘"这条与任务无关的路径。
    void taskStarted();
    /// @brief 任务结束（取消 / 失败 / 成功都算）。MainWindow 据此把底栏收回空闲态。
    void taskFinished();

private:
    void handleResult(QNetworkReply *reply, const DeskApiClient::Result &result);
    void setPill(const QString &text, const QString &variant);
    void setRunning(bool running);
    void clearResult();
    void renderPayload(const QJsonValue &payload);
    void renderFileEntries(const QJsonArray &files);
    void renderDuplicateGroups(const QJsonArray &groups);
    void renderAgingReport(const QJsonObject &report);
    void renderAgingBuckets(const QJsonArray &buckets);
    void renderFragmentationReport(const QJsonObject &report);
    void appendRow(const QString &name, const QString &size, const QString &note);
    void updateEmptyState();

    DeskApiClient *m_api;
    QString m_title;      // 中文标题（由 command 映射，main_window 传的是英文）
    QString m_command;
    QJsonObject m_payload;

    QLabel *m_pill = nullptr;
    QLabel *m_summary = nullptr;
    QLabel *m_empty = nullptr;
    QProgressBar *m_progress = nullptr;
    QTableView *m_table = nullptr;
    QStandardItemModel *m_model = nullptr;
    QPlainTextEdit *m_output = nullptr;
    QCheckBox *m_debugToggle = nullptr;
    QPushButton *m_startButton = nullptr;
    QPushButton *m_cancelButton = nullptr;
    bool m_running = false;
};
