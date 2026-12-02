#pragma once

#include "desk_api_client.h"
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

class CleanupPage : public QWidget
{
    Q_OBJECT
public:
    explicit CleanupPage(DeskApiClient *api, QWidget *parent = nullptr);

    /// @brief 当前盘符（由 MainWindow 的盘符下拉同步）。默认 D。
    void setDrive(const QString &drive) { m_drive = drive; }
    /// @brief 仅允许清理该前缀下的项（测试用安全网）。空字符串 = 不限制。
    void setCleanScope(const QString &scope) { m_cleanScope = scope; }

protected:
    /// @brief 首次显示时才扫描。
    /// 原来在构造函数里就 preview()，X-1 把 preview 改成整盘扫描之后，
    /// 每次启动都会立刻吃掉几分钟磁盘 IO（还会和任务页抢盘）。
    void showEvent(QShowEvent *event) override;

public slots:
    // 注意：这四个槽名是 main.cpp 的 CLI 自测入口
    // （--cleanup-after / --clean-empty-after / --undo-after / --csv-after）驱动的，
    // 改名会直接断掉那四条自测链路。
    void preview();
    void cleanEmpty();
    /// @brief 执行清理：把当前 Accepted 项发给后端。
    /// @param skipConfirm 自动化验证时跳过二次确认框（CLI 用），默认不跳。
    void cleanAccepted(bool skipConfirm = false);
    void undoMissing();
    void exportCsv();

private:
    struct Row {
        QString path;
        QString risk;    // 原始值：low / medium / high
        QString status;  // 原始值：Accepted / Blocked / Protected
        quint64 bytes = 0;
    };
    void populate(const QJsonObject &payload);
    /// @brief 从表格（以及统计量）里摘掉后端确认"已删除"的行。
    /// 只认 status == "Success"；Skipped / Failed 必须留在表里 —— 那些路径仍在磁盘上，
    /// 静默抹掉会让用户以为已经清干净了（其中一部分是删除期被规则否决的，
    /// 下次预览还会出现，抹掉只会让"怎么又冒出来了"更难解释）。
    int removeSucceededRows(const QJsonObject &payload);
    void refreshFilter();
    void handleResult(QNetworkReply *reply, const DeskApiClient::Result &result);
    void updateEmptyState();

    DeskApiClient *m_api;
    QString m_drive = QStringLiteral("D");
    QString m_cleanScope;   // 空 = 不限制（生产行为）；非空仅测试用
    bool m_scanned = false;   // 扫描是否已返回（决定空态文案）
    int m_totalCandidates = 0;      // 截断前的条数（不等于表格行数）
    quint64 m_cleanableBytes = 0;   // 截断前、可执行删除的累计字节
    bool m_scanning = false;        // 扫描进行中（防重入）
    quint64 m_totalBytes = 0;       // 截断前的总字节
    bool m_truncated = false;       // 是否被 MAX_CANDIDATES 截断
    QList<Row> m_rows;
    QTableWidget *m_table;
    QLineEdit *m_search;
    QComboBox *m_riskFilter;
    QLabel *m_count;
    QLabel *m_status;
    QLabel *m_empty;
};
