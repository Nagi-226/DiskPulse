// DiskPulse · 深色极光主题令牌
//
// 为什么需要这个头文件（QSS 管不到的部分）：
//   1. 自绘控件（DriveRingWidget / TreemapWidget）用 QPainter 画，拿不到 QSS 的颜色
//   2. QSS 没有 letter-spacing，表头字距只能用 QFont::setLetterSpacing 设
//   3. QSS 没有 box-shadow，需要阴影的极少数主卡片用 QGraphicsDropShadowEffect
//
// 用法：
//   qApp->setStyleSheet(Theme::stylesheet());          // 应用样式表（见 theme.cpp）
//   painter.setPen(Theme::Color::Accent);              // 自绘取色
//   table->horizontalHeader()->setFont(Theme::fontTableHeader());

#pragma once

#include <QColor>
#include <QFont>
#include <QString>

namespace Theme {

// ---------------------------------------------------------------------------
// 色板：与 React 版 src/index.css 的 :root[data-theme="dark"] 一一对应。
// 四层明度构成纵深（bg → surface → elevated → hover），靠 1px 亮边当"接缝"，
// 不用阴影也不用毛玻璃 —— Qt QSS 不支持 box-shadow / backdrop-filter。
// ---------------------------------------------------------------------------
namespace Color {
    // 四层表面
    inline const QColor Bg          {"#06080d"};  // 窗口底
    inline const QColor Surface     {"#0c1019"};  // 卡片
    inline const QColor Elevated    {"#111827"};  // 表头 / 悬浮层
    inline const QColor Sidebar     {"#080b12"};  // 侧栏（比底更深一层）

    // 边框：Border 用于卡片外框，BorderSubtle 用于表格行分隔
    inline const QColor Border      {"#1e293b"};
    inline const QColor BorderSubtle{"#131c2b"};

    // 文字三级
    inline const QColor TextPrimary  {"#e2e8f0"};
    inline const QColor TextSecondary{"#94a3b8"};
    inline const QColor TextMuted    {"#64748b"};

    // 主色（靛蓝）+ 次色（青）
    inline const QColor Accent      {"#6366f1"};
    inline const QColor AccentLight {"#818cf8"};
    inline const QColor AccentDeep  {"#4f46e5"};
    inline const QColor Cyan        {"#06b6d4"};

    // 语义色
    inline const QColor Success     {"#10b981"};
    inline const QColor Warning     {"#f59e0b"};
    inline const QColor Danger      {"#ef4444"};

    // 风险等级（清理页分组卡片与表格色带）
    inline const QColor RiskLow     {"#10b981"};
    inline const QColor RiskMedium  {"#f59e0b"};
    inline const QColor RiskHigh    {"#ef4444"};

    // 半透明强调（QPainter 用；QSS 里直接写 rgba 百分比）
    inline QColor tint(const QColor &base, int alphaPercent)
    {
        QColor c = base;
        c.setAlpha(alphaPercent * 255 / 100);
        return c;
    }
    inline QColor accentTint(int alphaPercent) { return tint(Accent, alphaPercent); }
}

// ---------------------------------------------------------------------------
// 字号阶梯（Qt 默认 9pt 偏小，13px 是桌面可读下限）
// ---------------------------------------------------------------------------
inline QFont fontBody()    { QFont f("Microsoft YaHei UI"); f.setPixelSize(13); return f; }
inline QFont fontSmall()   { QFont f("Microsoft YaHei UI"); f.setPixelSize(12); return f; }
inline QFont fontTiny()    { QFont f("Microsoft YaHei UI"); f.setPixelSize(11); return f; }
inline QFont fontTitle()   { QFont f("Microsoft YaHei UI"); f.setPixelSize(15); f.setWeight(QFont::Medium); return f; }
inline QFont fontSection() { QFont f("Microsoft YaHei UI"); f.setPixelSize(13); f.setWeight(QFont::Medium); return f; }

// 数据数字：等宽 + 负字距，右对齐时小数点自动对齐
inline QFont fontMono()
{
    QFont f("Cascadia Mono");
    f.setStyleHint(QFont::Monospace);
    f.setPixelSize(13);
    return f;
}
inline QFont fontMonoLarge()
{
    QFont f = fontMono();
    f.setPixelSize(20);
    f.setWeight(QFont::Medium);
    f.setLetterSpacing(QFont::AbsoluteSpacing, -0.5);
    return f;
}

// 表头：小号 + 加宽字距（QSS 做不到，必须走 QFont）
inline QFont fontTableHeader()
{
    QFont f("Microsoft YaHei UI");
    f.setPixelSize(11);
    f.setLetterSpacing(QFont::AbsoluteSpacing, 0.6);
    return f;
}

// ---------------------------------------------------------------------------
// 间距（8px 栅格）/ 圆角
// ---------------------------------------------------------------------------
namespace Spacing {
    constexpr int XS  = 4;
    constexpr int S   = 8;
    constexpr int M   = 12;
    constexpr int L   = 16;
    constexpr int XL  = 24;
    constexpr int XXL = 32;
}

namespace Radius {
    constexpr int SM = 6;   // 按钮 / 输入框
    constexpr int MD = 10;  // 卡片
    constexpr int LG = 12;  // 窗口内容区
}

// 窗口骨架尺寸（design-spec.md §4）
namespace Metrics {
    constexpr int SidebarWidth = 148;
    constexpr int TopBarHeight = 48;
    constexpr int StatusBarHeight = 36;
    constexpr int MinWindowWidth = 1100;
    constexpr int MinWindowHeight = 720;
    constexpr int TableRowHeight = 28;
}

// ---------------------------------------------------------------------------
// 样式表入口：返回 :/theme/diskpulse-dark.qss 的内容
// ---------------------------------------------------------------------------
QString stylesheet();

}  // namespace Theme
