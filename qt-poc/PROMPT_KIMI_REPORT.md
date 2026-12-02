# prompt-kimi 第二轮收尾报告

## B-1 事件粒度

- `src-tauri/src/scanner/mod.rs:182`：`LargeFileProgress` 新增 `files_processed`；`src-tauri/src/scanner/mod.rs:619` 每 1000 文件或 300ms 先到者发送，目录完成仍发送。
- `qt-app/ui/task_page.cpp:543`：摘要显示“目录进度 + 已处理文件数 + 命中数”；`qt-app/ui/task_page.cpp:532` 提供事件日志。
- QA 日志：设置 `DISKPULSE_EVENT_LOG` 后，每条大文件事件记录 UTC 时间和 files_processed，不记录 secret。

实测命令：

```powershell
$env:DISKPULSE_EVENT_LOG="E:\Github Project\DiskPulse-poc\qt-app\build-ui\qa\b1-events.csv"
.\qt-app\build-ui\diskpulse_qt_app.exe --task-after 2500 --task-index 0 --task-drive D --grab-after 65000 --grab-path "E:\Github Project\DiskPulse-poc\qt-app\build-ui\qa\b1-final.png"
```

结果：958 条事件、已处理到 391000 文件、最大间隔 **1.049 秒**，无 >3 秒静默。注意计数有回退，未声称严格单调；这是后续事件排序/多生产者问题，不影响本轮“无长静默”判据。

## B-2 根目录失败诊断

- 临时在 aging 的 jwalk 错误分支记录 root/depth/error。
- 复现命令使用同一 webd：先 POST `/desktop/cmd/scan_cleanup_candidates` `{}`，500ms 后 POST `/desktop/cmd/analyze_file_aging` `{"drive":"D"}`。
- 探针实际输出：`AGING_WALK_ERROR root=D:\ error=Error { depth: 0, inner: ThreadpoolBusy }`。
- 结论：根目录深度 0 的 jwalk `ThreadpoolBusy`，不是权限或路径不存在。探针已删除，日志保留在 `qt-app/build-ui/qa/b2-webd-error.log`。

## B-3 规则数据

- `src-tauri/src/risk/mod.rs:213`、`:223`、`:233`：为 file-category-dev-cache / build / dependency 增加路径模式。
- 全部内置规则说明改为中文，包括默认未知目录和活跃项目提示。
- `src-tauri/src/risk/mod.rs:97`、`:114`：含路径分隔符的模式匹配路径，纯名称模式只匹配当前目录名；`name_match` 同样处理。
- `src-tauri/src/risk/mod.rs:148`：浏览器缓存 `name_match` 从 `/cache` 修正为 `cache`，避免漏掉 `uicache`。
- 保留 `file_category` 已有分类命中语义，避免把分类与路径误改成 AND。

## B-4 测试环境与新增测试

- `src-tauri/build.rs:4` 与 `src-tauri/src/lib.rs:1`：`DISKPULSE_TEST_MANIFEST` 条件链接使 lib 测试恢复；为防 bin 重复链接，resource 库只在 `cfg(test)` 下链接。
- `src-tauri/src/cleanup_scan.rs:219`：搜索根本身不作为候选；纯名称模式不再因祖先目录含 temp 而误中。
- 最终 `DISKPULSE_TEST_MANIFEST=1 cargo test --manifest-path src-tauri/Cargo.toml --lib`：**179 passed; 0 failed**，`src-tauri/src/cleanup_scan.rs:347-435` 的 4 条 cleanup_scan 测试全部实际运行。
- `cargo clippy --manifest-path src-tauri/Cargo.toml --release --all-targets -- -D warnings`：通过；`is_multiple_of` 使用符合当前工具链。

## 冻结后的新二进制哈希

| 文件 | 大小 | SHA-256 |
|---|---:|---|
| `qt-app/build-ui/diskpulse_qt_app.exe` | 816718 | `7290DD5DB54F22F046866DF395CC05AA70561B3140D3018495469AEA3D8ADB38` |
| `src-tauri/target/release/diskpulse-webd.exe` | 7062528 | `91BB205F2025DA41D39418349AAC17BF33B8FA1C65DFE3BE0856AA2223EFAD54` |

Rust 改动后 webd 已重编，未沿用旧哈希。

## 八页签批量截图

使用现有 `qt-app/build-ui/qa-shoot.ps1`，实际参数来自脚本：

| 页签 | 输出 | `--grab-after` | 原因 |
|---|---|---:|---|
| 总览 | `00-overview.png` | 9000ms | 启动、sidecar 健康检查、盘容量加载 |
| 清理 | `01-cleanup.png` | 130000ms | 等待清理扫描与候选结果 |
| 大文件 | `02-large.png` | 75000ms | 长目录遍历 |
| 重复文件 | `03-duplicates.png` | 100000ms | 分桶与哈希阶段 |
| 年龄分析 | `04-aging.png` | 150000ms | 全量年龄遍历 |
| 碎片化 | `05-fragment.png` | 150000ms | extent 分析 |
| 规则 | `06-rules.png` | 9000ms | 读取规则与测试 |
| 板端 | `07-board.png` | 9000ms | 串口枚举与未连接空态 |

所有 `grab-after` 都是实际命令参数，不把固定时点截图当作长任务完成证明。清理、大文件、重复文件和年龄分析截图仍可处于“运行中”；板端图是“未检测到串口”的空态，不作为已连接或状态帧验收证据。

统一入口与断点补跑命令：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File qt-app/build-ui/qa-shoot.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command '& "E:\Github Project\DiskPulse-poc\qt-app\build-ui\qa-shoot.ps1" -Only @("02-large","06-rules","07-board")'
powershell.exe -NoProfile -ExecutionPolicy Bypass -File qt-app/build-ui/qa/verify-manifest.ps1
```

最终清单：`qt-app/build-ui/qa/manifest.json`，包含八张图的大小、SHA-256、实际耗时、截图时间和 `grab-after`。清单脚本会拒绝早于当前双二进制的旧截图。批处理支持 `-Only` 断点补跑，残留 webd 检查改为按父 PID 匹配，避免空启动时间导致整批中止。

## 未做到/需 MiniMax 独立判读

- B-1 的 files_processed 存在回退，需独立判断是否为多生产者/事件排序问题。
- B-2 只诊断，不擅自修改线程池；后续需针对 ThreadpoolBusy 设计有界并发或重试。
- 视觉布局、表格内容与截图时序由 MiniMax 独立复核。
- 未 commit / push，未动主仓。
