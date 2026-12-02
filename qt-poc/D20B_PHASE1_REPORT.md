# D-20b Phase 1 报告：纯函数本地分发

## 覆盖表（J1）

| 命令组 | 状态 | 走哪条路 |
|---|---|---|
| 39 个原 hub 拒绝的纯函数：board_* 4、cancel_* 5、clear_notifications、connect/disconnect_relay、create/delete_custom_rule、create_pairing_token、export_* 3、fine_tune_models、get_file_meta、get_service_status、get_web_dashboard_status、install/uninstall_service、mark_notification(s)_read、query_cloud_device、reset_models、save_rule_override、start_hub/service/web_dashboard、stop_alert/fs/hub/service/storage/web、undo_cleanup | implemented | 新增 `desktop_dispatch`，直接调用 lib.rs 现有包装与核心 |
| 其余 33 个纯函数 | implemented | 复用 web 原有显式读分支 |
| analyze_file_aging、find_large_files、scan_drive、scan_drive_dirs、scan_duplicates | implemented（Phase 2 再接进度） | web 原有核心调用 |
| clean_items | implemented | 受信 cleaner 核心；空数组验收 |
| execute_pre_cleanup、pair_device、run_auto_cleanup_now、save_settings、start_alert_monitor、start_fs_watcher、start_storage_monitor、unpair_device | still_hub_fallback | 8 条 AppHandle 重命令，留 Phase 2 |

总计数：**implemented=78，unsupported_in_sidecar=0，still_hub_fallback=8**。其中 Phase 1 目标纯函数 **72/72** 已覆盖；全 86 条 hub_fallback=0 目标需 Phase 2 完成后才能达到。

## Phase 1 判据

| # | 请求 | HTTP | 响应关键行 | 结果 |
|---|---|---:|---|---|
| J2 | get_rules | 200 | 真实规则数组，首项 `temp-files` / `safe_to_delete:true` | 通过 |
| J2 | get_settings | 200 | 真实设置，含 `auto_cleanup_enabled:false` 等 | 通过 |
| J2 | get_cleanup_history | 200 | `payload:[]` | 通过 |
| J2 | get_notifications | 200 | `payload:[]` | 通过 |
| J2 | classify_risks，最小真实 DriveInfo | 200 | `summary.total_items:0`，完整风险汇总结构 | 通过 |
| J2 | board_list_ports | 200 | `payload:["COM3"]` | 通过 |
| J2 | get_service_status | 200 | `installed:false,state:not_installed` | 通过 |
| J2 | get_web_dashboard_status | 200 | `running:true,port:19742` | 通过 |
| J2 | cancel_scan，无活动扫描 | 200 | `ok:true,payload:null` | 通过 |
| J2 | test_rule_pattern | 200 | `payload:true` | 通过 |
| J3 | preview_cleanup `{"items":[]}` | 200 | accepted/blocked/unsafe 均空，`total_bytes:0` | 通过，无删除 |
| J3 | clean_items `{"items":[]}` | 200 | `freed_bytes:0,total_attempted:0,succeeded:0,items:[]` | 通过，无删除 |
| J6 | 浏览器 `/api/cmd/list_drives` | 200 | `["C","D","E","F","G"]` | 通过 |
| J6 | 浏览器 `/api/cmd/get_storage_info` | 200 | total `213590020096`，free `5676789760` | 通过，与窗口一致 |
| J6 | 浏览器 `/api/cmd/clean_items`，带正确 token | 403 | 原 `requires desktop confirmation...` 文案 | 通过 |
| J7 | cargo test --release | — | `175 passed; 0 failed` | 通过 |
| J7 | cargo clippy -- -D warnings | — | `Finished dev profile`，退出码 0 | 通过 |
| J8 | 无 token `/desktop/cmd/get_rules` | 403 | `desktop channel disabled` | 通过 |

所有 J2 响应均不是 `Remote command ... is not allowed`。DB 命令最初暴露 `DB not initialized`，已在 sidecar 启动时增加与 Tauri setup 对应的 DB 路径初始化和 `ensure_tables()`，复测全部转为真实 200。

窗口截图：`E:/Github Project/DiskPulse-poc/qt-poc/http-window.png`，盘数 5、首盘 C、total `213590020096`、free `5676789760`，与 J6 JSON 一致。

## Phase 2 判据

未开始。按“每个 Phase 完成就停下来报一次”的约定，在 Phase 1 完整验收后停止。

## 安全确认

- 是否跑过全盘扫描：**没有**。
- 是否有文件被删除：**没有**。清理仅使用空数组，返回 `freed_bytes:0`、`total_attempted:0`。
- 未安装/卸载服务、未连接 relay、未修改规则或设置；这些命令只建立分发路径，不做破坏性抽样。

## 我没把握的地方

- 8 条 AppHandle 重命令仍会落 hub，不能宣称 86 条全部完成。
- 事件缓冲与 `/desktop/events` 尚未实现，Phase 2 的进度和取消验收未做。
- `start_web_dashboard` 在 webd 自身已运行时会返回真实 `Web Dashboard is already running` 业务错误；未为抽样去停止当前服务。
- 未 commit / push，主工作区 12 条状态未触碰。
