#pragma once

#include "desk_api_client.h"

#include <QHash>
#include <QJsonArray>
#include <QWidget>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QStandardItemModel;
class QTableView;

class RulePage : public QWidget
{
    Q_OBJECT
public:
    explicit RulePage(DeskApiClient *api, QWidget *parent = nullptr);
    void start();
    void runCrud();

private:
    void request(const QString &action, const QString &command, const QJsonObject &payload = {});
    void handleResult(QNetworkReply *reply, const DeskApiClient::Result &result);
    void log(const QString &action, const DeskApiClient::Result &result);
    QString testRuleId(const QJsonArray &rules) const;

    void renderRules(const QJsonArray &rules);
    void applyFilter(const QString &needle);
    void showDetail(int sourceRow);

    /// 按 id 生成每行唯一显示名，并对重名做兜底（追加 id / 行号）。
    void rebuildLabels();
    /// 列表、详情标题、搜索共用同一个显示名，避免三处不一致。
    QString labelFor(int sourceRow) const;

    DeskApiClient *m_api;

    QLineEdit *m_search;
    QLabel *m_count;
    QLabel *m_status;
    QTableView *m_ruleTable;
    QStandardItemModel *m_ruleModel;
    QJsonArray m_rules;      // 原始顺序：行号 -> 规则对象
    QHash<int, QString> m_labels;   // 原始下标 -> 唯一显示名（rebuildLabels 产出）

    QLabel *m_detailTitle;
    QLabel *m_detailCategory;
    QLabel *m_detailRisk;
    QLabel *m_detailSafe;
    QLabel *m_detailExplanation;
    QLabel *m_patternCount;
    QLabel *m_patternWarn;
    QTableView *m_patternTable;
    QStandardItemModel *m_patternModel;

    QCheckBox *m_debugToggle;
    QPlainTextEdit *m_output;

    QString m_ruleId;
};
