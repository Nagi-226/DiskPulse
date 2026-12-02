#include "main_window.h"

#include "board_page.h"
#include "cleanup_page.h"
#include "directory_table_page.h"
#include "drive_ring_widget.h"
#include "task_page.h"
#include "rule_page.h"
#include "theme.h"
#include "errortext.h"
#include "treemap_widget.h"

#include <QCloseEvent>
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonArray>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPixmap>
#include <QProgressBar>
#include <QPushButton>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyle>
#include <QVBoxLayout>

namespace {

// 指标卡里"数字大、单位小"的富文本排版。
// QSS 只能给整个 QLabel 一个字号，所以这里用 span 覆盖。
// numberColor 让数字本身承担严重度语义，脚注保持中性，避免"事实被读成警告"。
// 底栏的错误文案同样不能直接透传英文；原文仍保留在页面调试框里。
// 错误文案映射统一走 ui/errortext.h 的 humanizeError()
// （原先 main_window / task_page / cleanup_page 各有一份拷贝，已实际漂移）。

QString metricValueHtml(const QString &number, const QString &unit, const QString &numberColor)
{
    // 单位颜色也走令牌：这里原来写死 #94a3b8，与 Theme::Color::TextSecondary 是同一个值，
    // 但主题一改就会漏改（X-6）。
    const QString unitColor = Theme::Color::TextSecondary.name();
    return QStringLiteral(
               "<span style=\"font-family:'Cascadia Mono','Consolas',monospace;"
               "font-size:20px;font-weight:500;color:%1;\">%2</span>"
               "<span style=\"font-family:'Microsoft YaHei UI';font-size:12px;"
               "color:%3;\">&nbsp;%4</span>")
        .arg(numberColor, number, unitColor, unit);
}

// 侧栏圆点图标：未选中用静音色，选中用亮靛蓝（QIcon 的 Selected 态自动切换）
QPixmap dotPixmap(const QColor &color, int size = 8)
{
    QPixmap pm(size, size);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.drawRoundedRect(QRectF(1, 1, size - 2, size - 2), 1.5, 1.5);
    return pm;
}

}  // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent), m_poller(new EventPoller(&m_api, this))
{
    // 必须放在**任何页面构造之前**：CleanupPage/RulePage/BoardPage 的构造函数里
    // 就会立刻发请求（preview_cleanup / get_rules / board_list_ports），
    // 那时 client 若还是默认端口，这三条会打到没人监听的 19742 上 → Connection refused。
    if (m_sidecar.port() != 0) {
        m_api.setPort(m_sidecar.port());
    }
    setWindowTitle(QStringLiteral("DiskPulse"));
    setMinimumSize(Theme::Metrics::MinWindowWidth, Theme::Metrics::MinWindowHeight);
    m_api.setSessionToken(m_sidecar.sessionToken());

    // ---------------- 顶栏：品牌 + 盘符 + 主操作 ----------------
    auto *topBar = new QWidget;
    topBar->setObjectName(QStringLiteral("TopBar"));
    topBar->setFixedHeight(Theme::Metrics::TopBarHeight);
    auto *topLayout = new QHBoxLayout(topBar);
    topLayout->setContentsMargins(Theme::Spacing::L, 0, Theme::Spacing::L, 0);
    topLayout->setSpacing(Theme::Spacing::S);

    auto *brandDot = new QLabel(QStringLiteral("\u25CF"));
    brandDot->setStyleSheet(QStringLiteral("color:%1;font-size:9px;").arg(Theme::Color::Accent.name()));
    auto *brandTitle = new QLabel(QStringLiteral("DiskPulse"));
    brandTitle->setObjectName(QStringLiteral("AppTitle"));
    auto *brandVersion = new QLabel(QStringLiteral("v0.9.3"));
    brandVersion->setObjectName(QStringLiteral("AppVersion"));
    topLayout->addWidget(brandDot);
    topLayout->addWidget(brandTitle);
    topLayout->addWidget(brandVersion);
    topLayout->addSpacing(Theme::Spacing::L);
    topLayout->addStretch();

    m_driveCombo = new QComboBox;
    m_driveCombo->setMinimumWidth(150);
    m_scanButton = new QPushButton(QStringLiteral("开始扫描"));
    m_scanButton->setProperty("variant", "primary");  // 全屏唯一主按钮
    m_cancelButton = new QPushButton(QStringLiteral("取消"));
    m_cancelButton->setProperty("variant", "ghost");
    topLayout->addWidget(m_driveCombo);
    topLayout->addWidget(m_scanButton);
    topLayout->addWidget(m_cancelButton);

    // ---------------- 侧栏 ----------------
    auto *nav = new QListWidget;
    nav->setObjectName(QStringLiteral("Nav"));
    nav->setFixedWidth(Theme::Metrics::SidebarWidth);
    nav->setFrameShape(QFrame::NoFrame);
    nav->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    nav->addItems({QStringLiteral("总览"), QStringLiteral("清理"), QStringLiteral("大文件"),
                   QStringLiteral("重复文件"), QStringLiteral("年龄分析"), QStringLiteral("碎片化"),
                   QStringLiteral("规则"), QStringLiteral("板端")});
    // 每项前面一个小圆点：未选中静音、选中变亮靛蓝（QIcon 的 Selected 态自动切换）
    {
        QIcon pageDot;
        pageDot.addPixmap(dotPixmap(Theme::Color::TextMuted), QIcon::Normal);
        pageDot.addPixmap(dotPixmap(Theme::Color::AccentLight), QIcon::Selected);
        QIcon boardDot;
        boardDot.addPixmap(dotPixmap(Theme::Color::Cyan), QIcon::Normal);
        boardDot.addPixmap(dotPixmap(Theme::Color::Cyan), QIcon::Selected);
        for (int i = 0; i < nav->count(); ++i) {
            nav->item(i)->setIcon(i == 7 ? boardDot : pageDot);
        }
    }
    nav->setCurrentRow(0);  // 默认选中"总览"，否则没有靛蓝竖条，看起来像没选中任何页

    // ---------------- 页面栈 ----------------
    m_pages = new QStackedWidget;

    // 总览页：可视化卡 + 目录卡（两层，不再嵌套）
    auto *dashboard = new QWidget;
    auto *layout = new QVBoxLayout(dashboard);
    layout->setContentsMargins(Theme::Spacing::L, Theme::Spacing::L, Theme::Spacing::L, Theme::Spacing::L);
    layout->setSpacing(Theme::Spacing::M);

    // 三张指标卡：与设计图一致，占满一行
    auto *metricRow = new QHBoxLayout;
    metricRow->setSpacing(Theme::Spacing::M);
    auto makeMetricCard = [](const QString &caption, QLabel **value, QLabel **note) -> QFrame * {
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("Card"));
        card->setMinimumHeight(86);          // 三张卡等高，避免被内容压扁
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto *cardLayout = new QVBoxLayout(card);
        cardLayout->setContentsMargins(Theme::Spacing::M, Theme::Spacing::M - 2,
                                       Theme::Spacing::M, Theme::Spacing::M - 2);
        cardLayout->setSpacing(2);
        auto *cap = new QLabel(caption);
        cap->setObjectName(QStringLiteral("MetricLabel"));
        auto *val = new QLabel(QStringLiteral("--"));
        val->setObjectName(QStringLiteral("MetricValue"));
        auto *nt = new QLabel(QString());
        nt->setObjectName(QStringLiteral("MetricOK"));
        cardLayout->addWidget(cap);
        cardLayout->addWidget(val);
        cardLayout->addWidget(nt);
        cardLayout->addStretch();
        *value = val;
        *note = nt;
        return card;
    };
    // 三张卡等宽（stretch=1），否则宽度会随文字长度变化而不齐
    metricRow->addWidget(makeMetricCard(QStringLiteral("已用空间"), &m_metricUsed, &m_metricUsedNote), 1);
    metricRow->addWidget(makeMetricCard(QStringLiteral("可用空间"), &m_metricFree, &m_metricFreeNote), 1);
    metricRow->addWidget(makeMetricCard(QStringLiteral("使用率"), &m_metricUsage, &m_metricUsageNote), 1);
    layout->addLayout(metricRow);

    // 左侧容量环卡（窄）+ 右侧目录占比卡（拉伸）
    auto *vizRow = new QHBoxLayout;
    vizRow->setSpacing(Theme::Spacing::M);

    auto *ringCard = new QFrame;
    ringCard->setObjectName(QStringLiteral("Card"));
    ringCard->setFixedWidth(190);
    auto *ringLayout = new QVBoxLayout(ringCard);
    ringLayout->setContentsMargins(Theme::Spacing::S, Theme::Spacing::S, Theme::Spacing::S, Theme::Spacing::S);
    m_ring = new DriveRingWidget;
    m_ring->setMinimumSize(0, 0);        // 交给布局，圆环内部按短边取正方形
    m_ring->setMinimumHeight(132);
    ringLayout->addWidget(m_ring, 1);
    vizRow->addWidget(ringCard, 0);

    auto *treemapCard = new QFrame;
    treemapCard->setObjectName(QStringLiteral("Card"));
    auto *treeLayout = new QVBoxLayout(treemapCard);
    treeLayout->setContentsMargins(Theme::Spacing::M, Theme::Spacing::S, Theme::Spacing::M, Theme::Spacing::S);
    treeLayout->setSpacing(Theme::Spacing::XS);
    auto *treeTitle = new QLabel(QStringLiteral("目录占比"));
    treeTitle->setObjectName(QStringLiteral("Section"));
    m_treemap = new TreemapWidget;
    treeLayout->addWidget(treeTitle);
    treeLayout->addWidget(m_treemap, 1);
    vizRow->addWidget(treemapCard, 1);

    layout->addLayout(vizRow, 3);   // 参考图里环卡接近方形：可视化区不能过分拉高

    auto *tableCard = new QFrame;
    tableCard->setObjectName(QStringLiteral("Card"));
    auto *tableLayout = new QVBoxLayout(tableCard);
    tableLayout->setContentsMargins(1, 1, 1, 1);
    m_tablePage = new DirectoryTablePage;
    tableLayout->addWidget(m_tablePage);
    layout->addWidget(tableCard, 4);

    m_pages->addWidget(dashboard);
    m_cleanupPage = new CleanupPage(&m_api);
    m_pages->addWidget(m_cleanupPage);
    auto addTask = [this](const QString &title, const QString &command, const QJsonObject &payload) {
        auto *page = new TaskPage(&m_api, title, command, payload);
        m_taskPages.append(page);
        m_pages->addWidget(page);
        connect(m_poller, &EventPoller::eventReceived, page, &TaskPage::handleEvent);
        // 任务期间底栏归任务页；任务一结束就收回空闲态。
        // 不这么做的话：任务的事件洪水会让 EventPoller 判 seq 断档 -> gapDetected ->
        // 自动 startScan() 重扫整盘，底栏被"正在读取…"占住、进度条留一段填充，
        // 看起来像"取消了还在跑"。
        connect(page, &TaskPage::taskStarted, this, [this] {
            m_taskActive = true;
            // 服务已经恢复、任务正常起来了：底栏不该还挂着"请重试"
            if (m_ready) {
                m_serviceInterrupted = false;
                m_status->setText(QStringLiteral("服务就绪"));
            }
        });
        connect(page, &TaskPage::taskFinished, this, [this] {
            m_taskActive = false;
            m_progress->setRange(0, 100);
            m_progress->setValue(0);
            m_status->setText(QStringLiteral("就绪"));
        });
    };
    addTask("Find large files", "find_large_files", {{"drive", "D"}, {"min_size", 1073741824.0}, {"limit", 100}});
    addTask("Scan duplicates", "scan_duplicates", {{"drive", "D"}, {"min_size", 1048576.0}});
    addTask("Analyze aging", "analyze_file_aging", {{"drive", "D"}});
    addTask("Analyze fragmentation", "analyze_fragmentation", {{"drive", "D"}});
    m_rulePage = new RulePage(&m_api);
    m_pages->addWidget(m_rulePage);
    m_boardPage = new BoardPage(&m_api);
    m_pages->addWidget(m_boardPage);
    // ---------------- 底栏：状态 + 进度 ----------------
    auto *bottomBar = new QWidget;
    bottomBar->setObjectName(QStringLiteral("StatusBar"));
    bottomBar->setFixedHeight(Theme::Metrics::StatusBarHeight);
    auto *bottomLayout = new QHBoxLayout(bottomBar);
    bottomLayout->setContentsMargins(Theme::Spacing::L, 0, Theme::Spacing::L, 0);
    bottomLayout->setSpacing(Theme::Spacing::M);
    m_status = new QLabel(QStringLiteral("正在启动服务…"));
    m_status->setObjectName(QStringLiteral("Muted"));
    m_progress = new QProgressBar;
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    m_progress->setFixedWidth(200);
    m_progress->setTextVisible(false);
    m_restartTestButton = new QPushButton(QStringLiteral("重启服务"));
    m_restartTestButton->setProperty("variant", "ghost");
    bottomLayout->addWidget(m_status, 1);
    bottomLayout->addWidget(m_progress);
    bottomLayout->addWidget(m_restartTestButton);

    // ---------------- 组装：顶栏 / 主体 / 底栏 ----------------
    auto *central = new QWidget;
    auto *rootLayout = new QVBoxLayout(central);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);
    rootLayout->addWidget(topBar);

    auto *bodyLayout = new QHBoxLayout;
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(0);
    bodyLayout->addWidget(nav);
    bodyLayout->addWidget(m_pages, 1);
    rootLayout->addLayout(bodyLayout, 1);

    rootLayout->addWidget(bottomBar);
    setCentralWidget(central);

    connect(nav, &QListWidget::currentRowChanged, m_pages, &QStackedWidget::setCurrentIndex);
    // 反向同步：程序化切页（showCleanup/showTask/showBoard…，以及 CLI 自测入口）只改
    // m_pages，侧栏高亮会停在「总览」。补一条 pages -> nav，两边就一致了。
    // 不会来回震荡：把 nav 设成它已经在的行不会发 currentRowChanged，
    // 把 pages 设成它已经是的那页也不会发 currentChanged。
    connect(m_pages, &QStackedWidget::currentChanged, nav, [nav](int index) {
        if (index >= 0 && index < nav->count() && nav->currentRow() != index) {
            nav->setCurrentRow(index);
        }
    });
    // 顶栏「开始扫描」只有在总览页才是主按钮：清理页有「执行清理」、任务页有「开始」，
    // 同屏两个靛蓝实心按钮违反"每屏唯一主按钮"。切页时同步它的 variant。
    auto syncTopBarPrimary = [this](int index) {
        const bool onDashboard = (index == 0);
        m_scanButton->setProperty("variant", onDashboard ? "primary" : "default");
        m_scanButton->style()->unpolish(m_scanButton);
        m_scanButton->style()->polish(m_scanButton);
    };
    connect(m_pages, &QStackedWidget::currentChanged, this, syncTopBarPrimary);
    syncTopBarPrimary(m_pages->currentIndex());  // 首屏就得是 primary，不能等第一次切页
    connect(m_scanButton, &QPushButton::clicked, this, &MainWindow::startScan);
    connect(m_cancelButton, &QPushButton::clicked, this, &MainWindow::cancelScan);
    connect(m_restartTestButton, &QPushButton::clicked, this, [this] {
        m_ready = false;
        m_status->setText(QStringLiteral("服务已终止，等待重启…"));
        m_sidecar.killForTest();
    });
    connect(m_driveCombo, &QComboBox::currentTextChanged, this, [this](const QString &drive) {
        m_currentDrive = drive;
        // 清理页也要跟着换盘：它的「预览」扫的是当前盘
        if (m_cleanupPage != nullptr) {
            m_cleanupPage->setDrive(drive);
        }
        loadDriveMeta();
    });
    connect(m_treemap, &TreemapWidget::directoryActivated, this, &MainWindow::scanDirectory);
    connect(&m_sidecar, &SidecarManager::processStarted, this, &MainWindow::waitForHealth);
    connect(&m_sidecar, &SidecarManager::stopped, this, [this] {
        // 服务没了：底栏必须立刻反映，否则会出现"任务失败 + 底栏服务就绪"的自相矛盾。
        m_status->setText(QStringLiteral("服务已停止，正在重启…"));
        m_ready = false;
        m_serviceInterrupted = true;
        // **不要**立刻判任务失败：sidecar 通常 1 秒内就自动重启，此时任务多半还健康
        // （实测：立刻判失败会把一个正常推进的任务打死，界面永久停在 6/147）。
        // 给 5 秒宽限，届时服务仍未恢复才兜底强制失败。
        QTimer::singleShot(5000, this, [this] {
            if (m_sidecar.isRunning() || m_ready) {
                return;   // 已恢复：让任务自己的回包/事件驱动状态
            }
            for (TaskPage *page : m_taskPages) {
                page->setServiceUnavailable();
            }
        });
    });
    connect(&m_sidecar, &SidecarManager::restartScheduled, this, [this](int delayMs) {
        m_ready = false;
        m_status->setText(QStringLiteral("服务已停止，%1 毫秒后重启").arg(delayMs));
    });
    connect(&m_api, &DeskApiClient::finished, this, &MainWindow::handleResult);
    connect(m_poller, &EventPoller::eventReceived, this, [this](const QString &kind, const QJsonObject &data) {
        if (m_taskActive) {
            return;  // 底栏此时属于任务页，别被盘扫描的进度覆盖
        }
        if (kind == "scan_progress") {
            // 盘扫描进度只在总览页驱动底栏。任务页有自己的进度区：
            // 任务期间 gapDetected 会触发后台重扫，那种"没人发起的扫描"不该
            // 把任务页底栏抢成"正在读取…"（取消后看起来像还在跑）。
            if (m_pages->currentIndex() != 0) {
                return;
            }
            const auto progress = scanProgressFromJson(data);
            m_progress->setRange(0, qMax(progress.total, 1));
            m_progress->setValue(qMin(progress.processed, progress.total));
            // phase 是后端枚举（ScanPhase 序列化成 walking / streaming），
            // 直接拼进状态栏就是 "streaming D:\AppData" 这种英文外泄。
            QString phaseLabel = progress.phase;
            if (phaseLabel == QLatin1String("walking")) {
                phaseLabel = QStringLiteral("正在扫描");
            } else if (phaseLabel == QLatin1String("streaming")) {
                phaseLabel = QStringLiteral("正在读取");
            }
            m_status->setText(QStringLiteral("%1 %2").arg(phaseLabel, progress.currentPath));
        }
    });
    connect(m_poller, &EventPoller::gapDetected, this, [this](quint64 expected, quint64 actual) {
        if (m_taskActive) {
            // 断档是任务的事件洪水造成的，不是"扫描状态丢了"；
            // 这时候重扫整盘既跟任务抢 IO，又会把底栏抢过去。
            return;
        }
        if (m_pages->currentIndex() != 0) {
            // 自动重扫只服务总览页。任务页上不该因为它把底栏改成"正在扫描 D"
            // ——取消之后用户看到"还在扫描"，就是这条路径造成的。
            return;
        }
        m_status->setText(QStringLiteral("事件流中断 %1→%2，正在刷新扫描状态").arg(expected).arg(actual));
        if (!m_currentDrive.isEmpty() && !m_busy) {
            startScan();
        }
    });
    setBusy(false);
    m_sidecar.start();
}

MainWindow::~MainWindow() = default;

void MainWindow::closeEvent(QCloseEvent *event)
{
    m_poller->stop();
    m_sidecar.stop();
    event->accept();
}

void MainWindow::waitForHealth()
{
    // 端口必须在这里同步一次：launch() 里探端口是同步完成的，
    // 所以 processStarted 之后 m_sidecar.port() 已经有值。
    // 探不到时（0）保持默认 19742，不要传 0 进去把 URL 弄坏。
    if (m_sidecar.port() != 0) {
        m_api.setPort(m_sidecar.port());
    }
    // 换了一个新 sidecar 进程 ⇒ 它的事件序号从 1 重新开始，
    // 旧游标（比如 since=8）会让服务端永远回 events=0。
    const int generation = m_sidecar.generation();
    if (generation != m_lastSidecarGeneration) {
        m_lastSidecarGeneration = generation;
        m_poller->resetCursor();
    }
    auto *reply = m_api.health();
    reply->setProperty("action", "health");
    m_status->setText(QStringLiteral("等待服务就绪…"));
}

void MainWindow::loadDrives()
{
    auto *reply = m_api.command("list_drives");
    reply->setProperty("action", "list_drives");
}

void MainWindow::loadDriveMeta()
{
    if (m_currentDrive.isEmpty()) {
        return;
    }
    auto *reply = m_api.command("scan_drive_meta", {{"drive", m_currentDrive}});
    reply->setProperty("action", "drive_meta");
}

void MainWindow::startScan()
{
    if (m_currentDrive.isEmpty() || m_currentDrive == "C" || m_currentDrive == "C:") {
        m_status->setText(QStringLiteral("验证版请选择非 C 盘"));
        return;
    }
    setBusy(true);
    auto *reply = m_api.command("scan_drive_dirs", {{"drive", m_currentDrive}}, 30 * 60 * 1000);
    reply->setProperty("action", "scan_dirs");
    m_status->setText(QStringLiteral("正在扫描 ") + m_currentDrive);
}

void MainWindow::scanDirectory(const QString &path)
{
    if (m_busy) {
        return;
    }
    setBusy(true);
    auto *reply = m_api.command("scan_directory", {{"path", path}}, 30 * 60 * 1000);
    reply->setProperty("action", "scan_directory");
    m_status->setText(QStringLiteral("正在扫描 ") + path);
}

void MainWindow::cancelScan()
{
    if (!m_busy) {
        return;
    }
    m_status->setText(QStringLiteral("正在取消…"));
    auto *reply = m_api.cancelScan();
    reply->setProperty("action", "cancel");
}

void MainWindow::setBusy(bool busy)
{
    m_busy = busy;
    m_scanButton->setEnabled(!busy);
    m_cancelButton->setEnabled(busy);
    m_poller->setBusy(busy);
}

void MainWindow::handleResult(QNetworkReply *reply, const DeskApiClient::Result &result)
{
    const QString action = reply->property("action").toString();
    if (action == "health") {
        if (result.error.isEmpty()) {
            if (!m_ready) {
                m_ready = true;
                // 刚经历过中断？那"服务就绪"会让人以为任务也能自己好。
                // 说清两点：服务回来了、但中断的任务需要重跑。
                m_status->setText(m_serviceInterrupted
                        ? QStringLiteral("服务已恢复（中断的任务请重试）")
                        : QStringLiteral("服务就绪"));
                m_serviceInterrupted = false;
                m_poller->start();
                loadDrives();
            }
        } else {
            QTimer::singleShot(250, this, &MainWindow::waitForHealth);
        }
        return;
    }
    // 只认**盘扫描**的取消：任务页的取消回包也会带 "…scan cancelled"，
    // 之前这里无差别处理，导致任务页取消后底栏被写成「扫描已取消」。
    if (result.cancelled
        && (action.startsWith(QLatin1String("task_")) || action == QLatin1String("cancel_task"))) {
        return;  // 任务页自己的取消，底栏由 TaskPage::taskFinished 负责收回空闲态
    }
    if (result.cancelled) {
        setBusy(false);
        m_status->setText(QStringLiteral("扫描已取消"));
        return;
    }
    if (!result.error.isEmpty()) {
        setBusy(false);
        // 服务已经恢复了，这时才回来的"连接被断开"是崩溃瞬间的在途请求留下的，
        // 它不该把底栏从「服务已恢复」重新覆盖成错误。
        const QString lower = result.error.toLower();
        const bool outage = lower.contains(QLatin1String("connection closed"))
            || lower.contains(QLatin1String("connection refused"))
            || lower.contains(QLatin1String("network("));
        if (m_ready && outage) {
            return;
        }
        m_status->setText(QStringLiteral("错误：") + humanizeError(result.error));
        return;
    }

    const auto payload = result.envelope.value("payload");
    if (action == "list_drives") {
        const auto previous = m_currentDrive;
        m_driveCombo->blockSignals(true);
        m_driveCombo->clear();
        for (const auto &value : payload.toArray()) {
            m_driveCombo->addItem(value.toString());
        }
        m_driveCombo->blockSignals(false);
        const auto preferred = previous.isEmpty() ? QString() : previous;
        if (!preferred.isEmpty()) {
            m_driveCombo->setCurrentText(preferred);
        } else if (m_driveCombo->findText("D") >= 0) {
            m_driveCombo->setCurrentText("D");
        } else if (m_driveCombo->findText("E") >= 0) {
            m_driveCombo->setCurrentText("E");
        } else {
            for (int i = 0; i < m_driveCombo->count(); ++i) {
                if (!m_driveCombo->itemText(i).startsWith("C")) {
                    m_driveCombo->setCurrentIndex(i);
                    break;
                }
            }
        }
        m_currentDrive = m_driveCombo->currentText();
        loadDriveMeta();
    } else if (action == "drive_meta") {
        const auto object = payload.toObject();
        const DriveInfo drive{
            object.value("drive_letter").toString(),
            quint64(object.value("total_bytes").toDouble()),
            quint64(object.value("used_bytes").toDouble()),
            quint64(object.value("free_bytes").toDouble()),
        };
        m_ring->setDrive(drive);

        if (drive.totalBytes > 0 && m_metricUsed && m_metricFree && m_metricUsage) {
            const double usedGb = double(drive.usedBytes) / 1073741824.0;
            const double freeGb = double(drive.freeBytes) / 1073741824.0;
            const double totalGb = double(drive.totalBytes) / 1073741824.0;
            const double ratio = double(drive.usedBytes) / double(drive.totalBytes);
            const bool high = ratio >= 0.85;
            const bool mid = ratio >= 0.75;
            // 与参考图一致：数字统一白色（客观量），严重度只用脚注的颜色表达。
            const QString valueHex = Theme::Color::TextPrimary.name();

            m_metricUsed->setText(metricValueHtml(QString::number(usedGb, 'f', 1),
                                                 QStringLiteral("GB"), valueHex));
            m_metricFree->setText(metricValueHtml(QString::number(freeGb, 'f', 1),
                                                  QStringLiteral("GB"), valueHex));
            m_metricUsage->setText(metricValueHtml(QString::number(ratio * 100.0, 'f', 1),
                                                   QStringLiteral("%"), valueHex));

            m_metricUsedNote->setText(mid ? QStringLiteral("偏高") : QStringLiteral("正常"));
            m_metricUsedNote->setObjectName(mid ? QStringLiteral("MetricWarn") : QStringLiteral("MetricOK"));
            m_metricFreeNote->setText(QStringLiteral("健康"));
            m_metricFreeNote->setObjectName(QStringLiteral("MetricOK"));
            // 第三张是事实陈述（总量），保持中性；严重度已在第一张的"偏高/正常"里表达
            m_metricUsageNote->setText(QStringLiteral("总计 %1 GB").arg(QString::number(totalGb, 'f', 1)));
            m_metricUsageNote->setObjectName(high ? QStringLiteral("MetricDanger") : QStringLiteral("Subtle"));

            // objectName 变了必须重新 polish，否则颜色不会更新（Qt 经典坑）
            for (QLabel *label : {m_metricUsedNote, m_metricFreeNote, m_metricUsageNote}) {
                label->style()->unpolish(label);
                label->style()->polish(label);
            }
        }
    } else if (action == "scan_dirs" || action == "scan_directory") {
        m_items = dirInfoListFromJson(payload.toArray());
        m_tablePage->setDirectory(m_currentDrive, m_items);
        m_treemap->setItems(m_items);
        setBusy(false);
        m_status->setText(QStringLiteral("已加载 %1 个目录").arg(m_items.size()));
    }
}
