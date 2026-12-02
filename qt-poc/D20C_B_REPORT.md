# DiskPulse D-20c §B 验收报告

## 改造点

| 文件:位置 | 改动 |
|---|---|
| `src-tauri/src/events.rs:1` | 新增 Arc Emitter、noop、from_app；Tauri emit 与 sidecar push_event 统一类型 |
| `src-tauri/src/scheduler/mod.rs:120,151,203` | 三个 scheduler 函数改用 Emitter；事件序列化后发送 |
| `src-tauri/src/alert/mod.rs:128,279` | 新增 sidecar alert 入口；Tauri 原生系统通知保留，事件走 Emitter |
| `src-tauri/src/lib.rs:392,601,625` | storage/fs watcher 增加 Emitter 入口，后台线程持 Arc clone |
| `src-tauri/src/web/mod.rs:425-519` | 最后 8 条 desktop_dispatch 臂全部接入 |
| `src-tauri/src/lib.rs:1087` | sidecar DB 初始化位置整理；mobile_entry_point 属性仍归 run |

未改 86 个 generate_handler 注册、浏览器白名单或 `/api/cmd` 行为；未回退 `set_nonblocking(false)`；未 commit / push。

## B1 构建、测试与 lint

| 检查 | 实际结果 |
|---|---|
| `cargo build --release --bin diskpulse-webd` | 通过 |
| `cargo clippy --release -- -D warnings` | 通过，0 warning |
| `cargo clippy --release --all-targets -- -D warnings` | **未通过**：两项既存 lint——`lib.rs` 的 run 位于 test module 后、`cleaner/mod.rs:655` 的 `Iterator::last` |
| `cargo test --release` / `cargo test` | **未能执行用例**：测试 exe 启动即退出 `0xc0000139 STATUS_ENTRYPOINT_NOT_FOUND`；release/debug 均如此 |
| 干净 PATH（System32 + cargo）复测 | 同一 loader 错误，未进入测试用例 |

因此当前不能宣称“175 passed 未倒退”。本轮新增/修改的 lib 代码 clippy 已通过；测试 loader 根因尚未定位，没有用旧测试结果冒充本轮结果。

## B2 覆盖表

| 命令 | 状态 | 路径 |
|---|---|---|
| 其余 78 条（72 纯函数 + scan_drive/scan_drive_dirs/scan_duplicates/find_large_files/analyze_file_aging/clean_items 六个重命令） | implemented | Phase 1、§A 与 clean_items 前置特判 |
| start_storage_monitor | implemented | `start_storage_monitor_with(Emitter)` |
| start_fs_watcher | implemented | `start_fs_watcher_with(Emitter)` |
| start_alert_monitor | implemented | `alert::start_alert_monitor_with(Emitter)` |
| save_settings | implemented | db save + scheduler Emitter |
| run_auto_cleanup_now | implemented | scheduler Emitter；仅在 G: 高可用空间短路下实测 |
| pair_device | implemented | hub pair + device-connected |
| unpair_device | implemented | hub unpair + device-disconnected |
| execute_pre_cleanup | implemented | confirmed=false 原样拒绝；true 接 cleaner+progress，但未实测 |

总计：**implemented=86，unsupported_in_sidecar=0，static_hub_fallback=1，runtime_hub_fallback=0**。静态剩下的 1 条是 `clean_items`，由 match 前 `if trusted` 接住，运行时不会落 hub。

## B3 八条命令实测

| 命令 | HTTP | 真实响应关键行 |
|---|---:|---|
| start_storage_monitor | 200 | `storage monitor running`；再次启动 `storage monitor already running` |
| start_fs_watcher | 200 | `watching: D:\Temp, C:\Users\FJL03\Downloads, C:\Users\FJL03\AppData\Local` |
| start_alert_monitor | 200 | `alerts disabled in settings` |
| save_settings | 200 | `ok:true,payload:null`；改 G 后 get 读到 G |
| run_auto_cleanup_now | 200 | `freed_bytes:0,succeeded:0,total_attempted:0,items:[]` |
| pair_device | 200 | `device_id:device-1,name:D20C-Test,paired:true` |
| unpair_device | 200 | `ok:true,payload:null` |
| execute_pre_cleanup confirmed=false | 403 | `Pre-cleanup requires explicit user confirmation`，不是 Remote command 拒绝 |

停止回归：storage/fs/alert 对应 stop 均成功；重复 stop 分别返回 `no storage monitor running` / `no watcher running` / `no alert monitor running`，均 HTTP 200，无崩溃。

## B4 事件证据

pair → unpair 后 `/desktop/events?since=0`：

```json
{"data":{"device_id":"device-1","name":"D20C-Test","paired":true},"kind":"device-connected","seq":1}
{"data":{"device_id":"device-1"},"kind":"device-disconnected","seq":2}
```

`next=2`，与 seq 尾部一致。

- storage/fs monitor 启停已实测；没有物理存储插拔或文件变化，事件通道未刷屏。
- **未主动制造 fs 事件**：`handle_fs_change_batch` 的缓存刷新可能触发整盘扫描，与安全红线冲突，所以 fs-event 只完成代码接线，未实测。
- `execute_pre_cleanup` 只允许 `confirmed:false`，会按设计在清理前返回错误；因此不能同时满足“false 验收”与“产生 CLEAN_PROGRESS”。该事件路径已接线，但未实测。
- storage attach/detach 未做物理热插拔，事件未实测。

## B5 自动清理安全与 settings 复原

验收前原始 settings（完整 payload）：

```json
{"aging_zombie_days":180,"alert_enabled":false,"alert_growth_enabled":false,"alert_growth_minutes":15,"alert_growth_percent":5.0,"alert_threshold_type":"percentage","alert_threshold_value":10.0,"auto_cleanup_enabled":false,"auto_cleanup_frequency":"weekly","auto_cleanup_min_free_gb":50.0,"auto_cleanup_risk_levels":"low","auto_cleanup_time":"03:00","auto_monitor_on_startup":true,"auto_scan_on_startup":true,"default_drive":"C","duplicate_min_size_bytes":1048576,"language":"auto","scan_mode":"exact","scoring_weight_age":0.15,"scoring_weight_duplicate":0.2,"scoring_weight_pattern":0.1,"scoring_weight_risk":0.2,"scoring_weight_safety":0.25,"scoring_weight_size":0.2,"scoring_weight_urgency":0.15,"theme":"auto","update_check_enabled":true,"watcher_debounce_ms":1500,"watcher_poll_interval_ms":2000}
```

1. 实测 G: `free_bytes=130662854656`（≥50 GiB），才允许继续。
2. `default_drive: C → G`，save 200；随后 get 读到 `default_drive:"G"`。
3. `run_auto_cleanup_now` 返回 200，`freed_bytes=0`、`succeeded=0`、`total_attempted=0`，走高可用空间短路，没有全盘扫描或清理。
4. 用原始完整 settings 恢复，save 200；恢复后 `default_drive:"C"`。
5. 恢复前后规范化 JSON 逐字段比较：`SETTINGS_EXACT_MATCH=True`。

## B6 浏览器通道回归

| 路径 | HTTP | 结果 |
|---|---:|---|
| `/api/cmd/list_drives` | 200 | 真实 5 盘 |
| `/api/cmd/get_settings` | 200 | 恢复后的原始设置 |
| `/api/cmd/get_storage_info C:\` | 200 | total `213590020096`，free 为实时值 |
| `/api/cmd/clean_items` | 403 | 原 `requires desktop confirmation...` 文案 |
| `/api/cmd/save_settings` | 403 | 同一浏览器拒绝模板 |
| `/api/cmd/run_auto_cleanup_now` | 403 | 同一浏览器拒绝模板，未执行清理 |

静态口径仍为浏览器 38 允许 / 48 拒绝；带正确 token 也不会放松浏览器守卫。

## 安全确认

- 全盘扫描：**没有**。
- 文件删除：**没有**。
- settings：**已恢复，逐字段一致，default_drive=C**。
- 非空清理：**未调用**；`execute_pre_cleanup` 只用 `confirmed:false`。
- Windows 服务安装/卸载、relay 连接：**未执行**。
- 主工作区：未触碰，未 commit / push。

## 我没把握 / 未完成

- 当前测试二进制 loader 错误使 **175 个测试未能运行**；all-targets clippy 还被两项既存 lint 阻断，B1 不是全绿。
- storage/fs 的真实后续事件、execute_pre_cleanup 的 CLEAN_PROGRESS 只做代码接线，未实测；原因见 B4，未用 mock 补足。
- pair 测试第一次是脚本误取 `payload.token`，实际字段为 `code`；改用 `code` 后 pair/unpair 与两类事件均通过，业务代码没有为此做兼容或修改。
