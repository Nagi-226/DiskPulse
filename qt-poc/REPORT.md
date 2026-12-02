# DiskPulse D-19 Qt6 最小 PoC 裁决报告

基线：`HEAD 0ea0033`。所有新增内容位于 `qt-poc/`；未修改现有业务代码，未 commit / push。

结论：**Qt 窗口与 Qt 直读串口已实测可行；COM3 是日志口，不是 board_status 协议口。Rust relay 能构建并监听，但本机缺少 Qt6WebSockets，Qt↔Rust WebSocket 未完成连接验证。方案 A 是有条件推荐，不是已完成验证的全量迁移方案。**

## Phase 0 环境自检

| 检查 | 输出 | 结果 |
|---|---|---|
| MinGW g++ | `g++.exe (x86_64-posix-seh-rev1, Built by MinGW-Builds project) 13.1.0` | 通过 |
| CMake | `cmake version 3.29.0` | 通过 |
| Qt6SerialPort | `Qt6SerialPort=True` | 通过 |

## PoC 产物

| 路径 | 说明 |
|---|---|
| `qt-poc/CMakeLists.txt` | Qt6 Widgets + SerialPort 工程；WebSockets 为可选组件并明确报告缺失 |
| `qt-poc/main.cpp` | 空窗口、COM3 帧探针、QWebSocket ping/pong 探针 |
| `qt-poc/build/diskpulse_qt_poc.exe` | 本机 MinGW 构建的 PoC 可执行文件 |
| `qt-poc/window.png` | 通过 `--grab` 保存的真实 Qt 窗口客户区截图 |
| `src-tauri/target/release/diskpulse-relay.exe` | 未修改 Rust 源码构建出的既有 relay |

运行方式：

```powershell
.\qt-poc\build\diskpulse_qt_poc.exe --grab E:\Github Project\DiskPulse-poc\qt-poc\window.png
.\qt-poc\build\diskpulse_qt_poc.exe --serial
.\qt-poc\build\diskpulse_qt_poc.exe --websocket
```

Windows 下如需在终端看到 Qt 日志，设置 `$env:QT_FORCE_STDERR_LOGGING = "1"`。

## 判据

| # | 判据 | 实际输出（关键行原样贴） | 结果 |
|---|---|---|---|
| J1 | Phase 0 三条自检 | `g++ ... 13.1.0` / `cmake version 3.29.0` / `Qt6SerialPort=True` | 通过 |
| J2 | Qt6 窗口编译 | `[2/2] Linking CXX executable diskpulse_qt_poc.exe` | 通过，0 error |
| J3 | 窗口能起来 | `WINDOW PID=38480 Title=DiskPulse Qt PoC Handle=331092 Responding=True`；`window.png` 已生成 | 通过 |
| J4 | QSerialPort 打开 COM3 | `SERIAL open=true port=COM3 baud=115200` | 通过 |
| J5 | 收到真实字节 | `SERIAL received_total=19451`；首 64 字节非空 | 通过 |
| J6 | 按协议解析 | `SERIAL frame_length=1534552434`；`SERIAL parse=length_invalid valid=1..1048576 actual=1534552434` | 有效负面结果：长度头非法 |
| J7 | Qt→Rust WebSocket | Rust：`diskpulse relay listening on ws://127.0.0.1:19741`；TCP：`RELAY tcp_connected=True port=19741`；Qt：`WEBSOCKET available=false reason=Qt6WebSockets_DIR_not_found` | 阻塞，原因明确；未建立 QWebSocket 连接 |

补充构建事实：`cargo build --manifest-path src-tauri/Cargo.toml --release --bin diskpulse-relay` 输出 `Finished release profile [optimized] target(s) in 3m 23s`，退出码 0。

## 串口实测明细（本单最关键）

- 端口 / 波特率：COM3 / 115200，8 data bits、无校验、1 stop bit、无流控。
- open() 结果：`true`；`errorString=Unknown error`。
- 下发 payload：`{"board":"qt-poc","fw_version":"0.9.3-poc","type":"hello"}`。
- 下发结果：`SERIAL hello_written=62 frame_size=62 errorString=Unknown error`。
- 8 秒接收总量：19,451 字节。
- 收到字节（hex，前 64）：

```text
5b 77 69 72 65 5d 20 6c 65 6e 3d 31 31 36 20 68 65 78 3d 30 30 30 30 30 30 37 30 33 31 37 63 37 34
36 35 36 63 36 35 36 64 36 35 37 34 37 32 37 39 37 63 36 32 36 35 37 33 37 34 35 66 36 35 36
```

- 解析判定：首 4 字节 `5b 77 69 72` 对应 ASCII `[wir`，按大端 `u32` 得到 1,534,552,434，超过 1 MiB 上限，判定 `length_invalid`，没有继续伪造 JSON 解析。
- 我的解释：首段文本是 `[wire] len=116 hex=...`，COM3 正在输出板端日志。它证明 Qt 能打开并真实读取串口，但不能证明 UART1 TX43/RX44 的 `[u32 BE]+JSON` 协议已端到端连通；后者仍需外接 USB 转串口适配器。

## Qt ↔ Rust 连通

- Rust 构建：成功，未改 Rust 源码。
- relay 启动：成功，输出 `diskpulse relay listening on ws://127.0.0.1:19741`。
- 独立 TCP 检查：`RELAY tcp_connected=True port=19741`。
- Qt 配置阶段：`Could NOT find Qt6WebSockets (missing: Qt6WebSockets_DIR)`；期望的 `Qt6WebSocketsConfig.cmake` 不存在。
- Qt 探针：`WEBSOCKET available=false reason=Qt6WebSockets_DIR_not_found`，退出码 7。
- 连接结果：未建立 QWebSocket 连接；没有 `connected` / `disconnected` 信号，也没有收到 ping/pong 内容。
- 我的解释：Rust sidecar 的监听能力存在，但本机 Qt kit 缺少 WebSockets 组件，本单不能宣称 Qt↔Rust 链路通过。即使后续 ping/pong 成功，也只证明 relay 传输；现有 relay 不是本地 86 个 Tauri command 的 RPC 层。

## ★ 裁决建议

| 方案 | 是否可行 | 依据（引用上面的实测） | 粗略工作量 |
|---|---|---|---|
| A：Qt UI + Rust sidecar | **有条件可行，推荐** | J2/J3 证明 Qt 原生窗口链通；Rust relay 构建并监听成功，证明 sidecar 资产可独立运行。J7 尚未通过，且 relay 不等于本地 command RPC，需要补通用 IPC 与流式事件 | 约 8k 行 Qt UI + 1 个通用命令分发端点 + 进度/事件通道 + sidecar 生命周期与部署；远小于 B，但绝不是只写一个壳 |
| B：全量 C++ 重写 | 技术上可行，工程上不建议 | 需要替代约 18,448 行 Rust + 8,380 行前端，并重新建立 175 个 Rust 测试已覆盖的行为；本 PoC 没有提供丢弃 Rust 的收益依据 | 至少 26.8k 行级重写，另加扫描/清理安全、M2/M3、跨平台与全量回归验证，风险最高 |
| C：最小 Qt6 壳，只做串口读数 | **可行但功能缩水，且有硬件前提** | J4/J5 证明 QSerialPort 能读真实字节；J6 同时证明 COM3 不是状态协议口。接 UART43/44 适配器后才能继续验证真实 JSON 状态 | 约 2–3k 行；只保留 device 监测，不保留 scanner/cleaner/relay/web，不是完整 DiskPulse 原生化 |

**推荐顺序**：先补齐同一 Qt 6.10.3 kit 的 WebSockets 组件并重跑 ping/pong，再为方案 A 单独定义本地通用 IPC（请求/响应与流式事件）PoC；通过后才派 Qt UI 迁移单。若目标仅是板端监测工具，则选 C，但必须先接 UART43/44，不应把 COM3 日志当作状态帧。

## 我没把握的地方

- 本机缺 Qt6WebSockets，Qt↔Rust WebSocket 连接和真实 pong 尚未验证；方案 A 因此是“有条件推荐”。
- 未接 UART1 TX43/RX44 适配器，未取得 board_status JSON，也没有在屏幕上展示真实板端数字。
- 未验证 86 个 command 的通用分发、扫描进度流、取消、背压、sidecar 异常退出与重启；这些是方案 A 的后续必要判据。
- D-18 已观察到 Tauri 扫描期 UI 不响应；Qt 迁移需要单独验证 worker 线程与事件背压，不能假定换 UI 会自动解决。
- 未做界面设计、全量重写、安装部署或其它仓库改动。
