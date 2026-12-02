// DiskPulse · 错误文案人类化（单一权威来源）
//
// 为什么存在这个文件：
//   2026-11-30 之前，errorLabel() 有**三份拷贝**：
//     ui/main_window.cpp   底栏错误文案
//     ui/task_page.cpp     任务页摘要/胶囊
//     ui/cleanup_page.cpp  清理页状态行
//   三份规则本该一样，但**已经实际漂移**：
//     - cleanup_page 那份少了「walk errors / root is not empty」和
//       「connection closed / connection refused / network(」两条规则；
//     - cleanup_page 那份的 "does not exist" 分支不提取盘符，
//       显示「路径不存在」，另两份显示「盘符不存在：X」。
//   加一条映射要改两到三个文件，漏改的那一处就会静默失效。
//
// 规则：
//   1. 只翻译**已知**的几类；不认识的原样返回 —— 吞掉原文会让排查没线索。
//   2. 英文原文始终保留在「调试输出」框里，界面只给中文。
//   3. **中文标点必须是全角**：
//        ： U+FF1A (EF BC 9A)   ， U+FF0C (EF BC 8C)
//        （ U+FF08 (EF BC 88)   ） U+FF09 (EF BC 89)
//        … U+2026 (E2 80 A6)
//      12px 下全角与半角像素级几乎无法区分，迁移时必须按码点核对，
//      改成半角不会在截图评审里被看出来。
//
// 用法：QString friendly = humanizeError(rawError);

#pragma once

#include <QString>

/// 把后端的英文错误翻成一句可操作的中文。
/// 识别不出时原样返回 raw（不猜、不吞）。
inline QString humanizeError(const QString &raw)
{
    const QString lower = raw.toLower();

    // "Drive Q does not exist" / "Path ... does not exist"
    // 形如 "Drive Q does not exist" —— 把盘符提出来，别把整句英文搬给用户。
    if (lower.contains(QLatin1String("does not exist"))) {
        const int driveAt = lower.indexOf(QLatin1String("drive "));
        if (driveAt >= 0) {
            const QString rest = raw.mid(driveAt + 6).trimmed();
            const QString token = rest.section(QLatin1Char(' '), 0, 0);
            if (!token.isEmpty() && token.size() <= 3) {
                return QStringLiteral("盘符不存在：%1").arg(token);
            }
        }
        return QStringLiteral("路径不存在");
    }

    // sidecar 的桌面通道没开（403）：通常是上一个实例的 secret 或端口不对
    if (lower.contains(QLatin1String("desktop channel disabled"))) {
        return QStringLiteral("桌面通道未就绪，请稍候重试");
    }

    // 权限不足：文件被占用 / 需要管理员
    if (lower.contains(QLatin1String("permission denied"))
        || lower.contains(QLatin1String("access is denied"))) {
        return QStringLiteral("权限不足");
    }

    // 取消：四个扫描各有各的英文文案，用包含匹配而不是等于
    if (lower.contains(QLatin1String("cancelled"))) {
        return QStringLiteral("已取消");
    }

    // aging 在 walk 失败时会返回 "aging scan produced 0 files with N walk errors…" /
    // "…but the drive root is not empty"。这类不是"找不到盘"，而是扫描没展开，
    // 用户能做的只有重试，所以给一句可操作的中文提示（英文原文仍在调试框里）。
    if (lower.contains(QLatin1String("walk errors"))
        || lower.contains(QLatin1String("root is not empty"))) {
        return QStringLiteral("扫描未读到任何文件（根目录枚举失败），请重试");
    }

    // sidecar 崩溃/重启期间，客户端的请求会以 Qt 网络错误的形式回来
    // （network(1): Connection refused / network(2): Connection closed）。
    // 对用户而言语义只有一个："服务没了，稍后重试"。
    if (lower.contains(QLatin1String("connection closed"))
        || lower.contains(QLatin1String("connection refused"))
        || lower.contains(QLatin1String("network("))) {
        return QStringLiteral("服务已中断，请稍后重试");
    }

    return raw;
}
