#include "cleanup_page.h"

#include "theme.h"
#include "errortext.h"

#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QPainter>
#include <QStyledItemDelegate>
#include <algorithm>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLocale>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSet>
#include <QShowEvent>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {

/// 大小列的表项：显示 "1.1 GB"，但排序键是**原始字节数**。
/// 直接用 QTableWidgetItem 时 Qt 会按显示字符串排字典序，
/// "1.1 GB" 会排在 "977.1 MB" 前面 —— 对清理工具来说这是致命的：
/// 用户最想先看到最大的那几坨垃圾。
class SizeItem : public QTableWidgetItem
{
public:
    SizeItem(const QString &text, quint64 bytes)
        : QTableWidgetItem(text), m_bytes(bytes) {}

    bool operator<(const QTableWidgetItem &other) const override
    {
        const auto *that = dynamic_cast<const SizeItem *>(&other);
        return m_bytes < (that != nullptr ? that->m_bytes : 0);
    }

private:
    quint64 m_bytes = 0;
};

/// 默认 delegate 对超长路径会画成 "D:..."：Qt 自己算出的 elided 文本是对的
/// （实测 QFontMetrics::elidedText 返回完整的中间省略结果），但那个结果没有被用上。
/// 这里接管第 0 列的绘制：背景/选中高亮/焦点框仍交给 style，
/// 文字自己用 ElideMiddle 画 —— 路径两头都有信息（盘符 + 末级目录），
/// 掐中间比掐末尾有用：D://U3D//...//wasm32-emscripten//lto-pic
class PathElideDelegate : public QStyledItemDelegate
{
public:
    explicit PathElideDelegate(QObject *parent = nullptr)
        : QStyledItemDelegate(parent) {}

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);

        const QString full = opt.text;
        const QWidget *widget = opt.widget;
        QStyle *style = widget != nullptr ? widget->style() : QApplication::style();

        // 先让 style 画背景 / 选中高亮 / 焦点框；把 text 清空避免它自己再画一遍
        opt.text.clear();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, widget);

        if (full.isEmpty()) {
            return;
        }

        QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, widget);
        // 默认 delegate（QStyledItemDelegate::viewItemDrawText）画文字前还会再收一圈
        // PM_FocusFrameHMargin + 1；不补这一圈，文本会比其它列左移约 4px
        // （QA 实测：旧版数据行 x=268 → 漏了这圈的版本 x=264）。
        // 右侧同样要收，否则 elided 宽度多算，省略号位置会偏。
        const int textMargin = style->pixelMetric(QStyle::PM_FocusFrameHMargin, &opt, widget) + 1;
        textRect.adjust(textMargin, 0, -textMargin, 0);
        const QFontMetrics metrics(opt.font);
        const QString shown = metrics.elidedText(full, Qt::ElideMiddle, textRect.width());

        const bool selected = (opt.state & QStyle::State_Selected) != 0;
        const QColor color = opt.palette.color(selected ? QPalette::HighlightedText : QPalette::Text);

        painter->save();
        painter->setPen(color);
        painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, shown);
        painter->restore();
    }
};

// 风险列：原始值只用于过滤与着色，展示一律中文。
QString riskLabel(const QString &risk)
{
    if (risk == QLatin1String("high")) return QStringLiteral("高");
    if (risk == QLatin1String("medium")) return QStringLiteral("中");
    if (risk == QLatin1String("low")) return QStringLiteral("低");
    return risk;  // 未知值原样显示，不要伪造一个"低"
}

QColor riskColor(const QString &risk)
{
    if (risk == QLatin1String("high")) return Theme::Color::Danger;
    if (risk == QLatin1String("medium")) return Theme::Color::Warning;
    if (risk == QLatin1String("low")) return Theme::Color::Success;
    return Theme::Color::TextSecondary;
}

QString statusLabel(const QString &status)
{
    if (status == QLatin1String("Accepted")) return QStringLiteral("可清理");
    if (status == QLatin1String("Blocked")) return QStringLiteral("已拦截");
    if (status == QLatin1String("Protected")) return QStringLiteral("受保护");
    return status;
}

// 人类可读的容量。按 1024 进制但沿用 KB/MB/GB 的叫法（与系统盘属性页一致）。
// 后端错误是英文的；界面不显示英文原文（原文仍在调试链路里）。
// 错误映射统一走 ui/errortext.h 的 humanizeError()
// （原先这里是另一份拷贝，已比 task_page/main_window 少两条规则）。

QString formatBytes(quint64 bytes)
{
    constexpr double kKB = 1024.0;
    constexpr double kMB = kKB * 1024.0;
    constexpr double kGB = kMB * 1024.0;
    const double value = static_cast<double>(bytes);
    if (value >= kGB) return QStringLiteral("%1 GB").arg(value / kGB, 0, 'f', 1);
    if (value >= kMB) return QStringLiteral("%1 MB").arg(value / kMB, 0, 'f', 1);
    if (value >= kKB) return QStringLiteral("%1 KB").arg(value / kKB, 0, 'f', 0);
    return QStringLiteral("%1 B").arg(bytes);
}

}  // namespace

CleanupPage::CleanupPage(DeskApiClient *api, QWidget *parent)
    : QWidget(parent), m_api(api)
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(Theme::Spacing::L, Theme::Spacing::L, Theme::Spacing::L, Theme::Spacing::L);
    root->setSpacing(Theme::Spacing::M);

    // ---------------- 头部：圆点 + 标题 + 计数 + 搜索 + 风险 + 操作 ----------------
    auto *header = new QHBoxLayout;
    header->setSpacing(Theme::Spacing::S);

    auto *dot = new QLabel(QStringLiteral("\u25CF"));
    dot->setStyleSheet(QStringLiteral("color:%1;font-size:9px;").arg(Theme::Color::Accent.name()));
    auto *title = new QLabel(QStringLiteral("清理"));
    title->setObjectName(QStringLiteral("AppTitle"));
    m_count = new QLabel(QStringLiteral("--"));
    m_count->setObjectName(QStringLiteral("Muted"));

    m_search = new QLineEdit;
    m_search->setPlaceholderText(QStringLiteral("搜索路径…"));
    m_search->setClearButtonEnabled(true);
    m_search->setFixedWidth(200);

    m_riskFilter = new QComboBox;
    // 展示中文，data 里放原始值 —— 过滤逻辑仍然按 low/medium/high 比较，
    // 不要把中文文案当成判据（改名就会静默失效）。
    m_riskFilter->addItem(QStringLiteral("全部风险"), QString());
    m_riskFilter->addItem(QStringLiteral("高"), QStringLiteral("high"));
    m_riskFilter->addItem(QStringLiteral("中"), QStringLiteral("medium"));
    m_riskFilter->addItem(QStringLiteral("低"), QStringLiteral("low"));
    m_riskFilter->addItem(QStringLiteral("受保护"), QStringLiteral("protected"));

    auto *previewButton = new QPushButton(QStringLiteral("预览"));
    previewButton->setProperty("variant", "default");
    auto *cleanButton = new QPushButton(QStringLiteral("执行清理"));
    cleanButton->setProperty("variant", "primary");
    auto *undoButton = new QPushButton(QStringLiteral("撤销"));
    undoButton->setProperty("variant", "ghost");
    auto *exportButton = new QPushButton(QStringLiteral("导出 CSV"));
    exportButton->setProperty("variant", "ghost");

    header->addWidget(dot);
    header->addWidget(title);
    header->addWidget(m_count);
    header->addStretch();
    header->addWidget(m_search);
    header->addWidget(m_riskFilter);
    header->addWidget(previewButton);
    header->addWidget(cleanButton);
    header->addWidget(undoButton);
    header->addWidget(exportButton);
    root->addLayout(header);

    // ---------------- 主体：一张卡片包住表格 ----------------
    auto *card = new QFrame;
    card->setObjectName(QStringLiteral("Card"));
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(1, 1, 1, 1);
    cardLayout->setSpacing(0);

    m_table = new QTableWidget(0, 4);
    m_table->setHorizontalHeaderLabels(
        {QStringLiteral("路径"), QStringLiteral("风险"), QStringLiteral("大小"), QStringLiteral("状态")});
    m_table->setSortingEnabled(true);
    // 必须显式指定默认排序列：setSortingEnabled(true) 会按 sortIndicatorSection()
    // 重新排序，默认是列 0（路径），那样"最大的垃圾"就被排到后面去了。
    // 列 2 = 大小，配合 SizeItem 的数值比较器 → 首屏就是最大的那几坨。
    m_table->sortByColumn(2, Qt::DescendingOrder);
    // 排序可以点表头触发，但不画那个指示三角：表头左对齐 + 三角默认画在节顶部，
    // 会变成表头上方一个孤立的 "⌄"，看起来像渲染残渣。
    m_table->horizontalHeader()->setSortIndicatorShown(false);
    m_table->setAlternatingRowColors(true);
    m_table->setShowGrid(false);
    m_table->setFrameShape(QFrame::NoFrame);
    m_table->verticalHeader()->setVisible(false);
    m_table->verticalHeader()->setDefaultSectionSize(Theme::Metrics::TableRowHeight);
    m_table->horizontalHeader()->setStretchLastSection(false);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    // 只在路径列挂自定义 delegate；风险/大小/状态都很短，不需要
    m_table->setItemDelegateForColumn(0, new PathElideDelegate(m_table));
    for (int column = 1; column <= 3; ++column) {
        m_table->horizontalHeader()->setSectionResizeMode(column, QHeaderView::Fixed);
    }
    m_table->horizontalHeader()->resizeSection(1, 72);
    m_table->horizontalHeader()->resizeSection(2, 96);
    m_table->horizontalHeader()->resizeSection(3, 120);
    m_table->horizontalHeader()->setFont(Theme::fontTableHeader());
    m_table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    cardLayout->addWidget(m_table, 1);

    // 空态：没有一行数据时把表格整体收起，让提示真正居中（只留表头会显得像加载失败）
    m_empty = new QLabel(QStringLiteral("点「预览」列出可清理项"));
    m_empty->setObjectName(QStringLiteral("Subtle"));
    m_empty->setAlignment(Qt::AlignCenter);
    m_empty->setVisible(false);
    cardLayout->addWidget(m_empty, 1);

    root->addWidget(card, 1);

    m_status = new QLabel(QStringLiteral("就绪"));
    m_status->setObjectName(QStringLiteral("Muted"));
    root->addWidget(m_status);

    connect(previewButton, &QPushButton::clicked, this, &CleanupPage::preview);
    // 主按钮必须走真实清理：原来绑的是 cleanEmpty（空 items 的自测桩），
    // 点下去什么都不删，用户看到"执行清理"却毫无反应。
    // cleanEmpty 保留原样，继续服务 --clean-empty-after 的自测路径。
    connect(cleanButton, &QPushButton::clicked, this, [this] { cleanAccepted(false); });
    connect(undoButton, &QPushButton::clicked, this, &CleanupPage::undoMissing);
    connect(exportButton, &QPushButton::clicked, this, &CleanupPage::exportCsv);
    connect(m_search, &QLineEdit::textChanged, this, &CleanupPage::refreshFilter);
    connect(m_riskFilter, &QComboBox::currentIndexChanged, this, &CleanupPage::refreshFilter);
    connect(m_api, &DeskApiClient::finished, this, &CleanupPage::handleResult);

    // 不在这里 preview()：X-1 之后 preview 是整盘扫描，
    // 开启就扫会让每次启动都吃掉几分钟磁盘 IO。改成首次显示时扫（showEvent）。
}

void CleanupPage::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    // 首次切到本页才扫；m_scanned 之后不再重复扫，m_scanning 防重入
    if (!m_scanned && !m_scanning) {
        preview();
    }
}

void CleanupPage::preview()
{
    // 两步走：
    //   1) scan_cleanup_candidates —— 后端按风险规则整盘扫出真实候选（带大小/风险）
    //   2) preview_cleanup        —— 拿候选去校验分类（accepted / blocked / unsafe）
    // 原先这里发的是写死的安全夹具（C:\Windows + 一个不存在的路径，size 都是 1），
    // 只能验证"受保护路径被拦截"，不是清理功能。
    m_scanned = false;
    m_scanning = true;
    m_status->setText(QStringLiteral("正在扫描可清理项…"));
    auto *reply = m_api->command("scan_cleanup_candidates", {{"drive", m_drive}},
                                 30 * 60 * 1000);  // 整盘扫描可能几分钟
    reply->setProperty("action", "scan_cleanup_candidates");
}

void CleanupPage::cleanAccepted(bool skipConfirm)
{
    QJsonArray items;
    quint64 totalBytes = 0;
    const QString scope = QDir::fromNativeSeparators(m_cleanScope);
    for (const auto &row : m_rows) {
        if (row.status != QLatin1String("Accepted")) {
            continue;   // 只删"可清理"的；已拦截/受保护一律不发
        }
        // 作用域安全网（仅自动化验证用）：空 scope 时行为完全不变。
        // 有它才能在不动真实用户数据的前提下证明这条链路真的能删。
        if (!scope.isEmpty()
            && !QDir::fromNativeSeparators(row.path).startsWith(scope, Qt::CaseInsensitive)) {
            continue;
        }
        QJsonObject item;
        item.insert(QStringLiteral("name"), QFileInfo(row.path).fileName());
        item.insert(QStringLiteral("path"), row.path);
        item.insert(QStringLiteral("size_bytes"), double(row.bytes));
        // 注意：这两个字段只是"声明"，服务端会按 path 重新派生，不信我们。
        item.insert(QStringLiteral("risk_level"), row.risk);
        item.insert(QStringLiteral("safe_to_delete"), true);
        items.append(item);
        totalBytes += row.bytes;
    }

    if (items.isEmpty()) {
        m_status->setText(scope.isEmpty()
                ? QStringLiteral("没有可清理项")
                : QStringLiteral("作用域内没有可清理项：%1").arg(m_cleanScope));
        return;
    }

    if (!skipConfirm) {
        const auto answer = QMessageBox::question(
            this, QStringLiteral("确认清理"),
            QStringLiteral("将把 %1 项（%2）移入回收站。\n是否继续？")
                .arg(items.size())
                .arg(formatBytes(totalBytes)),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes) {
            m_status->setText(QStringLiteral("已取消清理"));
            return;
        }
    }

    m_status->setText(QStringLiteral("正在清理 %1 项（%2）…")
                          .arg(items.size())
                          .arg(formatBytes(totalBytes)));
    auto *reply = m_api->command("clean_items", {{"items", items}}, 5 * 60 * 1000);
    reply->setProperty("action", "clean_items");
}

void CleanupPage::cleanEmpty()
{
    auto *reply = m_api->command("clean_items", {{"items", QJsonArray{}}}, 30000);
    reply->setProperty("action", "clean_empty");
    m_status->setText(QStringLiteral("正在执行清理…"));
}

void CleanupPage::undoMissing()
{
    auto *reply = m_api->command("undo_cleanup", {{"original_paths", QJsonArray{"E:\\__diskpulse_missing__.tmp"}}});
    reply->setProperty("action", "undo_missing");
    m_status->setText(QStringLiteral("正在撤销…"));
}

void CleanupPage::exportCsv()
{
    QFile file(QCoreApplication::applicationDirPath() + "/cleanup-export.csv");
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        m_status->setText(QStringLiteral("导出失败：无法写入 cleanup-export.csv"));
        return;
    }
    auto escape = [](const QString &value) {
        QString escaped = value;
        escaped.replace("\"", "\"\"");
        return "\"" + escaped + "\"";
    };
    file.write("\xEF\xBB\xBF");
    // 表头保持英文键名：这份 CSV 是给脚本/表格工具读的，不是界面文案
    file.write("path,risk,bytes,status\n");
    for (const auto &row : m_rows) {
        file.write(escape(row.path).toUtf8() + "," + escape(row.risk).toUtf8() + ","
            + QByteArray::number(row.bytes) + "," + escape(row.status).toUtf8() + "\n");
    }
    m_status->setText(QStringLiteral("已导出 %1 项到 cleanup-export.csv").arg(m_rows.size()));
}

int CleanupPage::removeSucceededRows(const QJsonObject &payload)
{
    // 后端 clean_items 返回的 items[] 是逐项结果：path / status(Success|Skipped|Failed) / reason。
    // 只摘 Success —— Skipped 是"规则否决、文件还在"，Failed 是"出错了、文件可能还在"，
    // 两者都必须留在表里让人看见（否则用户以为清干净了，下次预览又冒出来）。
    QSet<QString> removedPaths;
    for (const auto &value : payload.value("items").toArray()) {
        const auto item = value.toObject();
        if (item.value("status").toString() != QLatin1String("Success")) {
            continue;
        }
        const QString path = item.value("path").toString();
        if (!path.isEmpty()) {
            removedPaths.insert(path);
        }
    }
    if (removedPaths.isEmpty()) {
        // 全部被跳过/失败：表格原样保留，调用方只更新状态栏
        return 0;
    }

    // 字节数按**表里那一行**累加，而不是返回里的 size_bytes：
    // m_totalBytes / m_cleanableBytes 本来就是从预览结果累加的，
    // 两侧用同一口径才不会出现"删完统计反而变大"。
    QList<Row> kept;
    kept.reserve(m_rows.size());
    quint64 removedTotalBytes = 0;
    quint64 removedCleanableBytes = 0;
    for (const auto &row : m_rows) {
        if (!removedPaths.contains(row.path)) {
            kept.append(row);
            continue;
        }
        removedTotalBytes += row.bytes;
        if (row.status == QLatin1String("Accepted")) {
            removedCleanableBytes += row.bytes;   // 只有可删除项的字节算"可清理"
        }
    }
    const int removedCount = m_rows.size() - kept.size();
    m_rows = kept;

    // 统计量同步扣减。m_totalCandidates 是**截断前**的总条数：被删掉的项里可能有表格没显示的行，
    // 所以扣减只做减法、不做加法，且一律用 qMax 兜底 —— 宁可少扣，不能出现负数/溢出。
    m_totalCandidates = qMax(0, m_totalCandidates - removedCount);
    m_totalBytes = (m_totalBytes > removedTotalBytes) ? (m_totalBytes - removedTotalBytes) : 0;
    m_cleanableBytes =
        (m_cleanableBytes > removedCleanableBytes) ? (m_cleanableBytes - removedCleanableBytes) : 0;

    // 只重建表格，不碰 m_scanned：m_scanned 保持 true 才能让 showEvent 不再触发整盘重扫。
    // 注意 refreshFilter() 在"有行但被筛空"时会把状态栏改成「没有匹配的项」，
    // 所以调用方必须在它**之后**再写清理结果文案。
    refreshFilter();
    return removedCount;
}

void CleanupPage::populate(const QJsonObject &payload)
{
    m_rows.clear();
    QSet<QString> seen;   // 后端 blocked 项同时出现在 blocked 与 unsafe_items 里（为了带原因），去重
    const auto append = [this, &seen](const QJsonArray &array, const QString &status) {
        for (const auto &value : array) {
            const auto item = value.toObject();
            const QString path = item.value("path").toString();
            if (path.isEmpty() || seen.contains(path)) {
                continue;
            }
            seen.insert(path);
            m_rows.append(Row{path, item.value("risk_level").toString(),
                path.startsWith("C:\\Windows", Qt::CaseInsensitive) ? QStringLiteral("Protected") : status,
                quint64(item.value("size_bytes").toDouble())});
        }
    };
    append(payload.value("accepted").toArray(), QStringLiteral("Accepted"));
    append(payload.value("blocked").toArray(), QStringLiteral("Blocked"));
    append(payload.value("unsafe_items").toArray(), QStringLiteral("Blocked"));
    // 上面三次 append 是按"能不能删"分组的，会把后端按大小降序的顺序打乱。
    // 这里按**字节数**重排回来：清理工具的第一屏必须是最大的那几坨。
    // 用 stable_sort：(几乎)同大小的项保持后端给出的相对顺序，列表不会无故跳动。
    std::stable_sort(m_rows.begin(), m_rows.end(),
                     [](const Row &a, const Row &b) { return a.bytes > b.bytes; });
    refreshFilter();
}

void CleanupPage::refreshFilter()
{
    const QString needle = m_search->text().trimmed();
    const QString riskKey = m_riskFilter->currentData().toString();

    m_table->setSortingEnabled(false);
    m_table->setRowCount(m_rows.size());

    int visible = 0;
    for (int i = 0; i < m_rows.size(); ++i) {
        const auto &row = m_rows[i];
        const QString haystack = row.path + QLatin1Char(' ') + row.risk + QLatin1Char(' ') + row.status;
        bool hit = haystack.contains(needle, Qt::CaseInsensitive);
        if (hit && !riskKey.isEmpty()) {
            hit = (riskKey == QLatin1String("protected")) ? (row.status == QLatin1String("Protected"))
                                                          : (row.risk == riskKey);
        }
        m_table->setRowHidden(i, !hit);
        if (hit) {
            ++visible;
        }

        auto *path = new QTableWidgetItem(row.path);
        path->setToolTip(row.path);  // 列宽不够时靠提示看全路径
        if (row.status == QLatin1String("Protected")) {
            path->setFlags(path->flags() & ~Qt::ItemIsEnabled & ~Qt::ItemIsSelectable);
        }

        auto *risk = new QTableWidgetItem(riskLabel(row.risk));
        risk->setForeground(riskColor(row.risk));
        risk->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);

        auto *size = new SizeItem(formatBytes(row.bytes), row.bytes);
        size->setFont(Theme::fontMono());
        size->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        size->setForeground(Theme::Color::TextSecondary);

        auto *status = new QTableWidgetItem(statusLabel(row.status));
        status->setForeground(row.status == QLatin1String("Protected") ? Theme::Color::Warning
                                                                      : Theme::Color::TextSecondary);

        m_table->setItem(i, 0, path);
        m_table->setItem(i, 1, risk);
        m_table->setItem(i, 2, size);
        m_table->setItem(i, 3, status);
    }
    m_table->setSortingEnabled(true);
    // setSortingEnabled(true) 会顺手把排序指示三角重新打开 —— 必须在它之后再关一次，
    // 否则表头左上角会多出一个和文字无关的小三角（看起来像渲染残渣）。
    m_table->horizontalHeader()->setSortIndicatorShown(false);
    updateEmptyState();

    if (m_table->rowCount() == 0) {
        m_count->setText(QStringLiteral("0 项"));
    } else if (visible == m_table->rowCount()) {
        m_count->setText(QStringLiteral("%1 项").arg(visible));
    } else {
        m_count->setText(QStringLiteral("%1 / %2 项").arg(visible).arg(m_table->rowCount()));
    }

    // 有数据但被筛空了：提示放状态行，卡片内不再重复一句"点预览"
    if (m_table->rowCount() > 0 && visible == 0) {
        m_status->setText(QStringLiteral("没有匹配的项"));
    }
}

void CleanupPage::updateEmptyState()
{
    const bool empty = (m_table->rowCount() == 0);
    m_table->setVisible(!empty);
    m_empty->setVisible(empty);
    if (empty) {
        // 扫描过但一条都没有，和"还没点预览"必须说不同的话
        m_empty->setText(m_scanned ? QStringLiteral("未发现可清理项")
                                   : QStringLiteral("点「预览」列出可清理项"));
    }
}

void CleanupPage::handleResult(QNetworkReply *reply, const DeskApiClient::Result &result)
{
    // action 字符串是 CLI 自测链路的一部分（--cleanup-after 等），不要改。
    const QString action = reply->property("action").toString();
    if (action.isEmpty()) {
        return;
    }
    if (!result.error.isEmpty()) {
        m_scanning = false;
        m_status->setText(QStringLiteral("预期内的错误 / 已停止：%1").arg(humanizeError(result.error)));
        return;
    }
    if (action == QLatin1String("scan_cleanup_candidates")) {
        // 返回的是对象（items / total_candidates / total_bytes / truncated），
        // 不再是裸数组：界面要能说"共 N 项"，而不是把 200 条的上限当成全盘数。
        const auto payload = result.envelope.value("payload").toObject();
        const QJsonArray items = payload.value("items").toArray();
        m_scanning = false;
        m_totalCandidates = payload.value("total_candidates").toInt(items.size());
        m_totalBytes = quint64(payload.value("total_bytes").toDouble());
        m_cleanableBytes = quint64(payload.value("cleanable_bytes").toDouble());
        m_truncated = payload.value("truncated").toBool();

        if (items.isEmpty()) {
            // 真数据下一条都没扫到：这是合法结果，不是错误
            m_scanned = true;
            m_rows.clear();
            refreshFilter();
            m_status->setText(QStringLiteral("未发现可清理项"));
            return;
        }
        m_status->setText(QStringLiteral("扫描到 %1 项，正在校验…").arg(m_totalCandidates));
        auto *next = m_api->command("preview_cleanup", {{"items", items}});
        next->setProperty("action", "preview_cleanup");
        return;
    }
    if (action == QLatin1String("preview_cleanup")) {
        m_scanned = true;
        populate(result.envelope.value("payload").toObject());
        m_scanned = true;
        // 「共 N 项 / 共 X GB」用的是**截断前**的统计：
        // 只报表格行数会让用户以为全盘就 200 项。
        const QString total = QLocale().toString(m_totalCandidates);
        if (m_truncated) {
            m_status->setText(QStringLiteral("预览完成：显示前 %1 项 / 共 %2 项 · %3（可清理 %4）")
                                  .arg(m_table->rowCount())
                                  .arg(total)
                                  .arg(formatBytes(m_totalBytes))
                                  .arg(formatBytes(m_cleanableBytes)));
        } else {
            m_status->setText(QStringLiteral("预览完成：共 %1 项 · %2（可清理 %3）")
                                  .arg(total)
                                  .arg(formatBytes(m_totalBytes))
                                  .arg(formatBytes(m_cleanableBytes)));
        }
    } else if (action == QLatin1String("clean_items")) {
        const auto payload = result.envelope.value("payload").toObject();
        // F-6b：删完**不重扫**。原来这里用 QTimer::singleShot 延迟 4 秒又跑一遍 preview()，
        // 等于为了"让表格看起来对"再吃几分钟整盘 IO，而且状态栏立刻被
        // 「正在扫描可清理项…」盖掉 —— 用户永远看不到"到底删掉了几项、释放了多少"。
        // 现在改成：后端说删成功的行从表里摘掉，统计量同步扣减，其余（Skipped/Failed）留在表里，
        // 想要最新全盘数据由用户自己点「预览」。
        const int removed = removeSucceededRows(payload);
        m_status->setText(QStringLiteral("清理完成：成功 %1 项 · 跳过 %2 项 · 失败 %3 项 · 释放 %4 · 已从列表摘除 %5 项。"
                                         "如需最新全盘数据，点「预览」重新扫描")
                              .arg(payload.value("succeeded").toInt())
                              .arg(payload.value("skipped").toInt())
                              .arg(payload.value("failed").toInt())
                              .arg(formatBytes(quint64(payload.value("freed_bytes").toDouble())))
                              .arg(removed));
    } else if (action == QLatin1String("clean_empty")) {
        const auto payload = result.envelope.value("payload").toObject();
        m_status->setText(QStringLiteral("清理完成：释放 %1，尝试 %2 项")
            .arg(formatBytes(quint64(payload.value("freed_bytes").toDouble())))
            .arg(payload.value("total_attempted").toInt()));
    } else if (action == QLatin1String("undo_missing")) {
        m_status->setText(QStringLiteral("撤销完成（原路径不存在，未发生删除）"));
    }
}
