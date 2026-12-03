# DiskPulse 待办执行规格

> 日期：2026-12-03。来源：`E:/Github Project/.archive/dispatch-2026-12-03-round2.md` §五。
> 本文只定义实现与验收，不代表功能已经实现。所有路径相对于 `DiskPulse-poc/`，行号以 2026-12-03 的 `master @ 66f39f6` 为准。

---

## 规格一：Qt 客户端渲染 `blocked_details`

### 1. 目标

让 `qt-app` 清理页在“已拦截”行显示**服务端给出的具体拒绝原因**，而不是只显示笼统的 `Blocked`。

本规格不改变 Rust wire 格式、清理规则或删除行为，只补 Qt 对已有字段的消费。

### 2. 当前事实

1. Qt 清理页先调用 `scan_cleanup_candidates`，再用候选调用 `preview_cleanup`：`qt-app/ui/cleanup_page.cpp:272-285,566-575`。
2. `DeskApiClient::command()` 把命令发到 `POST /desktop/cmd/<name>`：`qt-app/core/desk_api_client.cpp:13-16,33-51`。
3. Rust Tauri 命令 `preview_cleanup` 直接返回 `cleaner::preview_cleanup(items)`：`src-tauri/src/lib.rs:473-477`。
4. Web/Qt 通道经 `handle_desktop_command()` 进入统一 `handle_command()`：`src-tauri/src/web/mod.rs:373-384`。
5. `CleanPreview` 已包含 `blocked_details: Vec<CleanItemResult>`，且标注为纯增量字段：`src-tauri/src/cleaner/mod.rs:73-88`。
6. `CleanItemResult` 已包含 `path`、`name`、`size_bytes`、`status`、`reason`、`original_path`：`src-tauri/src/cleaner/mod.rs:35-45`。
7. Qt 当前 `Row` 只有 `path/risk/status/bytes`，没有原因字段：`qt-app/ui/cleanup_page.h:42-47`。
8. Qt 当前 `populate()` 只读取 `accepted`、`blocked`、`unsafe_items`，完全没有读取 `blocked_details`：`qt-app/ui/cleanup_page.cpp:431-450`。
9. 表格第 4 列是状态列：`qt-app/ui/cleanup_page.cpp:205-230,496-503`。

### 3. 关键数据陷阱：必须按路径匹配，不能按数组下标匹配

`CleanPreview::blocked_details` 的注释写着“与 `blocked` 同序同长”（`src-tauri/src/cleaner/mod.rs:78-84`），但实现并非总是如此：

- 前置判定失败：同时 push 到 `blocked_details` 和 `blocked`（`src-tauri/src/cleaner/mod.rs:278-288`）。
- `rule_check()` 失败：只 push 到 `unsafe_items` 和 `blocked`，不会 push 到 `blocked_details`（`src-tauri/src/cleaner/mod.rs:291-302`）。

因此 `blocked_details.len()` 可能小于 `blocked.len()`。Qt 必须建立 `path -> reason` 映射，再按路径回填；按下标访问会产生错位或越界。

### 4. 数据契约

IPC 命令：

```text
preview_cleanup
  request:  { "items": [CleanItem, ...] }
  response: { "id": "...", "ok": true, "payload": CleanPreview }
```

`CleanPreview` 字段：

```text
accepted:        [{path, name, size_bytes, risk_level, safe_to_delete}, ...]
blocked:         [{path, name, size_bytes, risk_level, safe_to_delete}, ...]
blocked_details: [{path, name, size_bytes, status, reason, original_path}, ...]
validation:      {allowed, valid_items, blocked_items, total_bytes, blocked_reason}
unsafe_items:    [{path, name, size_bytes, status, reason, original_path}, ...]
```

`reason` 的四种服务端文案及 Qt 映射：

| Rust `reason` | Qt 显示文案 |
|---|---|
| `Path is in a system-protected location` | `系统保护路径，禁止清理` |
| `Path does not match whitelist pattern` | `不在清理白名单内` |
| `Marked unsafe by server-side risk derivation` | `服务端风险判定为不可删除` |
| `Risk level too high (high|medium|low) to clean` | `风险等级过高（高/中/低），禁止清理` |

四处文案的产生位置：`src-tauri/src/cleaner/mod.rs:243-263`。

未知 `reason` 不允许显示为空或伪装成“正常”；回退为 `服务端拦截原因：<原始 reason>`。`reason` 为 `null` 时回退为 `服务端未返回具体原因`。

### 5. 实现步骤

#### 5.1 增加可单测的原因映射函数

新增：

- `qt-app/ui/cleanup_reason.h`
- `qt-app/ui/cleanup_reason.cpp`

导出纯函数：

```cpp
QString blockedReasonText(const QString &rawReason);
```

要求：

- 只做文案映射，不读文件、不发 IPC、不改风险判定。
- 支持四种已知 reason；最后一种按 `high/medium/low` 映射为“高/中/低”。
- 未知 reason 和空 reason 使用上面的回退文案。
- 在 `qt-app/CMakeLists.txt:11-27` 的 `diskpulse_qt_app` 源文件列表加入这两个文件。

#### 5.2 扩展 Qt 行模型

修改 `qt-app/ui/cleanup_page.h:42-47`：

```cpp
struct Row {
    QString path;
    QString risk;
    QString status;
    quint64 bytes = 0;
    QString reason;
};
```

#### 5.3 按路径合并原因

修改 `qt-app/ui/cleanup_page.cpp:431-450` 的 `populate()`：

1. 遍历 `payload["blocked_details"]`，建立 `QHash<QString, QString>`。
2. 遍历 `payload["unsafe_items"]`，用其 `reason` 覆盖或补充同一路径的映射。
3. 路径 key 统一为 `QDir::cleanPath(QDir::fromNativeSeparators(path))`；Windows 上再将 key 转为小写，保证 `QHash` 查找等价于 `Qt::CaseInsensitive`。
4. `append(blocked, "Blocked")` 时从映射取原因；`append(unsafe_items, "Blocked")` 时优先使用元素自身 `reason`。
5. 继续保留现有 `seen` 去重和按字节数稳定排序：`qt-app/ui/cleanup_page.cpp:434-455`。
6. 不为 accepted 行设置原因。

#### 5.4 渲染到“已拦截”行的提示

修改 `qt-app/ui/cleanup_page.cpp:481-503` 的 `refreshFilter()`：

- 状态列继续显示 `已拦截`，不新增列，避免破坏现有 4 列布局。
- 对 `Blocked` / `Protected` 行调用 `status->setToolTip(row.reason)`。
- 原因为空时使用 `服务端未返回具体原因`。
- 路径列原有 tooltip 继续显示完整路径，不覆盖：`qt-app/ui/cleanup_page.cpp:481-482`。
- `cleanAccepted()` 继续只发送 `Accepted` 行：`qt-app/ui/cleanup_page.cpp:287-310`，不得因新增原因字段改变删除集合。

### 6. 验收判据

1. **纯函数测试**：四种已知 reason 全部命中预期中文；`high/medium/low` 三种动态等级分别正确；未知 reason 和空 reason 走回退。
2. **路径映射测试**：构造 `blocked_details` 与 `blocked` 不同长度、不同顺序的 payload，Qt 仍能把原因显示到正确路径。
3. **GUI/控件测试**：对 `Blocked` 行的状态 item 调用 `toolTip()`，得到映射后的中文；`Accepted` 行 tooltip 为空。
4. **三态安全回归**：`Blocked` 行不会出现在 `cleanAccepted()` 提交的 `items` 中；`Protected` 行仍不可选。
5. **构建与格式**：`qt-app` 正常构建；`git diff --check` 通过。
6. **不回归**：现有清理页 4 列宽度、按大小降序、搜索和风险过滤行为不变。

### 7. 非目标

- 不修改 `CleanPreview` 或 `CleanItemResult` 的 Rust 结构。
- 不修改 `blocked_reason()` 的服务端语义。
- 不把 `blocked_details` 变成删除依据；删除仍只走 `accepted`。
- 不为本规格增加新表格列或新的清理确认流程。

---

## 规格二：`clean_items` 大 batch 卡顿改造

### 1. 目标与已知基线

把一次约 1.8 万文件、耗时 189.5 秒的清理从“长时间无反馈”变成“可观察、可取消、可验收”的批处理。

基线来源：`E:/Github Project/.archive/dispatch-2026-12-03-round2.md:231-234`。该数字是派单给出的实测现象，不是本规格重新跑出的结果。

本规格给出两条独立改法，**不替实现者选择**；两者可以组合，但都不能削弱现有安全语义。

### 2. 当前调用链与卡点

1. Qt `CleanupPage::cleanAccepted()` 只设置静态状态，然后发送 `clean_items`，超时 5 分钟：`qt-app/ui/cleanup_page.cpp:287-338`。
2. Qt 网络层本身是异步 `QNetworkAccessManager`，不会在 UI 线程直接执行删除：`qt-app/core/desk_api_client.cpp:33-51`。
3. Web/Qt 通道在请求线程内同步调用 `clean_items_with_progress(items, None, |_| {})`，进度回调被丢弃：`src-tauri/src/web/mod.rs:795-808`。
4. `clean_items_with_progress()` 本身支持取消 token 和进度回调：`src-tauri/src/cleaner/mod.rs:417-427`。
5. 每个 accepted 项删除前都会调用 `measure_bytes()`：`src-tauri/src/cleaner/mod.rs:498-518`。
6. `measure_bytes()` 对目录用 `jwalk::WalkDir` 递归统计文件大小，然后才执行 `move_to_trash()`：`src-tauri/src/cleaner/mod.rs:363-395,513-518`。
7. Tauri 原生 `clean_items` 会发 `clean-progress`，但 Web/Qt 的 `clean_items` 分支传的是空回调：`src-tauri/src/lib.rs:479-485` 对比 `src-tauri/src/web/mod.rs:795-808`。

因此“卡”不是 Qt  UI 线程直接跑删除，而是：

- sidecar 的请求线程在一个同步调用里跑完整批；
- Qt 侧看不到进度，也拿不到取消入口；
- 每个目录在删除前都被完整递归测量，磁盘 IO 集中且不可观察；
- 189.5 秒内界面只有一句“正在清理…”，用户无法区分“还在测量”“正在删除”还是“已经卡死”。

### 3. 共同约束

以下约束适用于方案 A 和方案 B：

- 不得信任 Qt 传来的 `size_bytes`、`safe_to_delete` 或 `risk_level`；服务端仍须 `rederive()` 和 `safety_check()`：`src-tauri/src/cleaner/mod.rs:398-415,498-511`。
- 不得把浏览器通道改成可写；只有带 desktop session 的 `/desktop/cmd/` 能启动清理：`src-tauri/src/web/mod.rs:373-384,780-808`。
- 不得改变回收站语义；`freed_bytes` 的真实含义仍是“已移入回收站 N 字节”，不是“磁盘可用空间增加 N 字节”：`src-tauri/src/cleaner/mod.rs:369-371`。
- 不得让同一批 items 因双击、重试或事件重放被执行两次。
- 任何取消都必须在当前项完成后停止，不能打断正在进行的 `move_to_trash()`：`src-tauri/src/cleaner/mod.rs:419-420,468-487`。

### 4. 方案 A：异步清理任务

#### 4.1 目标

启动命令立即返回，清理在后台 worker 执行；Qt 通过事件轮询显示进度并支持取消。

#### 4.2 Rust 侧改动

新增命令与状态，建议落在 `src-tauri/src/web/mod.rs` 和 `src-tauri/src/lib.rs`：

```text
start_clean_items(items) -> { job_id }
get_clean_items(job_id)  -> { state, progress, result? }
cancel_clean_items(job_id) -> { accepted: bool }
```

实现要求：

1. 在 `web/mod.rs` 增加 `CleanJobRegistry`，使用 `Mutex<HashMap<String, CleanJob>>` 管理任务。
2. `CleanJob` 至少包含：`job_id`、`state`、`CleanProgress`、`Arc<AtomicBool>` cancel token、最终 `CleanResult`。
3. `start_clean_items` 只做参数解析、任务登记和 `thread::spawn`，在 100ms 内返回 `job_id`。
4. worker 调用现有 `cleaner::clean_items_with_progress(items, Some(cancel_token), callback)`，不重写删除逻辑：`src-tauri/src/cleaner/mod.rs:421-535`。
5. 每收到 progress，推送新事件 `clean-job-progress`，负载为 `{job_id, progress}`；不要直接复用裸 `clean-progress`，避免与 Tauri 事件混淆。
6. 完成时推送 `clean-job-complete`，负载为 `{job_id, result}`。
7. `get_clean_items` 用于断线重连后补状态；`cancel_clean_items` 只设置 cancel token，立即返回。
8. 任务完成后保留结果至少 60 秒，供 Qt 补拉；registry 设置最大任务数，防止内存无限增长。
9. `src-tauri/src/lib.rs` 注册新命令；旧 `clean_items` 可保留给 CLI/兼容路径，但 Qt 改用异步命令。
10. 修改 `clean_items_with_progress()` 的取消分支：收到取消后，把尚未处理的 accepted 项逐条记为 `Skipped / Cancelled by user`，确保 `succeeded + skipped + failed == total`；当前正在移动的项仍先完成，不强行中断。

#### 4.3 Qt 侧改动

涉及文件：

- `qt-app/core/desk_api_client.h/.cpp`
- `qt-app/ui/cleanup_page.h/.cpp`
- `qt-app/ui/main_window.cpp`

实现要求：

1. `DeskApiClient` 增加 `startCleanItems()`、`getCleanItems()`、`cancelCleanItems()`。
2. `CleanupPage` 增加 `m_cleanJobId`、`m_cleanRunning`、进度显示和取消按钮。
3. `cleanAccepted()` 改为调用 `start_clean_items`，收到 `job_id` 后禁用“执行清理”，显示 `0 / N`。
4. 在 `MainWindow` 创建 `CleanupPage` 的位置连接 `EventPoller::eventReceived`：`qt-app/ui/main_window.cpp:213-214`。
5. `CleanupPage` 处理 `clean-job-progress`：更新当前项、完成数、总数和状态文案。
6. `CleanupPage` 处理 `clean-job-complete`：调用现有 `removeSucceededRows()` 保留 Skipped/Failed 行，并恢复按钮：`qt-app/ui/cleanup_page.cpp:376-428,592-600`。
7. 取消按钮调用 `cancel_clean_items`，界面进入“正在取消…”，直到完成事件或超时。
8. 双击/重复点击必须复用同一个 `job_id`，不得启动第二个任务。

#### 4.4 方案 A 验收

1. 对 1.8 万文件夹具调用 `start_clean_items`，启动响应 P95 < 100ms。
2. 首条 `clean-job-progress` 在 1 秒内到达；Qt 在处理事件期间仍能响应窗口拖动和按钮点击。
3. 进度事件包含正确 `job_id/current/total/current_item/status`。
4. 取消后当前项完成即停止；最终 `succeeded + skipped + failed` 与任务总数一致。
5. 断线后重连，通过 `get_clean_items` 能补到最终状态，不重复执行。
6. 同一 `job_id` 的完成事件重复投递不会重复删文件或重复更新行。
7. 浏览器通道调用三个新命令仍返回 403。
8. `cargo test`、`cargo clippy -- -D warnings`、Qt 构建和 `git diff --check` 通过。

### 5. 方案 B：缩短 `measure_bytes` 路径

#### 5.1 目标

保留“服务端真实测量”的安全约束，但避免清理阶段对每个目录再次完整遍历。

#### 5.2 核心思路

`scan_cleanup_candidates()` 已经在一趟深度优先遍历中统计了每个候选的真实字节数：`src-tauri/src/cleanup_scan.rs:1-16,191-278,303-313`。方案 B 复用这份**服务端测量结果**，而不是信任 Qt 自报的 `size_bytes`。

禁止直接写成 `measured_bytes = item.size_bytes`；那会重新引入当前注释明确反对的客户端谎报问题：`src-tauri/src/cleaner/mod.rs:363-367`。

#### 5.3 Rust 侧改动

涉及文件：

- `src-tauri/src/cleanup_scan.rs`
- `src-tauri/src/cleaner/mod.rs`
- `src-tauri/src/web/mod.rs`

实现要求：

1. 在 `cleaner` 增加有界 `MeasurementCache`，只由服务端扫描路径写入。
2. `scan_cleanup_candidates()` 产出候选时，登记 `path -> MeasurementEntry`。
3. `MeasurementEntry` 至少包含：规范化路径、真实字节数、根目录身份、根目录最后写入时间、扫描时间、后代条目数。
4. Windows 根目录身份使用卷序列号 + 文件 ID；其他平台使用可用的稳定文件标识。无法取得稳定身份时不允许缓存命中。
5. `measure_bytes()` 先查缓存；只有路径、根身份、根写入时间全部匹配且扫描时间在保守 TTL 内才命中。任何不确定都回退到现有 `jwalk` 全量测量：`src-tauri/src/cleaner/mod.rs:372-395`。
6. 缓存设置容量上限和 LRU 淘汰；进程重启自然失效。
7. `clean_items_with_progress()` 仍保留删除前 `safety_check()`；缓存只影响字节测量，不影响路径白名单、风险等级或回收站调用。
8. 如产品要求“扫描后深层文件变化也必须立即反映”，则必须增加文件变更 Journal/通知使缓存失效；做不到时方案 B 不可验收，不能假装缓存永远新鲜。

#### 5.4 可观测性要求

即使采用方案 B，也应把测量阶段纳入进度：

1. 将 `measure_bytes()` 改为 `measure_bytes_with_progress_and_cancel(path, cancel, on_measure)`。
2. 目录遍历每处理 2000 个文件或每 300ms 发一次测量进度，节流规则与现有扫描一致：`src-tauri/src/cleanup_scan.rs:280-291`。
3. `CleanProgress` 增加可选 `phase`（`measuring` / `deleting`），Qt 显示“正在统计大小…”或“正在移入回收站…”。
4. 测量阶段也检查 cancel token；取消后不调用 `move_to_trash()`。

#### 5.5 方案 B 验收

1. **正确性**：同一 1.8 万文件夹具，冷缓存全量测量与现有实现的 `freed_bytes` 逐字节一致。
2. **命中率**：扫描后立即清理且目录未变化时，测量阶段的 `jwalk` 遍历次数为 0；记录实际命中数。
3. **失效**：扫描后新增、删除或修改任意后代文件，缓存必须失效并回退全量测量，结果与重新扫描一致。
4. **防谎报**：Qt 传入伪造 `size_bytes` 时，结果仍等于服务端测量值。
5. **安全回归**：缓存命中不能让系统保护路径、白名单外路径或高风险项进入删除流程。
6. **性能**：同一夹具总耗时记录并对比 189.5s 基线；验收要求不慢于基线，且测量阶段耗时有明确下降。不得用“感觉快了”作为结论。
7. **取消**：测量阶段取消后，当前目录测量停止，该目录不进入回收站。
8. `cargo test`、`cargo clippy -- -D warnings`、Qt 构建和 `git diff --check` 通过。

### 6. 两条方案的取舍边界

| 维度 | 方案 A：异步任务 | 方案 B：缩短测量 |
|---|---|---|
| 主要解决 | 无进度、无取消、启动即长等待 | 删除前重复遍历导致的 IO 时长 |
| 是否改变总删除工作量 | 否 | 可能显著减少重复遍历 |
| 是否改 wire | 增加异步任务命令/事件 | 可能增加 `phase`；缓存本身可不改 wire |
| 主要风险 | 任务状态机、重连、重复投递 | 缓存新鲜度、跨平台文件身份 |
| 最低验收 | 进度/取消/重连/幂等 | 字节正确/失效回退/防谎报 |

如果只能做一项，优先做方案 A，因为它先消除“长时间无反馈”这一确定性问题；方案 B 需要先证明缓存失效策略成立。本文不替实现者做最终排期决策。

### 7. 共同非目标

- 不绕过 `rederive()`、`preview_cleanup()` 或 `safety_check()`。
- 不把浏览器 Web Dashboard 变成可写清理入口。
- 不永久删除文件，不改变回收站语义。
- 不为性能优化修改风险规则、白名单或系统保护路径。
- 不在 Qt UI 线程执行文件遍历或删除。
