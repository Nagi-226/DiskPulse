#include "board_page.h"

#include "theme.h"

#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QShowEvent>
#include <QStyle>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace {

// 卡片标题（与总览页的"目录占比"同一风格）
QLabel *sectionLabel(const QString &text)
{
    auto *label = new QLabel(text);
    label->setObjectName(QStringLiteral("Section"));
    return label;
}

}  // namespace

BoardPage::BoardPage(DeskApiClient *api, QWidget *parent)
    : QWidget(parent), m_api(api), m_timer(new QTimer(this))
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(Theme::Spacing::L, Theme::Spacing::L, Theme::Spacing::L, Theme::Spacing::L);
    root->setSpacing(Theme::Spacing::M);

    // ---------------- 顶部：标题 + 连接 pill + 端口/按钮 ----------------
    auto *header = new QHBoxLayout;
    header->setSpacing(Theme::Spacing::S);

    auto *titleDot = new QLabel(QStringLiteral("\u25CF"));
    titleDot->setStyleSheet(QStringLiteral("color:%1;font-size:9px;").arg(Theme::Color::Cyan.name()));
    auto *title = new QLabel(QStringLiteral("板端状态"));
    title->setObjectName(QStringLiteral("AppTitle"));
    header->addWidget(titleDot);
    header->addWidget(title);
    header->addStretch();

    m_ports = new QComboBox;
    m_ports->setMinimumWidth(96);
    auto *connectButton = new QPushButton(QStringLiteral("连接"));
    connectButton->setProperty("variant", "primary");
    auto *disconnectButton = new QPushButton(QStringLiteral("断开"));
    disconnectButton->setProperty("variant", "default");
    m_status = new QLabel;
    setPill(QStringLiteral("未连接"), QStringLiteral("PillDanger"));

    header->addWidget(m_status);
    header->addWidget(m_ports);
    header->addWidget(connectButton);
    header->addWidget(disconnectButton);
    root->addLayout(header);

    // ---------------- 主体：左列 242px / 右列拉伸 ----------------
    auto *body = new QHBoxLayout;
    body->setSpacing(Theme::Spacing::M);

    auto *left = new QVBoxLayout;
    left->setSpacing(Theme::Spacing::M);

    // 内存卡（堆 / PSRAM 结构相同）
    const auto makeMemoryCard = [this](const QString &name, QLabel **pct, QLabel **detail,
                                       QLabel **note, QProgressBar **bar) -> QFrame * {
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("Card"));
        auto *layout = new QVBoxLayout(card);
        layout->setContentsMargins(Theme::Spacing::M, Theme::Spacing::S + 2,
                                   Theme::Spacing::M, Theme::Spacing::S + 2);
        layout->setSpacing(Theme::Spacing::XS + 2);

        auto *head = new QHBoxLayout;
        auto *cap = new QLabel(name);
        cap->setObjectName(QStringLiteral("MetricLabel"));
        auto *p = new QLabel(QStringLiteral("--"));
        p->setObjectName(QStringLiteral("MetricValue"));
        head->addWidget(cap);
        head->addStretch();
        head->addWidget(p);
        layout->addLayout(head);

        auto *progress = new QProgressBar;
        progress->setRange(0, 100);
        progress->setValue(0);
        progress->setTextVisible(false);
        progress->setFixedHeight(7);
        layout->addWidget(progress);

        auto *det = new QLabel(QStringLiteral("--"));
        det->setObjectName(QStringLiteral("Muted"));
        layout->addWidget(det);

        auto *nt = new QLabel(QStringLiteral("--"));
        nt->setObjectName(QStringLiteral("Subtle"));
        layout->addWidget(nt);

        *pct = p;
        *detail = det;
        *note = nt;
        *bar = progress;
        return card;
    };

    left->addWidget(makeMemoryCard(QStringLiteral("内部堆"), &m_heapPct, &m_heapLabel, &m_heapNote, &m_heapBar));
    left->addWidget(makeMemoryCard(QStringLiteral("PSRAM"), &m_psramPct, &m_psramLabel, &m_psramNote, &m_psramBar));

    // Flash 分区卡
    auto *flashCard = new QFrame;
    flashCard->setObjectName(QStringLiteral("Card"));
    auto *flashLayout = new QVBoxLayout(flashCard);
    flashLayout->setContentsMargins(Theme::Spacing::M, Theme::Spacing::S + 2,
                                    Theme::Spacing::M, Theme::Spacing::S + 2);
    flashLayout->setSpacing(Theme::Spacing::XS);
    flashLayout->addWidget(sectionLabel(QStringLiteral("Flash 分区")));
    m_flash = new QTableWidget(0, 2);
    m_flash->setHorizontalHeaderLabels({QStringLiteral("分区"), QStringLiteral("容量")});
    m_flash->horizontalHeader()->setVisible(false);
    m_flash->verticalHeader()->setVisible(false);
    m_flash->setShowGrid(false);
    m_flash->setFrameShape(QFrame::NoFrame);
    m_flash->setSelectionMode(QAbstractItemView::NoSelection);
    m_flash->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_flash->verticalHeader()->setDefaultSectionSize(22);
    m_flash->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    flashLayout->addWidget(m_flash, 1);
    m_flashNote = new QLabel(QStringLiteral("非文件系统分区无占用数据源，仅列容量"));
    m_flashNote->setObjectName(QStringLiteral("Subtle"));
    m_flashNote->setWordWrap(true);
    flashLayout->addWidget(m_flashNote);
    left->addWidget(flashCard, 1);

    auto *leftWrap = new QWidget;
    leftWrap->setLayout(left);
    leftWrap->setFixedWidth(242);
    body->addWidget(leftWrap, 0);

    auto *right = new QVBoxLayout;
    right->setSpacing(Theme::Spacing::M);

    // 任务栈卡
    auto *taskCard = new QFrame;
    taskCard->setObjectName(QStringLiteral("Card"));
    auto *taskLayout = new QVBoxLayout(taskCard);
    taskLayout->setContentsMargins(Theme::Spacing::M, Theme::Spacing::S + 2,
                                   Theme::Spacing::M, Theme::Spacing::S + 2);
    taskLayout->setSpacing(Theme::Spacing::XS);

    auto *taskHead = new QHBoxLayout;
    taskHead->addWidget(sectionLabel(QStringLiteral("任务栈余量")));
    taskHead->addStretch();
    m_taskCount = new QLabel(QStringLiteral("-- 个任务"));
    m_taskCount->setObjectName(QStringLiteral("Subtle"));
    taskHead->addWidget(m_taskCount);
    taskLayout->addLayout(taskHead);

    m_tasks = new QTableWidget(0, 2);
    m_tasks->setHorizontalHeaderLabels({QStringLiteral("任务"), QStringLiteral("余量")});
    m_tasks->horizontalHeader()->setFont(Theme::fontTableHeader());
    m_tasks->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_tasks->horizontalHeader()->setStretchLastSection(false);
    m_tasks->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_tasks->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    m_tasks->horizontalHeader()->resizeSection(1, 72);
    m_tasks->verticalHeader()->setVisible(false);
    m_tasks->verticalHeader()->setDefaultSectionSize(Theme::Metrics::TableRowHeight);
    m_tasks->setShowGrid(false);
    m_tasks->setFrameShape(QFrame::NoFrame);
    m_tasks->setSelectionMode(QAbstractItemView::NoSelection);
    m_tasks->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_tasks->setAlternatingRowColors(true);
    taskLayout->addWidget(m_tasks, 1);

    auto *taskNote = new QLabel(QStringLiteral("阈值：低于 1024 B 标红 · 低于 2048 B 标黄"));
    taskNote->setObjectName(QStringLiteral("Subtle"));
    taskLayout->addWidget(taskNote);
    right->addWidget(taskCard, 1);

    // 底部三张小卡
    auto *cards = new QHBoxLayout;
    cards->setSpacing(Theme::Spacing::M);
    const auto makeSmallCard = [](const QString &caption, QLabel **valueOut) -> QFrame * {
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("Card"));
        auto *layout = new QVBoxLayout(card);
        layout->setContentsMargins(Theme::Spacing::M, Theme::Spacing::S, Theme::Spacing::M, Theme::Spacing::S);
        layout->setSpacing(2);
        auto *cap = new QLabel(caption);
        cap->setObjectName(QStringLiteral("MetricLabel"));
        auto *val = new QLabel(QStringLiteral("-"));
        val->setObjectName(QStringLiteral("Muted"));
        layout->addWidget(cap);
        layout->addWidget(val);
        *valueOut = val;
        return card;
    };
    cards->addWidget(makeSmallCard(QStringLiteral("SD 卡 / 文件"), &m_fileCard));
    cards->addWidget(makeSmallCard(QStringLiteral("串口"), &m_portCard));
    QLabel *frameCard = nullptr;
    cards->addWidget(makeSmallCard(QStringLiteral("帧格式"), &frameCard));
    frameCard->setText(QStringLiteral("u32BE + JSON"));
    right->addLayout(cards);

    body->addLayout(right, 1);
    root->addLayout(body, 1);

    connect(connectButton, &QPushButton::clicked, this, &BoardPage::connectBoard);
    connect(disconnectButton, &QPushButton::clicked, this, &BoardPage::disconnectBoard);
    connect(m_timer, &QTimer::timeout, this, &BoardPage::requestStatus);
    connect(m_api, &DeskApiClient::finished, this, &BoardPage::handleResult);
    m_timer->setInterval(1000);
    // sidecar 还没就绪时枚举会失败，交给 handleResult 重试
    listPorts();
}

void BoardPage::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (m_ports->count() == 0) {
        m_portRetries = 0;
        listPorts();
    }
}

void BoardPage::setPill(const QString &text, const QString &variant)
{
    m_status->setText(text);
    m_status->setObjectName(variant);
    m_status->style()->unpolish(m_status);
    m_status->style()->polish(m_status);
}

void BoardPage::listPorts()
{
    auto *reply = m_api->command("board_list_ports");
    reply->setProperty("action", "board_list_ports");
}

void BoardPage::connectBoard()
{
    const QString port = m_ports->currentText();
    if (port.isEmpty()) {
        setPill(QStringLiteral("无可用串口"), QStringLiteral("PillDanger"));
        return;
    }
    auto *reply = m_api->command("board_connect", {{"port", port}, {"baud", 115200}});
    reply->setProperty("action", "board_connect");
    setPill(QStringLiteral("连接 %1 中…").arg(port), QStringLiteral("PillInfo"));
}

void BoardPage::disconnectBoard()
{
    m_timer->stop();
    m_connected = false;
    m_statusInFlight = false;
    auto *reply = m_api->command("board_disconnect");
    reply->setProperty("action", "board_disconnect");
    setPill(QStringLiteral("已断开"), QStringLiteral("PillDanger"));
}

void BoardPage::requestStatus()
{
    if (!m_connected || m_statusInFlight) {
        return;
    }
    m_statusInFlight = true;
    auto *reply = m_api->command("board_get_status", {}, 3000);
    reply->setProperty("action", "board_get_status");
}

QString BoardPage::bytes(quint64 value)
{
    if (value >= 1048576) {
        return QString::number(double(value) / 1048576.0, 'f', 1) + " MiB";
    }
    return QString::number(double(value) / 1024.0, 'f', 1) + " KiB";
}

void BoardPage::renderStatus(const QJsonObject &status)
{
    const auto renderMemory = [this](const QJsonObject &memory, QLabel *pct, QLabel *detail,
                                     QLabel *note, QProgressBar *bar) {
        const quint64 total = quint64(memory.value("total").toDouble());
        const quint64 free = quint64(memory.value("free").toDouble());
        const quint64 largest = quint64(memory.value("largest_free_block").toDouble());
        const quint64 used = total > free ? total - free : 0;
        const int usedPercent = total > 0 ? int(used * 100 / total) : 0;

        pct->setText(QStringLiteral("%1%").arg(usedPercent));
        // 颜色即判据：与设计规范一致（<50 绿 / 50-75 黄 / >75 红）
        const QString variant = usedPercent >= 75 ? QStringLiteral("MetricDanger")
                              : usedPercent >= 50 ? QStringLiteral("MetricWarn")
                                                  : QStringLiteral("MetricOK");
        pct->setObjectName(variant);
        pct->style()->unpolish(pct);
        pct->style()->polish(pct);

        detail->setText(QStringLiteral("已用 %1 / 余 %2").arg(bytes(used), bytes(free)));
        note->setText(QStringLiteral("最大连续块 %1").arg(bytes(largest)));

        bar->setRange(0, 100);
        bar->setValue(usedPercent);
    };

    renderMemory(status.value("heap").toObject(), m_heapPct, m_heapLabel, m_heapNote, m_heapBar);
    const auto psram = status.value("psram");
    if (psram.isObject()) {
        renderMemory(psram.toObject(), m_psramPct, m_psramLabel, m_psramNote, m_psramBar);
    }

    // Flash：压缩成"分区 / 容量"两列
    const auto flash = status.value("flash").toArray();
    m_flash->setRowCount(flash.size());
    for (int i = 0; i < flash.size(); ++i) {
        const auto partition = flash[i].toObject();
        auto *name = new QTableWidgetItem(partition.value("name").toString());
        auto *size = new QTableWidgetItem(bytes(quint64(partition.value("size").toDouble())));
        size->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        m_flash->setItem(i, 0, name);
        m_flash->setItem(i, 1, size);
    }

    // 任务：按栈余升序，最紧张的排最前
    const auto taskArray = status.value("tasks").toArray();
    QList<QJsonValue> tasks;
    tasks.reserve(taskArray.size());
    for (const auto &task : taskArray) {
        tasks.append(task);
    }
    std::sort(tasks.begin(), tasks.end(), [](const QJsonValue &a, const QJsonValue &b) {
        return a.toObject().value("high_water_mark").toDouble()
             < b.toObject().value("high_water_mark").toDouble();
    });
    m_tasks->setRowCount(tasks.size());
    for (int i = 0; i < tasks.size(); ++i) {
        const auto task = tasks[i].toObject();
        const int watermark = task.value("high_water_mark").toInt();
        auto *name = new QTableWidgetItem(task.value("name").toString());
        auto *value = new QTableWidgetItem(QString::number(watermark));
        value->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        value->setFont(Theme::fontMono());
        if (watermark < 1024) {
            name->setForeground(Theme::Color::Danger);
            value->setForeground(Theme::Color::Danger);
        } else if (watermark < 2048) {
            name->setForeground(Theme::Color::Warning);
            value->setForeground(Theme::Color::Warning);
        } else {
            value->setForeground(Theme::Color::TextSecondary);
        }
        m_tasks->setItem(i, 0, name);
        m_tasks->setItem(i, 1, value);
    }
    m_taskCount->setText(QStringLiteral("%1 个任务").arg(tasks.size()));

    const auto files = status.value("files").toArray();
    m_fileCard->setText(files.isEmpty()
                            ? QStringLiteral("未挂载 · 0 项")
                            : QStringLiteral("%1 项").arg(files.size()));
    m_portCard->setText(m_ports->currentText().isEmpty() ? QStringLiteral("-") : m_ports->currentText());

    setPill(QStringLiteral("%1 · 115200 · 1 s").arg(m_ports->currentText()),
            QStringLiteral("PillOK"));
}

void BoardPage::handleResult(QNetworkReply *reply, const DeskApiClient::Result &result)
{
    const QString action = reply->property("action").toString();
    if (action == "board_list_ports") {
        if (result.error.isEmpty()) {
            m_portRetries = 0;
            m_ports->clear();
            const auto ports = result.envelope.value("payload").toArray();
            for (const auto &value : ports) {
                m_ports->addItem(value.toString());
            }
            // 不硬编码端口号：CH340 状态口通常是后枚举出来的那个，
            // 所以默认选列表最后一项；控制台口（原生 USB）一般编号更小。
            if (m_ports->count() > 0) {
                m_ports->setCurrentIndex(m_ports->count() - 1);
                if (!m_connected) {
                    setPill(QStringLiteral("未连接"), QStringLiteral("PillDanger"));
                }
            } else if (!m_connected) {
                // 空列表是合法结果（板子没插），不是错误，所以不重试
                setPill(QStringLiteral("未检测到串口"), QStringLiteral("PillDanger"));
            }
        } else if (m_portRetries < 10) {
            // sidecar 启动中或刚重启：退避重试，不要一次失败就永远空白
            ++m_portRetries;
            QTimer::singleShot(1000, this, &BoardPage::listPorts);
        }
        return;
    }
    if (action == "board_connect") {
        if (result.error.isEmpty()) {
            m_connected = true;
            setPill(QStringLiteral("已连接，等待状态帧…"), QStringLiteral("PillInfo"));
            m_timer->start();
            requestStatus();
        } else {
            m_connected = false;
            setPill(QStringLiteral("连接失败"), QStringLiteral("PillDanger"));
        }
        return;
    }
    if (action == "board_get_status") {
        m_statusInFlight = false;
        if (result.error.isEmpty()) {
            renderStatus(result.envelope.value("payload").toObject());
        } else if (result.error.contains("no status frame received yet")) {
            setPill(QStringLiteral("已连接，等待下一帧…"), QStringLiteral("PillInfo"));
        } else {
            m_connected = false;
            m_timer->stop();
            setPill(QStringLiteral("连接中断"), QStringLiteral("PillDanger"));
        }
    }
}
