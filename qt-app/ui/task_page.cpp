#include "task_page.h"

#include "theme.h"
#include "errortext.h"

#include <QCheckBox>
#include <QDir>
#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QStandardItemModel>
#include <QStyle>
#include <QTableView>
#include <QVBoxLayout>

namespace {

// main_window 传进来的是英文标题；界面要求全中文，所以在这里按命令名映射。
// 传不认识的命令就原样显示，不要编一个名字。
QString titleFor(const QString &command, const QString &fallback)
{
    static const QHash<QString, QString> map = {
        {QStringLiteral("find_large_files"), QStringLiteral("大文件")},
        {QStringLiteral("scan_duplicates"), QStringLiteral("重复文件")},
        {QStringLiteral("analyze_file_aging"), QStringLiteral("年龄分析")},
        {QStringLiteral("analyze_fragmentation"), QStringLiteral("碎片化")},
    };
    return map.value(command, fallback);
}

QString commandNoun(const QString &command)
{
    return titleFor(command, QStringLiteral("任务"));
}

// 后端错误文案是英文的，直接显示在胶囊/摘要里就是"英文外泄"。
// 映射规则统一在 ui/errortext.h 的 humanizeError()，这里不再自带副本。
// 原文始终保留在「调试输出」里。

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

// 路径太长时表格里只显示末两级，完整路径放 tooltip。
QString shortenPath(const QString &path)
{
    const QString normalized = QDir::fromNativeSeparators(path);
    const QStringList parts = normalized.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.size() <= 3) {
        return normalized;
    }
    return QStringLiteral("…/") + parts.at(parts.size() - 2) + QLatin1Char('/') + parts.last();
}

QString fileCategoryLabel(const QString &category)
{
    static const QHash<QString, QString> map = {
        {QStringLiteral("video"), QStringLiteral("视频")},
        {QStringLiteral("image"), QStringLiteral("图片")},
        {QStringLiteral("audio"), QStringLiteral("音频")},
        {QStringLiteral("archive"), QStringLiteral("压缩包")},
        {QStringLiteral("document"), QStringLiteral("文档")},
        {QStringLiteral("executable"), QStringLiteral("可执行文件")},
        {QStringLiteral("code"), QStringLiteral("代码")},
        {QStringLiteral("other"), QStringLiteral("其他")},
    };
    return map.value(category, category);
}

}  // namespace

TaskPage::TaskPage(DeskApiClient *api, const QString &title, const QString &command,
    const QJsonObject &payload, QWidget *parent)
    : QWidget(parent), m_api(api), m_title(titleFor(command, title)), m_command(command), m_payload(payload)
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(Theme::Spacing::L, Theme::Spacing::L, Theme::Spacing::L, Theme::Spacing::L);
    root->setSpacing(Theme::Spacing::M);

    // ---------------- 头部：圆点 + 标题 + 状态胶囊 + 操作 ----------------
    auto *header = new QHBoxLayout;
    header->setSpacing(Theme::Spacing::S);

    auto *dot = new QLabel(QStringLiteral("\u25CF"));
    dot->setStyleSheet(QStringLiteral("color:%1;font-size:9px;").arg(Theme::Color::Accent.name()));
    auto *titleLabel = new QLabel(m_title);
    titleLabel->setObjectName(QStringLiteral("AppTitle"));

    m_pill = new QLabel;
    m_pill->setObjectName(QStringLiteral("PillInfo"));

    m_startButton = new QPushButton(QStringLiteral("开始"));
    m_startButton->setProperty("variant", "primary");
    m_cancelButton = new QPushButton(QStringLiteral("取消"));
    m_cancelButton->setProperty("variant", "default");
    m_cancelButton->setEnabled(false);

    m_debugToggle = new QCheckBox(QStringLiteral("调试输出"));

    header->addWidget(dot);
    header->addWidget(titleLabel);
    header->addWidget(m_pill);
    header->addStretch();
    header->addWidget(m_startButton);
    header->addWidget(m_cancelButton);
    header->addWidget(m_debugToggle);
    root->addLayout(header);

    // ---------------- 主体：一张卡片 ----------------
    auto *card = new QFrame;
    card->setObjectName(QStringLiteral("Card"));
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(Theme::Spacing::M, Theme::Spacing::M, Theme::Spacing::M, Theme::Spacing::M);
    cardLayout->setSpacing(Theme::Spacing::S);

    m_progress = new QProgressBar;
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    m_progress->setTextVisible(false);
    m_progress->setFixedHeight(8);
    cardLayout->addWidget(m_progress);

    m_summary = new QLabel(QStringLiteral("未开始"));
    m_summary->setObjectName(QStringLiteral("Muted"));
    cardLayout->addWidget(m_summary);

    m_model = new QStandardItemModel(0, 3, this);
    m_model->setHorizontalHeaderLabels(
        {QStringLiteral("项目"), QStringLiteral("大小"), QStringLiteral("说明")});
    m_table = new QTableView;
    m_table->setModel(m_model);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->setShowGrid(false);
    m_table->setFrameShape(QFrame::NoFrame);
    m_table->verticalHeader()->setVisible(false);
    m_table->verticalHeader()->setDefaultSectionSize(Theme::Metrics::TableRowHeight);
    m_table->horizontalHeader()->setStretchLastSection(false);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_table->horizontalHeader()->resizeSection(1, 100);
    m_table->horizontalHeader()->setFont(Theme::fontTableHeader());
    m_table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    cardLayout->addWidget(m_table, 1);

    m_empty = new QLabel(QStringLiteral("点「开始」运行"));
    m_empty->setObjectName(QStringLiteral("Subtle"));
    m_empty->setAlignment(Qt::AlignCenter);
    cardLayout->addWidget(m_empty, 1);

    root->addWidget(card, 1);

    m_output = new QPlainTextEdit;
    m_output->setReadOnly(true);
    m_output->setFixedHeight(110);
    m_output->setVisible(false);  // 默认隐藏：调试用，不是界面
    m_output->setFont(Theme::fontTiny());
    root->addWidget(m_output);

    connect(m_startButton, &QPushButton::clicked, this, &TaskPage::start);
    connect(m_cancelButton, &QPushButton::clicked, this, &TaskPage::cancelTask);
    connect(m_debugToggle, &QCheckBox::toggled, m_output, &QPlainTextEdit::setVisible);
    connect(m_api, &DeskApiClient::finished, this, &TaskPage::handleResult);

    setPill(QStringLiteral("空闲"), QStringLiteral("PillInfo"));
    updateEmptyState();
}

void TaskPage::setPill(const QString &text, const QString &variant)
{
    m_pill->setText(text);
    m_pill->setObjectName(variant);
    m_pill->style()->unpolish(m_pill);
    m_pill->style()->polish(m_pill);
}

void TaskPage::setRunning(bool running)
{
    m_running = running;
    m_startButton->setEnabled(!running);
    m_cancelButton->setEnabled(running);
    // 这里刷新而不是只在实际调用点刷新：失败/取消/完成都会走 setRunning(false)，
    // 漏掉任一处就会留下"已结束但还写着正在收集结果"的矛盾文案。
    updateEmptyState();
}

void TaskPage::updateEmptyState()
{
    const bool empty = (m_model->rowCount() == 0);
    m_table->setVisible(!empty);
    m_empty->setVisible(empty);
    if (empty) {
        // 运行中还写「点开始运行」是自相矛盾的：用户已经点了
        m_empty->setText(m_running ? QStringLiteral("正在收集结果…")
                                   : QStringLiteral("点「开始」运行"));
    }
}

void TaskPage::appendRow(const QString &name, const QString &size, const QString &note)
{
    auto *nameItem = new QStandardItem(name);
    nameItem->setToolTip(name);
    auto *sizeItem = new QStandardItem(size);
    sizeItem->setFont(Theme::fontMono());
    sizeItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    sizeItem->setForeground(Theme::Color::TextSecondary);
    auto *noteItem = new QStandardItem(note);
    noteItem->setForeground(Theme::Color::TextSecondary);
    m_model->appendRow({nameItem, sizeItem, noteItem});
}

void TaskPage::clearResult()
{
    m_model->removeRows(0, m_model->rowCount());
}

void TaskPage::setDebugOutputVisible(bool visible)
{
    // 只动复选框，可见性由已有的 connect(m_debugToggle, toggled, m_output, setVisible) 带动
    m_debugToggle->setChecked(visible);
}

void TaskPage::setServiceUnavailable()
{
    // 幂等：没在跑就直接返回，避免重复调用叠加状态
    if (!m_running) {
        return;
    }
    // m_running 必须置 false：否则"迟到事件丢弃"和"取消守卫"都会误判，
    // 还会让取消按钮保持可用（点了也没意义）。
    setRunning(false);
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    setPill(QStringLiteral("失败"), QStringLiteral("PillDanger"));
    m_summary->setText(QStringLiteral("失败：服务已中断，请稍后重试"));
    updateEmptyState();
}

void TaskPage::cancelTask()
{
    // 任务已结束（完成/失败/已取消）时再点取消没有任何意义：
    // 原实现会照发 cancel_* 请求并停在「取消中…」，而此后不会再有任务回包，
    // 状态就永久卡住了。真实 UI 里按钮已禁用，但 CLI / 自动化路径能踩到。
    if (!m_running) {
        return;
    }
    QString command;
    if (m_command == QLatin1String("find_large_files")) command = QStringLiteral("cancel_large_file_scan");
    else if (m_command == QLatin1String("scan_duplicates")) command = QStringLiteral("cancel_duplicate_scan");
    else if (m_command == QLatin1String("analyze_file_aging")) command = QStringLiteral("cancel_aging_scan");
    else if (m_command == QLatin1String("analyze_fragmentation")) command = QStringLiteral("cancel_fragmentation_scan");
    if (!command.isEmpty()) {
        auto *reply = m_api->command(command);
        reply->setProperty("action", "cancel_task");
        setPill(QStringLiteral("取消中…"), QStringLiteral("PillWarn"));
        m_summary->setText(QStringLiteral("已请求取消，等待扫描线程退出…"));
    }
}

void TaskPage::start()
{
    setPill(QStringLiteral("运行中"), QStringLiteral("PillInfo"));
    m_summary->setText(QStringLiteral("%1：正在启动…").arg(commandNoun(m_command)));
    clearResult();
    setRunning(true);
    updateEmptyState();
    m_output->clear();
    // 碎片化分析没有进度事件，只能给不确定态；其余三个有事件，先置 0 等第一条事件
    m_progress->setRange(0, 0);
    emit taskStarted();
    auto *reply = m_api->command(m_command, m_payload, 30 * 60 * 1000);
    reply->setProperty("action", "task_" + m_command);
}

void TaskPage::testRule()
{
    auto *reply = m_api->command("test_rule_pattern", {{"pattern", "*.tmp"}, {"test_path", "E:\\cache\\a.tmp"}});
    reply->setProperty("action", "test_rule_pattern");
}

void TaskPage::renderFileEntries(const QJsonArray &files)
{
    for (const auto &value : files) {
        const auto file = value.toObject();
        const QString path = file.value("path").toString();
        const QString name = file.value("name").toString().isEmpty() ? shortenPath(path)
                                                                     : file.value("name").toString();
        QString note;
        const QString category = file.value("file_category").toString();
        if (!category.isEmpty()) {
            note = fileCategoryLabel(category);
            const QString where = QFileInfo(path).path();
            if (!where.isEmpty()) {
                note += QStringLiteral(" · ") + shortenPath(where);
            }
        } else {
            note = QFileInfo(path).path().isEmpty() ? QStringLiteral("—") : shortenPath(QFileInfo(path).path());
        }
        appendRow(name, formatBytes(quint64(file.value("size_bytes").toDouble())), note);
        m_model->item(m_model->rowCount() - 1, 0)->setToolTip(path);
    }
    m_summary->setText(files.isEmpty() ? QStringLiteral("没有符合条件的文件")
                                       : QStringLiteral("共 %1 个文件").arg(files.size()));
}

void TaskPage::renderDuplicateGroups(const QJsonArray &groups)
{
    quint64 wasted = 0;
    for (const auto &value : groups) {
        const auto group = value.toObject();
        const auto files = group.value("files").toArray();
        const quint64 size = quint64(group.value("total_size_wasted").toDouble());
        wasted += size;
        const QString groupId = group.value("group_id").toString();
        QString note;
        if (!files.isEmpty()) {
            note = shortenPath(files.first().toObject().value("path").toString());
        }
        if (files.size() > 1) {
            note += QStringLiteral(" 等 %1 个文件").arg(files.size());
        }
        const int hardLinks = group.value("hard_link_count").toInt();
        if (hardLinks > 0) {
            note += QStringLiteral("（硬链接 %1）").arg(hardLinks);
        }
        appendRow(groupId.isEmpty() ? QStringLiteral("组") : groupId.left(12), formatBytes(size), note);
        m_model->item(m_model->rowCount() - 1, 0)->setToolTip(groupId);
    }
    m_summary->setText(groups.isEmpty() ? QStringLiteral("没有重复文件")
                                        : QStringLiteral("%1 组 · 可释放 %2")
                                              .arg(groups.size())
                                              .arg(formatBytes(wasted)));
}

void TaskPage::renderAgingBuckets(const QJsonArray &buckets)
{
    // AgingReport.buckets[] = {id,label,min_days,max_days,total_bytes,file_count}
    // 进度事件里的 buckets 结构相同，所以实时刷新与最终渲染共用这一份逻辑。
    clearResult();
    for (const auto &value : buckets) {
        const auto bucket = value.toObject();
        appendRow(bucket.value("label").toString(),
                  formatBytes(quint64(bucket.value("total_bytes").toDouble())),
                  QStringLiteral("%1 个文件").arg(bucket.value("file_count").toInt()));
    }
    updateEmptyState();
}

void TaskPage::renderAgingReport(const QJsonObject &report)
{
    const auto buckets = report.value("buckets").toArray();
    renderAgingBuckets(buckets);
    int bucketFiles = 0;
    for (const auto &value : buckets) {
        bucketFiles += value.toObject().value("file_count").toInt();
    }

    // AgingReport.zombie_files[] 是 FileEntry —— 单独列出来，用户最该看的是它们
    // （只有最终报告里才有，进度事件不带）
    const auto zombies = report.value("zombie_files").toArray();
    for (const auto &value : zombies) {
        const auto file = value.toObject();
        appendRow(file.value("name").toString(), formatBytes(quint64(file.value("size_bytes").toDouble())),
                  QStringLiteral("僵尸文件 · %1").arg(shortenPath(file.value("path").toString())));
    }

    if (m_model->rowCount() == 0) {
        m_summary->setText(QStringLiteral("没有可分析的文件"));
        return;
    }
    const double zombieBytes = report.value("zombies_total_size").toDouble();
    m_summary->setText(QStringLiteral("%1 个年龄段 · %2 个文件 · 僵尸文件 %3 个（%4）")
                           .arg(buckets.size())
                           .arg(bucketFiles)
                           .arg(zombies.size())
                           .arg(formatBytes(quint64(zombieBytes))));
}

void TaskPage::renderFragmentationReport(const QJsonObject &report)
{
    // FragmentationReport.top_files[] = {path,size_bytes,extent_count,cluster_size,fragmentation_ratio}
    const auto topFiles = report.value("top_files").toArray();
    for (const auto &value : topFiles) {
        const auto file = value.toObject();
        const double ratio = file.value("fragmentation_ratio").toDouble() * 100.0;
        appendRow(shortenPath(file.value("path").toString()),
                  formatBytes(quint64(file.value("size_bytes").toDouble())),
                  QStringLiteral("碎片率 %1% · %2 个片段")
                      .arg(ratio, 0, 'f', 1)
                      .arg(quint64(file.value("extent_count").toDouble())));
        m_model->item(m_model->rowCount() - 1, 0)->setToolTip(file.value("path").toString());
    }

    const double average = report.value("average_fragmentation").toDouble() * 100.0;
    const int high = report.value("high_fragmentation_files").toInt();
    const int analyzed = report.value("files_analyzed").toInt();
    const bool sampled = report.value("sampled").toBool();
    m_summary->setText(QStringLiteral("平均碎片率 %1% · 高碎片文件 %2 个 · 已分析 %3 个文件%4")
                           .arg(average, 0, 'f', 1)
                           .arg(high)
                           .arg(analyzed)
                           .arg(sampled ? QStringLiteral("（抽样）") : QString()));
}

void TaskPage::renderPayload(const QJsonValue &payload)
{
    clearResult();

    if (payload.isArray()) {
        const auto array = payload.toArray();
        if (m_command == QLatin1String("scan_duplicates")) {
            renderDuplicateGroups(array);
        } else {
            renderFileEntries(array);  // find_large_files
        }
    } else if (payload.isObject()) {
        const auto object = payload.toObject();
        if (m_command == QLatin1String("analyze_file_aging")) {
            renderAgingReport(object);
        } else if (m_command == QLatin1String("analyze_fragmentation")) {
            renderFragmentationReport(object);
        } else {
            // 没覆盖到的命令：不猜字段，保持表格为空，把原始 JSON 留给调试框
            m_summary->setText(QStringLiteral("该命令的返回结构尚未适配，请看「调试输出」"));
        }
    } else {
        m_summary->setText(QStringLiteral("未识别的返回结构，请看「调试输出」"));
    }

    updateEmptyState();
}

void TaskPage::handleResult(QNetworkReply *reply, const DeskApiClient::Result &result)
{
    const QString action = reply->property("action").toString();
    const bool isTaskReply = (action == "task_" + m_command);
    // cancel_task 的回复以前被这里挡掉了：取消请求本身是有回包的，
    // 挡掉之后连"取消失败"都看不到，UI 只能一直停在「运行中」。
    const bool isCancelReply = (action == QLatin1String("cancel_task"));
    if (!isTaskReply && !isCancelReply && action != QLatin1String("test_rule_pattern")) {
        return;
    }
    // 调试框始终留一份原始信封：表格渲染不出来时它是唯一线索（也是唯一的英文原文出处）
    m_output->appendPlainText(action + "  "
                              + QJsonDocument(result.envelope).toJson(QJsonDocument::Compact));

    if (isCancelReply) {
        // 取消请求的回包只反映"请求是否被接受"；任务是否真的停下要看任务回包。
        // 所以这里不改胶囊，等 task_ 的回复（那时 result.cancelled 为真）。
        if (!result.error.isEmpty()) {
            m_summary->setText(QStringLiteral("取消请求失败：%1").arg(humanizeError(result.error)));
        }
        return;
    }

    setRunning(false);

    if (result.cancelled) {
        setPill(QStringLiteral("已取消"), QStringLiteral("PillWarn"));
        // 取消/失败要把不确定态进度条收回到 0，否则"跑了一半的蓝条"会冻在那里
        m_progress->setRange(0, 100);
        m_progress->setValue(0);
        m_summary->setText(QStringLiteral("已取消，未生成结果"));
        emit taskFinished();
        return;
    }
    if (!result.error.isEmpty()) {
        setPill(QStringLiteral("失败"), QStringLiteral("PillDanger"));
        m_progress->setRange(0, 100);
        m_progress->setValue(0);
        // 英文原文只留在调试框里，界面上给中文
        m_summary->setText(QStringLiteral("失败：%1").arg(humanizeError(result.error)));
        emit taskFinished();
        return;
    }

    setPill(QStringLiteral("完成"), QStringLiteral("PillOK"));
    m_progress->setRange(0, 100);
    m_progress->setValue(100);
    emit taskFinished();
    renderPayload(result.envelope.value("payload"));
}

void TaskPage::handleEvent(const QString &kind, const QJsonObject &data)
{
    // 事件名称与字段名来自 src-tauri 的常量与结构体：
    //   large-file-progress      -> {dirs_processed, dirs_total, files_found, current_path}
    //   duplicate-scan-progress  -> {phase, files_processed, groups_found, current_path}
    //   aging-scan-progress      -> {files_processed, buckets, current_path}
    //   analyze_fragmentation    -> 没有进度事件
    // 这里必须用真实字段名：之前写的是 processed/total，而事件里从来没有这两个字段，
    // 所以进度条一直是 0、状态行一直是 "0/0"。
    // 事件名在两层里不一致：src-tauri 的常量是 "large-file-progress"，
    // 而 webd 的 /desktop/events 发出来的是 "large_files_progress"（实测抓包）。
    // 两种都认，避免上游改名后这里静默失效。
    // 任务已结束/已被取消：迟到的进度事件会把摘要重新写成"正在扫描…"，
    // 看起来像"取消了还在跑"。这里直接丢掉。
    if (!m_running) {
        return;
    }

    auto isKind = [&kind](const char *hyphen, const char *underscore) {
        return kind == QLatin1String(hyphen) || kind == QLatin1String(underscore);
    };

    if (m_command == QLatin1String("find_large_files")
        && isKind("large-file-progress", "large_files_progress")) {
        const int done = data.value("dirs_processed").toInt();
        const int total = data.value("dirs_total").toInt();
        const int found = data.value("files_found").toInt();
        const int processed = data.value("files_processed").toInt();
        if (qEnvironmentVariableIsSet("DISKPULSE_EVENT_LOG")) {
            QFile log(QString::fromUtf8(qgetenv("DISKPULSE_EVENT_LOG")));
            if (log.open(QIODevice::Append | QIODevice::Text)) {
                log.write(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toUtf8());
                log.write("," + QByteArray::number(processed) + "\n");
            }
        }
        if (total > 0) {
            m_progress->setRange(0, total);  // 唯一有总数的事件
            m_progress->setValue(qMin(done, total));
        }
        m_summary->setText(QStringLiteral("已扫描 %1 / %2 个目录 · 已处理 %3 个文件 · 命中 %4")
                               .arg(done)
                               .arg(total)
                               .arg(processed)
                               .arg(found));
    } else if (m_command == QLatin1String("scan_duplicates")
               && isKind("duplicate-scan-progress", "duplicates_progress")) {
        const int processed = data.value("files_processed").toInt();
        const int groups = data.value("groups_found").toInt();
        m_summary->setText(QStringLiteral("阶段：%1 · 已处理 %2 个文件 · 发现 %3 组")
                               .arg(data.value("phase").toString())
                               .arg(processed)
                               .arg(groups));
    } else if (m_command == QLatin1String("analyze_file_aging")
               && isKind("aging-scan-progress", "aging_progress")) {
        const int processed = data.value("files_processed").toInt();
        m_summary->setText(QStringLiteral("已处理 %1 个文件 · 正在统计年龄段…").arg(processed));
        // 整盘分析可能要几分钟；进度事件里已经带着当前的分桶结果，
        // 直接渲染出来，比让用户盯着一片空白强（表格是实时累计值）。
        renderAgingBuckets(data.value("buckets").toArray());
    }
    // 碎碎片化没有事件：保持"启动中…"的摘要与不确定态进度条，不假装有进度
}
