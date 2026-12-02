#include "rule_page.h"

#include "theme.h"

#include <QCheckBox>
#include <QFrame>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStandardItemModel>
#include <QStringList>
#include <QStyle>
#include <QTableView>
#include <QVBoxLayout>
#include <algorithm>

namespace {

// category（snake_case）→ 中文。**只用于详情里的「类别：」副标题和搜索词**，
// 不再当标题用 —— 多条规则共用一个 category，拿它当标题会出现多行同名（见 ruleLabel）。
QString categoryLabel(const QString &category)
{
    static const QHash<QString, QString> map = {
        {QStringLiteral("temporary_files"),    QStringLiteral("临时文件")},
        {QStringLiteral("browser_cache"),      QStringLiteral("浏览器缓存")},
        {QStringLiteral("gpu_cache"),          QStringLiteral("显卡着色器缓存")},
        {QStringLiteral("developer_cache"),    QStringLiteral("开发者缓存")},
        {QStringLiteral("windows_cache"),      QStringLiteral("系统缓存")},
        {QStringLiteral("recycle_bin"),        QStringLiteral("回收站")},
        {QStringLiteral("build_output"),       QStringLiteral("构建产物")},
        {QStringLiteral("dependency_cache"),   QStringLiteral("依赖缓存")},
        {QStringLiteral("downloads"),          QStringLiteral("下载目录")},
        {QStringLiteral("log_files"),          QStringLiteral("日志文件")},
        {QStringLiteral("windows_components"), QStringLiteral("系统组件")},
        {QStringLiteral("system_installer"),   QStringLiteral("系统安装包缓存")},
        {QStringLiteral("system_critical"),    QStringLiteral("系统核心目录")},
        {QStringLiteral("installed_applications"), QStringLiteral("已安装程序")},
        {QStringLiteral("chat_user_data"),     QStringLiteral("聊天记录")},
        {QStringLiteral("user_config"),        QStringLiteral("用户配置")},
    };
    return map.value(category, category);
}

// 规则没有 name 字段，category 会被多条规则共用（developer_cache 就有 4 条，
// build_output / dependency_cache 同样有 file-category-* 与内置规则重叠的风险），
// 直接拿 category 当标题会让多行看起来一模一样，用户没法区分"这条到底管不管我那个目录"。
// 所以标题按 id 给每一条独立的中文名；id 翻不到就原样显示 id
// （英文总比重复的分类名有用 —— 至少能区分是哪一条）。
QString ruleLabel(const QJsonObject &rule)
{
    static const QHash<QString, QString> map = {
        {QStringLiteral("temp-files"),             QStringLiteral("临时文件")},
        {QStringLiteral("browser-cache"),          QStringLiteral("浏览器缓存")},
        {QStringLiteral("nvidia-dx-cache"),        QStringLiteral("显卡着色器缓存")},
        {QStringLiteral("npm-cache"),              QStringLiteral("npm 缓存")},
        {QStringLiteral("pip-cache"),              QStringLiteral("pip 缓存")},
        {QStringLiteral("cargo-cache"),            QStringLiteral("cargo 缓存")},
        {QStringLiteral("delivery-optimization"),  QStringLiteral("传递优化缓存")},
        {QStringLiteral("recycle-bin"),            QStringLiteral("回收站")},
        {QStringLiteral("file-category-dev-cache"), QStringLiteral("通用开发缓存")},
        {QStringLiteral("file-category-build"),    QStringLiteral("构建产物")},
        {QStringLiteral("file-category-dependency"), QStringLiteral("依赖目录")},
        {QStringLiteral("downloads-old"),          QStringLiteral("下载目录")},
        {QStringLiteral("large-logs"),             QStringLiteral("日志文件")},
        {QStringLiteral("winsxs"),                 QStringLiteral("组件存储 WinSxS")},
        {QStringLiteral("windows-installer"),      QStringLiteral("安装包数据库")},
        {QStringLiteral("windows-system"),         QStringLiteral("系统核心目录")},
        {QStringLiteral("program-files"),          QStringLiteral("已安装程序")},
        {QStringLiteral("wechat-qq-data"),         QStringLiteral("聊天记录")},
        {QStringLiteral("appdata-config"),         QStringLiteral("用户配置")},
    };
    const QString id = rule.value("id").toString();
    const QString label = map.value(id);
    if (!label.isEmpty()) {
        return label;
    }
    if (!id.isEmpty()) {
        return id;   // 未登记的新规则：显示 id 本身，保证"每行可区分"
    }
    // 连 id 都没有（异常载荷）：退回分类名，再退回占位符，至少不留空标题。
    const QString category = categoryLabel(rule.value("category").toString());
    return category.isEmpty() ? QStringLiteral("(未命名规则)") : category;
}

int riskRank(const QString &risk)
{
    if (risk == QStringLiteral("high")) return 3;
    if (risk == QStringLiteral("medium")) return 2;
    return 1;
}

QString riskLabel(const QString &risk)
{
    if (risk == QStringLiteral("high")) return QStringLiteral("高");
    if (risk == QStringLiteral("medium")) return QStringLiteral("中");
    return QStringLiteral("低");
}

QColor riskColor(const QString &risk)
{
    if (risk == QStringLiteral("high")) return Theme::Color::Danger;
    if (risk == QStringLiteral("medium")) return Theme::Color::Warning;
    return Theme::Color::Success;
}

QStringList patternsOf(const QJsonObject &rule)
{
    QStringList out;
    for (const auto &value : rule.value("patterns").toArray()) {
        const QString pattern = value.toString();
        if (!pattern.isEmpty()) {
            out.append(pattern);
        }
    }
    return out;
}

}  // namespace

RulePage::RulePage(DeskApiClient *api, QWidget *parent)
    : QWidget(parent), m_api(api)
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(Theme::Spacing::L, Theme::Spacing::L, Theme::Spacing::L, Theme::Spacing::L);
    root->setSpacing(Theme::Spacing::M);

    // ---------------- 顶部：标题 + 计数 + 搜索 + 操作 ----------------
    auto *header = new QHBoxLayout;
    header->setSpacing(Theme::Spacing::S);

    auto *dot = new QLabel(QStringLiteral("\u25CF"));
    dot->setStyleSheet(QStringLiteral("color:%1;font-size:9px;").arg(Theme::Color::Accent.name()));
    auto *title = new QLabel(QStringLiteral("规则"));
    title->setObjectName(QStringLiteral("AppTitle"));
    m_count = new QLabel(QStringLiteral("--"));
    m_count->setObjectName(QStringLiteral("Muted"));

    m_search = new QLineEdit;
    m_search->setPlaceholderText(QStringLiteral("搜索规则名、类别或匹配串…"));
    m_search->setClearButtonEnabled(true);
    m_search->setFixedWidth(220);

    auto *reloadButton = new QPushButton(QStringLiteral("重新加载"));
    reloadButton->setProperty("variant", "default");
    auto *crudButton = new QPushButton(QStringLiteral("CRUD 自检"));
    crudButton->setProperty("variant", "ghost");
    crudButton->setToolTip(QStringLiteral("创建→读取→覆盖→测试→删除 ZZ_TEST_QT_RULE，验证规则增删改链路"));

    m_debugToggle = new QCheckBox(QStringLiteral("调试输出"));

    header->addWidget(dot);
    header->addWidget(title);
    header->addWidget(m_count);
    header->addStretch();
    header->addWidget(m_search);
    header->addWidget(reloadButton);
    header->addWidget(crudButton);
    header->addWidget(m_debugToggle);
    root->addLayout(header);

    // ---------------- 主体：左列表 / 右详情 ----------------
    auto *body = new QHBoxLayout;
    body->setSpacing(Theme::Spacing::M);

    auto *leftCard = new QFrame;
    leftCard->setObjectName(QStringLiteral("Card"));
    leftCard->setFixedWidth(392);
    auto *leftLayout = new QVBoxLayout(leftCard);
    leftLayout->setContentsMargins(Theme::Spacing::M, Theme::Spacing::S, Theme::Spacing::M, Theme::Spacing::M);
    leftLayout->setSpacing(Theme::Spacing::S);

    auto *listTitle = new QLabel(QStringLiteral("规则列表"));
    listTitle->setObjectName(QStringLiteral("Section"));
    leftLayout->addWidget(listTitle);

    m_ruleModel = new QStandardItemModel(0, 4, this);
    // 第一列现在显示"规则名"（按 id 唯一），不是分类 —— 分类已降级到详情里的副标题。
    m_ruleModel->setHorizontalHeaderLabels({QStringLiteral("规则"), QStringLiteral("风险"),
                                            QStringLiteral("可删"), QStringLiteral("模式")});
    m_ruleTable = new QTableView;
    m_ruleTable->setModel(m_ruleModel);
    m_ruleTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_ruleTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_ruleTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_ruleTable->setAlternatingRowColors(true);
    m_ruleTable->setShowGrid(false);
    m_ruleTable->setFrameShape(QFrame::NoFrame);
    m_ruleTable->verticalHeader()->setVisible(false);
    m_ruleTable->verticalHeader()->setDefaultSectionSize(Theme::Metrics::TableRowHeight);
    m_ruleTable->horizontalHeader()->setStretchLastSection(false);
    m_ruleTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int c = 1; c <= 3; ++c) {
        m_ruleTable->horizontalHeader()->setSectionResizeMode(c, QHeaderView::Fixed);
    }
    m_ruleTable->horizontalHeader()->resizeSection(1, 52);
    m_ruleTable->horizontalHeader()->resizeSection(2, 52);
    m_ruleTable->horizontalHeader()->resizeSection(3, 52);
    m_ruleTable->horizontalHeader()->setFont(Theme::fontTableHeader());
    m_ruleTable->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    leftLayout->addWidget(m_ruleTable, 1);
    body->addWidget(leftCard, 0);

    auto *rightCard = new QFrame;
    rightCard->setObjectName(QStringLiteral("Card"));
    auto *rightLayout = new QVBoxLayout(rightCard);
    rightLayout->setContentsMargins(Theme::Spacing::M, Theme::Spacing::S, Theme::Spacing::M, Theme::Spacing::M);
    rightLayout->setSpacing(Theme::Spacing::S);

    auto *detailHead = new QHBoxLayout;
    detailHead->setSpacing(Theme::Spacing::S);
    m_detailTitle = new QLabel(QStringLiteral("选择左侧规则"));
    m_detailTitle->setObjectName(QStringLiteral("Section"));
    m_detailRisk = new QLabel;
    m_detailSafe = new QLabel;
    detailHead->addWidget(m_detailTitle);
    detailHead->addWidget(m_detailRisk);
    detailHead->addWidget(m_detailSafe);
    detailHead->addStretch();
    rightLayout->addLayout(detailHead);

    // 分类不再冒充标题，降级成这一行灰字：分组信息不丢，也不会被误读成"规则名"。
    m_detailCategory = new QLabel;
    m_detailCategory->setObjectName(QStringLiteral("Subtle"));
    rightLayout->addWidget(m_detailCategory);

    m_detailExplanation = new QLabel;
    m_detailExplanation->setObjectName(QStringLiteral("Muted"));
    m_detailExplanation->setWordWrap(true);
    rightLayout->addWidget(m_detailExplanation);

    auto *patternHead = new QHBoxLayout;
    patternHead->setSpacing(Theme::Spacing::S);
    auto *patternTitle = new QLabel(QStringLiteral("匹配模式"));
    patternTitle->setObjectName(QStringLiteral("MetricLabel"));
    m_patternCount = new QLabel(QStringLiteral("--"));
    m_patternCount->setObjectName(QStringLiteral("Subtle"));
    patternHead->addWidget(patternTitle);
    patternHead->addWidget(m_patternCount);
    patternHead->addStretch();
    rightLayout->addLayout(patternHead);

    m_patternWarn = new QLabel;
    m_patternWarn->setObjectName(QStringLiteral("MetricWarn"));
    m_patternWarn->setWordWrap(true);
    m_patternWarn->setVisible(false);
    rightLayout->addWidget(m_patternWarn);

    m_patternModel = new QStandardItemModel(0, 1, this);
    m_patternModel->setHorizontalHeaderLabels({QStringLiteral("模式")});
    m_patternTable = new QTableView;
    m_patternTable->setModel(m_patternModel);
    m_patternTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_patternTable->setSelectionMode(QAbstractItemView::NoSelection);
    m_patternTable->setAlternatingRowColors(true);
    m_patternTable->setShowGrid(false);
    m_patternTable->setFrameShape(QFrame::NoFrame);
    m_patternTable->verticalHeader()->setVisible(false);
    m_patternTable->verticalHeader()->setDefaultSectionSize(24);
    m_patternTable->horizontalHeader()->setVisible(false);
    m_patternTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_patternTable->setFont(Theme::fontMono());
    rightLayout->addWidget(m_patternTable, 1);

    body->addWidget(rightCard, 1);
    root->addLayout(body, 1);

    m_status = new QLabel(QStringLiteral("规则就绪"));
    m_status->setObjectName(QStringLiteral("Muted"));
    root->addWidget(m_status);

    m_output = new QPlainTextEdit;
    m_output->setReadOnly(true);
    m_output->setFixedHeight(110);
    m_output->setVisible(false);   // 默认隐藏：调试用，不是界面
    m_output->setFont(Theme::fontTiny());
    root->addWidget(m_output);

    connect(reloadButton, &QPushButton::clicked, this, [this] { request("list", "get_rules"); });
    connect(crudButton, &QPushButton::clicked, this, &RulePage::runCrud);
    connect(m_search, &QLineEdit::textChanged, this, &RulePage::applyFilter);
    connect(m_debugToggle, &QCheckBox::toggled, m_output, &QPlainTextEdit::setVisible);
    connect(m_ruleTable->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &current, const QModelIndex &) {
                if (!current.isValid()) {
                    return;
                }
                const int source = m_ruleModel->item(current.row(), 0)->data(Qt::UserRole).toInt();
                showDetail(source);
            });
    connect(m_api, &DeskApiClient::finished, this, &RulePage::handleResult);

    request("initial_list", "get_rules");
}

void RulePage::start()
{
    request("test", "test_rule_pattern", {{"pattern", "*.tmp"}, {"test_path", "E:\\cache\\a.tmp"}});
}

void RulePage::runCrud()
{
    m_status->setText(QStringLiteral("创建 ZZ_TEST_QT_RULE…"));
    request("create", "create_custom_rule",
            {{"name", "ZZ_TEST_QT_RULE"}, {"pattern", "*.zztmp"}, {"risk_level", "low"}});
}

void RulePage::request(const QString &action, const QString &command, const QJsonObject &payload)
{
    auto *reply = m_api->command(command, payload);
    reply->setProperty("action", action);
}

void RulePage::log(const QString &action, const DeskApiClient::Result &result)
{
    // 只在勾选"调试输出"时才有人看得到；不再是主视图
    m_output->appendPlainText(action + "  "
                              + QJsonDocument(result.envelope).toJson(QJsonDocument::Compact));
}

QString RulePage::testRuleId(const QJsonArray &rules) const
{
    for (const auto &value : rules) {
        const auto rule = value.toObject();
        if (rule.value("name").toString() == QLatin1String("ZZ_TEST_QT_RULE")) {
            return rule.value("id").toString();
        }
    }
    return {};
}

void RulePage::rebuildLabels()
{
    // 这个 bug 的本质是"标识唯一性丢失"，不能靠"我把 19 条中文名补全了"来解决 ——
    // 下一个人加规则（或后端下发一条新 id）时会再犯一次。
    // 所以这里做一道机制性兜底：可见行里不允许出现两个完全相同的标题。
    //   一级：ruleLabel(id) 给的中文名
    //   二级：同名 → 追加（id）
    //   三级：同名且同 id（后端重复下发）→ 再追加（#行号），保证不变式一定成立
    m_labels.clear();

    QList<QString> base;
    QList<QString> idOf;
    base.reserve(m_rules.size());
    idOf.reserve(m_rules.size());
    QHash<QString, int> occurrences;
    for (int i = 0; i < m_rules.size(); ++i) {
        const auto rule = m_rules.at(i).toObject();
        const QString label = ruleLabel(rule);
        const QString id = rule.value("id").toString();
        base.append(label);
        idOf.append(id);
        occurrences[label] += 1;
    }

    QStringList resolved;
    resolved.reserve(base.size());
    for (int i = 0; i < base.size(); ++i) {
        QString text = base.at(i);
        if (occurrences.value(base.at(i)) > 1 && !idOf.at(i).isEmpty()) {
            text = QStringLiteral("%1（%2）").arg(base.at(i), idOf.at(i));
        }
        resolved.append(text);
    }

    // 三级兜底：极端情况下（同名 + 同 id）仍可能撞车，用行号再拆一次。
    QHash<QString, int> finalCount;
    for (const QString &text : resolved) {
        finalCount[text] += 1;
    }
    for (int i = 0; i < resolved.size(); ++i) {
        QString text = resolved.at(i);
        if (finalCount.value(text) > 1) {
            text = QStringLiteral("%1（#%2）").arg(text).arg(i + 1);
        }
        m_labels.insert(i, text);
    }
}

QString RulePage::labelFor(int sourceRow) const
{
    if (m_labels.contains(sourceRow)) {
        return m_labels.value(sourceRow);
    }
    // 兜底：还没跑过 rebuildLabels（或下标越界）时退回原始标签，不返回空标题。
    if (sourceRow >= 0 && sourceRow < m_rules.size()) {
        return ruleLabel(m_rules.at(sourceRow).toObject());
    }
    return QStringLiteral("(未命名规则)");
}

void RulePage::renderRules(const QJsonArray &rules)
{
    m_rules = rules;
    rebuildLabels();   // 显示名 + 重名兜底，必须在使用它的三处之前算好

    // 高风险排前面：用户最该看的是"哪些不能删"。
    // 注意要带上原始下标一起排序 —— 详情面板是按 m_rules 的原始顺序取值的，
    // 只用排序后的序号会错位到别的规则上。
    QList<QPair<int, QJsonObject>> ordered;
    ordered.reserve(rules.size());
    for (int i = 0; i < rules.size(); ++i) {
        ordered.append({i, rules.at(i).toObject()});
    }
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const QPair<int, QJsonObject> &a, const QPair<int, QJsonObject> &b) {
                         return riskRank(a.second.value("risk_level").toString())
                              > riskRank(b.second.value("risk_level").toString());
                     });

    m_ruleModel->removeRows(0, m_ruleModel->rowCount());
    for (const auto &entry : ordered) {
        const int sourceIndex = entry.first;
        const auto &rule = entry.second;
        const QString label = labelFor(sourceIndex);
        const QString risk = rule.value("risk_level").toString();
        const bool safe = rule.value("safe_to_delete").toBool();
        const int patternCount = patternsOf(rule).size();

        auto *categoryItem = new QStandardItem(label);
        // 悬停能看到 id：用户想深究"这是哪条规则"时有地方可查，而不只是标题。
        categoryItem->setToolTip(rule.value("id").toString());
        categoryItem->setData(sourceIndex, Qt::UserRole);   // 指回 m_rules 原始下标
        auto *riskItem = new QStandardItem(riskLabel(risk));
        riskItem->setForeground(riskColor(risk));
        riskItem->setTextAlignment(Qt::AlignCenter);
        auto *safeItem = new QStandardItem(safe ? QStringLiteral("可删") : QStringLiteral("禁删"));
        safeItem->setForeground(safe ? Theme::Color::TextSecondary : Theme::Color::Warning);
        safeItem->setTextAlignment(Qt::AlignCenter);
        auto *patternItem = new QStandardItem(QString::number(patternCount));
        patternItem->setForeground(patternCount == 0 ? Theme::Color::Warning : Theme::Color::TextSecondary);
        patternItem->setTextAlignment(Qt::AlignCenter);
        m_ruleModel->appendRow({categoryItem, riskItem, safeItem, patternItem});
    }

    m_count->setText(QStringLiteral("%1 条").arg(ordered.size()));
    applyFilter(m_search->text());

    if (m_ruleModel->rowCount() > 0) {
        m_ruleTable->selectRow(0);
        const int source = m_ruleModel->item(0, 0)->data(Qt::UserRole).toInt();
        showDetail(source);
    }
}

void RulePage::applyFilter(const QString &needle)
{
    const QString key = needle.trimmed();
    int visible = 0;
    for (int row = 0; row < m_ruleModel->rowCount(); ++row) {
        const int source = m_ruleModel->item(row, 0)->data(Qt::UserRole).toInt();
        const auto rule = m_rules.at(source).toObject();
        bool hit = key.isEmpty();
        if (!hit) {
            // id 和中文名都要进 haystack：用户搜 "npm" 得能搜到"npm 缓存"，
            // 搜 "npm-cache" 也得命中 —— 少了 id 这一项，"npm" 就只能靠 patterns 里的
            // ".npm"/"npm-cache" 偶然捞到，换成搜 "cargo" 以外的词就搜不到了。
            const QString haystack = labelFor(source) + QLatin1Char(' ')
                                   + rule.value("id").toString() + QLatin1Char(' ')
                                   + categoryLabel(rule.value("category").toString()) + QLatin1Char(' ')
                                   + rule.value("category").toString() + QLatin1Char(' ')
                                   + rule.value("explanation").toString() + QLatin1Char(' ')
                                   + patternsOf(rule).join(QLatin1Char(' '));
            hit = haystack.contains(key, Qt::CaseInsensitive);
        }
        m_ruleTable->setRowHidden(row, !hit);
        if (hit) {
            ++visible;
        }
    }
    m_count->setText(key.isEmpty() ? QStringLiteral("%1 条").arg(m_ruleModel->rowCount())
                                   : QStringLiteral("%1 / %2 条").arg(visible).arg(m_ruleModel->rowCount()));

    // 筛选会让"当前选中行"可能被隐藏，此时右侧详情还停在一条**列表里已经看不见**的规则上，
    // 又变成"详情和列表对不上"。让选中行跟着可见集走：能选就选第一条可见的，一条都没有就清空。
    const int rowCount = m_ruleModel->rowCount();
    const int currentRow = m_ruleTable->currentIndex().row();
    const bool currentVisible = currentRow >= 0 && currentRow < rowCount
                             && !m_ruleTable->isRowHidden(currentRow);
    if (!currentVisible) {
        int firstVisible = -1;
        for (int row = 0; row < rowCount; ++row) {
            if (!m_ruleTable->isRowHidden(row)) {
                firstVisible = row;
                break;
            }
        }
        if (firstVisible >= 0) {
            m_ruleTable->selectRow(firstVisible);   // 触发 currentRowChanged -> showDetail
        } else {
            m_detailTitle->setText(QStringLiteral("无匹配规则"));
            m_detailCategory->clear();
            m_detailRisk->clear();
            m_detailSafe->clear();
            m_detailExplanation->clear();
            m_patternModel->removeRows(0, m_patternModel->rowCount());
            m_patternCount->setText(QStringLiteral("--"));
            m_patternWarn->setVisible(false);
        }
    }
}

void RulePage::showDetail(int sourceRow)
{
    if (sourceRow < 0 || sourceRow >= m_rules.size()) {
        return;
    }
    const auto rule = m_rules.at(sourceRow).toObject();
    const QString risk = rule.value("risk_level").toString();
    const bool safe = rule.value("safe_to_delete").toBool();
    const QStringList patterns = patternsOf(rule);

    // 标题与列表同一份显示名（labelFor），否则点选后标题和行文本对不上。
    m_detailTitle->setText(labelFor(sourceRow));
    m_detailCategory->setText(QStringLiteral("类别：%1").arg(categoryLabel(rule.value("category").toString())));
    m_detailRisk->setText(QStringLiteral("风险 %1").arg(riskLabel(risk)));
    m_detailRisk->setObjectName(risk == QStringLiteral("high") ? QStringLiteral("MetricDanger")
                                : risk == QStringLiteral("medium") ? QStringLiteral("MetricWarn")
                                                                   : QStringLiteral("MetricOK"));
    m_detailRisk->style()->unpolish(m_detailRisk);
    m_detailRisk->style()->polish(m_detailRisk);

    m_detailSafe->setText(safe ? QStringLiteral("· 可安全删除") : QStringLiteral("· 禁止删除"));
    m_detailSafe->setObjectName(safe ? QStringLiteral("Subtle") : QStringLiteral("MetricWarn"));
    m_detailSafe->style()->unpolish(m_detailSafe);
    m_detailSafe->style()->polish(m_detailSafe);

    const QString explanation = rule.value("explanation").toString();
    m_detailExplanation->setText(explanation.isEmpty() ? QStringLiteral("（无说明）") : explanation);

    m_patternModel->removeRows(0, m_patternModel->rowCount());
    for (const QString &pattern : patterns) {
        m_patternModel->appendRow(new QStandardItem(pattern));
    }
    m_patternCount->setText(QStringLiteral("%1 个").arg(patterns.size()));

    // 空 patterns = 永远匹配不到文件。这种"死规则"必须显式暴露，
    // 否则它会和正常规则长得一样，用户以为它在生效。
    m_patternWarn->setVisible(patterns.isEmpty());
    if (patterns.isEmpty()) {
        m_patternWarn->setText(QStringLiteral("⚠ 未配置匹配模式：此规则不会命中任何文件"));
    }
}

void RulePage::handleResult(QNetworkReply *reply, const DeskApiClient::Result &result)
{
    const QString action = reply->property("action").toString();
    if (action.isEmpty()) {
        return;
    }
    if (action != "create" && action != "list_after_create" && action != "override"
        && action != "test_crud" && action != "delete" && action != "list_after_delete"
        && action != "test" && action != "initial_list" && action != "list") {
        return;
    }
    log(action, result);

    if (!result.error.isEmpty()) {
        m_status->setText(QStringLiteral("%1 失败：%2").arg(action, result.error));
        return;
    }

    const auto payload = result.envelope.value("payload");

    if (action == "initial_list" || action == "list") {
        renderRules(payload.toArray());
        m_status->setText(QStringLiteral("规则已加载"));
        return;
    }

    // ---- CRUD 自检链路：动作名保持不变，供 --rule-crud-after 驱动 ----
    if (action == "create") {
        m_ruleId = payload.toObject().value("id").toString();
        request("list_after_create", "get_rules");
    } else if (action == "list_after_create") {
        renderRules(payload.toArray());
        if (m_ruleId.isEmpty()) {
            m_ruleId = testRuleId(payload.toArray());
        }
        m_status->setText(m_ruleId.isEmpty() ? QStringLiteral("未找到刚创建的规则")
                                            : QStringLiteral("已确认创建，正在覆盖 safe_to_delete…"));
        if (!m_ruleId.isEmpty()) {
            request("override", "save_rule_override", {{"rule_id", m_ruleId}, {"safe_to_delete", false}});
        }
    } else if (action == "override") {
        m_status->setText(QStringLiteral("覆盖已保存，正在测试匹配…"));
        request("test_crud", "test_rule_pattern", {{"pattern", "*.zztmp"}, {"test_path", "E:\\a.zztmp"}});
    } else if (action == "test_crud") {
        m_status->setText(QStringLiteral("匹配测试完成，正在删除…"));
        request("delete", "delete_custom_rule", {{"rule_id", m_ruleId}});
    } else if (action == "delete") {
        request("list_after_delete", "get_rules");
    } else if (action == "list_after_delete") {
        renderRules(payload.toArray());
        const bool clean = testRuleId(payload.toArray()).isEmpty();
        m_status->setText(clean ? QStringLiteral("CRUD 全链路通过；ZZ_TEST_QT_RULE 已清理")
                                : QStringLiteral("删除后规则仍存在"));
    } else if (action == "test") {
        m_status->setText(QStringLiteral("匹配测试返回 %1").arg(payload.toVariant().toString()));
    }
}
