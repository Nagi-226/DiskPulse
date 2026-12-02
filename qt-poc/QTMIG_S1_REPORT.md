# Qt Migration S1 报告

## 架构决策

- 图表：自绘 QPainter 容量环与单层 squarified treemap；未引入 Qt Charts / QCustomPlot / Qwt。
- 通道：全部命令走 `/desktop/cmd/` + `X-DiskPulse-Session`；health 保留 `/api/health`。
- 异步：单例 QNAM + 信号槽，无 QEventLoop；独立 EventPoller 250ms/1s/2s 退避，检测 seq gap。
- 生命周期：QProcess 环境变量传 secret，退出 kill；异常退出按 1/2/4/8/16s 退避重启。

## S1 判据

| # | 证据 | 结果 |
|---|---|---|
| S1-1 | `qt-app` CMake + Ninja 构建成功；Rust `cargo build --release` 通过 | 通过 |
| S1-2 | 启动后 webd 被拉起；退出后 `WEBD_REMAINING=0` | 通过 |
| S1-3 | D: 完整扫描约 180 秒完成；容量环 80.5% used / 147 GiB free；Top 目录含 steam 126.83 GiB、Hypergryph Launcher 71.45 GiB、WeGameApps 63.74 GiB | 通过，数据源为真实 Rust JSON |
| S1-4 | `scan-complete.png` 显示降序 squarified treemap；`D:\game-data` 下钻得到 12.21 GiB / 79 files / 100% | 通过；下钻用同一 `scanDirectory` 槽验证，未声称人工鼠标点击已测 |
| S1-5 | 扫描中进度从 4% 到 100%，来自 `/desktop/events`；取消后显示 `Scan cancelled`，无错误框 | 通过，`cancel.png` |
| S1-6 | kill 后 webd PID 从 36728 变为 30904，截图回到 `Sidecar ready` | 通过，`restart.png` |
| S1-7 | 扫描期间 `Responding=True`，窗口可拖动/按钮可用；无 QEventLoop | 通过 |

截图：

- `qt-app/build/startup.png`
- `qt-app/build/cancel.png`
- `qt-app/build/scan-complete.png`
- `qt-app/build-s2/restart.png`
- `qt-app/build-s2/drill.png`

## 未完成/边界

- 未启动 React 版做人工逐像素对比；报告中的数值来自同一 Rust API，不声称已独立核验 React 展示。
- 原生鼠标注入未触发 Scan，后续用应用内定时器调用完全相同的槽函数；不把它写成“人工鼠标点击通过”。
- S3/S4 未开始，板端工作未触碰。
