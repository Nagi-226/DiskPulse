# DiskPulse 方案 A：Qt → Rust HTTP PoC 报告

## 改了什么

| 文件 | 说明 | 行数 |
|---|---|---:|
| `src-tauri/src/bin/diskpulse-webd.rs` | 唯一新增 Rust 文件；从 argv / `DISKPULSE_WEB_PORT` 取端口，默认 19742，调用 `web::start` | 22 |
| `qt-poc/main.cpp` | 增加 QNetworkAccessManager 四请求探针与真实数据标签 | 352（原 222） |
| `qt-poc/CMakeLists.txt` | 增加 Qt6::Network | 18 |
| `qt-poc/.gitignore` | 忽略 HTTP 窗口截图 | 3 |
| `qt-poc/HTTP_REPORT.md` | 本报告 | — |

未修改 `web/mod.rs`、`lib.rs`、React `src/` 或主工作区文件，未 commit / push。

## 判据

| # | 请求/命令 | HTTP 码 | 响应体（关键行原样贴） | 结果 |
|---|---|---:|---|---|
| J1 | `cargo build --release --bin diskpulse-webd` | — | `Finished release profile [optimized] target(s) in 1m 14s` | 通过，0 error |
| J2 | Qt `GET /api/health` | 200 | `{"mode":"localhost_read_only","service":"diskpulse-web","version":"0.9.3"}` | 通过（第一轮） |
| J3 | Qt `POST /api/cmd/list_drives` `{}` | 200 | `{"id":"web-dashboard","ok":true,"payload":["C","D","E","F","G"],"error":null}` | 通过（第一轮），真实 5 盘 |
| J4 | Qt 窗口显示数量、盘名和容量 | — | 第一轮：`UI drive_count=5 first_drive=C total_bytes=0`；第二轮：`No drive data returned` | **未通过**：容量未取得，当前截图无有效数字 |
| J5 | Qt storage/system 请求 | 0 | `Operation canceled` | **Qt 未通过** |
| J5 交叉核验 | curl `POST /api/cmd/get_storage_info` `{"path":"C:\\"}` | 200 | `{"id":"web-dashboard","ok":true,"payload":{"detection_source":"wm_devicechange","filesystem":"NTFS","free_bytes":11981033472,"id":"C:","kind":"fixed_external","mount_path":"C:\\","name":"C:","platform":"windows","removable":false,"total_bytes":213590020096},"error":null}` | Rust 路由通过，真实容量 |
| J6 | Qt `POST /api/cmd/clean_items` `{}` | 0 | `Operation canceled` | **Qt 未通过** |
| J6 交叉核验 | curl `POST /api/cmd/clean_items` `{}` | 403 | 完整响应见下节 | 守卫边界通过；随后 health 仍 200，webd 未崩 |
| J7 | 统计守卫与 86 个 Tauri 命令 | — | `web_only=37 hub=5 union=40`；`tauri=86 allowed=38 denied=48` | 通过 |

补充事实：`webd` 启动输出 `diskpulse web listening on http://127.0.0.1:19742`。Qt 第一轮 health/list 后 storage/clean 超时，第二轮修改连接参数后 health 也出现 `Connection closed`。独立 curl 在同一 webd 进程上正常访问 health/storage/clean，因此已确定 Rust 服务可用，但 Qt 客户端请求生命周期/连接管理仍有问题。两轮后按任务约定停止排查。

## 窗口显示的真实数字

截图路径：`E:/Github Project/DiskPulse-poc/qt-poc/http-window.png`。

**J4 未通过。** 当前截图显示 `No drive data returned`，不能作为真实数字证据。第一轮 Qt JSON 已真实返回盘符数量 5 和首盘 `C`，但容量字段没有取到；日志中的 `total_bytes=0` 是无数据时的零值，不是真实容量，不应作为界面有效结果。

独立 curl 对同一首盘的真实结果为：名称 `C:`、文件系统 `NTFS`、总容量 `213590020096` 字节、可用 `11981033472` 字节。该值尚未被 Qt 窗口显示。

另一个已确认的参数细节：`list_drives` 返回 `C`，而 `get_storage_info` 需要根路径 `C:\`。传 `C` 的响应是 403：`Storage root is not available: C`；传 `C:\` 才返回 200。

## /api/cmd 通道边界统计

- `web_only_read_only_commands`：37 项。
- hub `READ_ONLY_COMMANDS`：5 项。
- 两者并集：40 项，其中 `ping`、`scan_meta` 不是 `generate_handler!` 的 86 个 Tauri command。
- 映射到 86 个 Tauri command：**允许 38 项，拒绝 48 项**。
- `scan_drive` 实际被 hub 白名单允许，不在拒绝集合中。
- `clean_items` 的完整拒绝响应：

```json
{"id":"web-dashboard","ok":false,"payload":null,"error":"Web Dashboard command 'clean_items' requires desktop confirmation and is not available from browser mode"}
```

## 长任务与进度（设计问题）

- `scan_drive`：**没有被拒**。`hub/router.rs` 的只读名单包含它，`web/mod.rs` 调用同步 `scanner::scan_drive`，最终一次性返回 `DriveInfo`。HTTP 层没有进度回调、任务 ID 或取消 token；整盘扫描会占用当前单线程 web 服务。
- `scan_drive_dirs`：允许，内部同样执行同步完整 `scan_drive`，最后只返回 `top_dirs`，不是中途进度流。`scan_drive_meta`：允许，传入的缓存参数均为 `None`，返回当次磁盘空间快照，不是持续任务。
- `/ws` 的用途：源码中是 **501 Not Implemented 占位**，错误为 `websocket_proxy_pending`；文字说明它预留给 Web Dashboard realtime events，当前仍使用 REST polling。它不是已实现的 WebSocket 升级端点。
- 我对“进度条 + 取消”的建议：**SSE + 任务 ID + 独立取消 POST**。扫描进度是有序的单向服务端事件流，SSE 只依赖现有 Qt Network、避免高频轮询请求；但先要把同步扫描改成可寻址的异步任务，并保留 `scan_drive_with_progress_batches_and_cancel` 的进度与取消能力。

## 方案 A 的下一步建议

| 要补的能力 | 为什么 | 优先级 |
|---|---|---|
| 修复并验证 Qt 四请求连调 | 当前只有 health/list 在 Qt 第一轮成功，storage/clean 未通过，不能宣称方案 A HTTP 链完整可行 | P0 |
| 在 Qt 侧规范化盘符根路径 | `C` 与 `C:\` 在 storage API 上结果不同，容量标签必须对同一盘正确取数 | P0 |
| 受信任的本地桌面命令通道 | 浏览器通道拒绝 48/86 个命令，包括清理、取消和设置；Qt 桌面不能长期只读 | P0，另立安全设计，不直接放开浏览器守卫 |
| 异步任务、SSE 进度与取消 | 当前同步 HTTP 扫描无任务 ID、无进度、不可取消，还会阻塞单线程服务 | P0 |
| sidecar 生命周期与并发模型 | 全量 Qt 需要进程重启、异常恢复、请求并发与背压，而不是单线程 localhost 服务 | P1 |

## 我没把握的地方

- **本单未完整通过**：Qt 四请求和窗口容量显示失败，只完成了 Rust 路由独立交叉核验。
- Qt 连接失败的具体根因尚未定位；两轮后按约定停止，没有用 curl 结果冒充 Qt 结果。
- 未实际运行 `scan_drive` / `scan_drive_dirs` 整盘扫描，避免在已知单线程服务上制造长阻塞；其同步行为来自源码。
- 受信任桌面写通道、SSE、取消与并发尚未实现，本单没有修改守卫或现有 Rust 逻辑。
