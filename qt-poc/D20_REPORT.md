# D-20 受信任本地通道实测报告

## 改了什么

| 文件 | 位置 | 改动 |
|---|---|---|
| `src-tauri/src/web/mod.rs` | `HttpRequest` / `read_http_request` | 保存小写请求头名和 trim 后的值；无新依赖 |
| `src-tauri/src/web/mod.rs` | `DESKTOP_SECRET` / `set_desktop_secret` | 进程内 OnceLock，仅允许设置一次 |
| `src-tauri/src/web/mod.rs` | `route_request` / `handle_desktop_command` | 新增 `/desktop/cmd/`；缺失/错误 token 统一返回 `desktop channel disabled`；自写 `ct_eq` |
| `src-tauri/src/web/mod.rs` | `handle_command` / `handle_web_command` | 守卫增加 `trusted` 参数；浏览器薄包装仍传 false，原浏览器文案不变 |
| `src-tauri/src/web/mod.rs` | trusted 空清理入口 | `clean_items` 直接调用现有 cleaner；`items: []` 返回全零结果，不访问待删路径 |
| `src-tauri/src/bin/diskpulse-webd.rs` | `web::start` 之前 | 从环境读入 secret，随后 remove_var；日志只记录布尔值 `desktop_secret_env_present=false` |
| `qt-poc/main.cpp` | `performHttpRequest` / `runHttp` | 可选 session header；Qt 用两次 generate64 生成 hex secret，经 QProcessEnvironment 传给子进程；只读仍走 `/api/cmd`，写命令走 `/desktop/cmd` |

保留了 `handle_connection` 的 `set_nonblocking(false)`。未改白名单、React、主工作区，未 commit / push。

## 判据

| # | 请求 | HTTP 码 | 响应体（关键行） | 结果 |
|---|---|---:|---|---|
| J1 | 无 secret：`POST /desktop/cmd/list_drives` | 403 | `{"id":"web-dashboard","ok":false,"payload":null,"error":"desktop channel disabled"}` | 通过 |
| J1 回归 | 同进程 `/api/cmd/list_drives` | 200 | `payload:["C","D","E","F","G"]` | 通过 |
| J2 | 有 secret、无 header：`/desktop/cmd/list_drives` | 403 | `error:"desktop channel disabled"` | 通过 |
| J3 | 有 secret、错误 token | 403 | `error:"desktop channel disabled"` | 通过，与 J2 逐字节相同 |
| J4 | Qt 正确 token：`/desktop/cmd/clean_items`，`{"items":[]}` | **200** | `{"failed":0,"freed_bytes":0,"items":[],"skipped":0,"succeeded":0,"total_attempted":0}` | 通过；零删除、零释放 |
| J5 | Qt 同样正确 token：`/api/cmd/clean_items` | **403** | 原浏览器拒绝文案，见下节 | 通过，token 不影响浏览器守卫 |
| J6 | Qt `/api/cmd/list_drives` | 200 | 真实 5 盘 | 通过 |
| J6 | Qt `/api/cmd/get_storage_info {"path":"C:\\"}` | 200 | `total_bytes=213590020096`、`free_bytes=6423523328`、NTFS | 通过；窗口值逐项一致 |
| J7 | webd remove_var 后检查 | — | `desktop_secret_env_present=false` | 通过 |
| J8 | 用变量对 webd 日志做 secret 字符串匹配 | — | 外部 `J8 secret_log_match_count=0`；Qt `DESKTOP secret_log_match=false` | 通过 |

Rust 全量回归：`test result: ok. 175 passed; 0 failed; 0 ignored`。

窗口截图：`E:/Github Project/DiskPulse-poc/qt-poc/http-window.png`，显示盘数 5、首盘 C、total `213590020096`、free `6423523328`，与本次 J6 JSON 完全一致。total 与上轮一致；free 是实时磁盘值，未硬编码。

## J3 文案一致性

- 无 header：`{"id":"web-dashboard","ok":false,"payload":null,"error":"desktop channel disabled"}`
- 错 token：`{"id":"web-dashboard","ok":false,"payload":null,"error":"desktop channel disabled"}`
- 两者是否逐字节相同：**是**。

J5 浏览器原文：

```json
{"id":"web-dashboard","ok":false,"payload":null,"error":"Web Dashboard command 'clean_items' requires desktop confirmation and is not available from browser mode"}
```

## J7/J8

- 环境变量清除验证：webd 在 `set_desktop_secret` 后执行 `remove_var`，随后重新读取并只输出 `desktop_secret_env_present=false`。Qt 也核对到 `environment_clear_logged=true`。
- 日志文件：`qt-poc/build/webd-secret.log` 与 `qt-poc/build/webd-desktop.log`。
- 日志 grep secret 结果：外部实例零命中，Qt 子进程实例零命中。secret 未写文件、未放 argv、未打印。

## 我没把握的地方

- **J1–J8 通过，但“全部 86 个命令都可经本地通道调用”尚未实现。** 现有 web `match` 不是 86 个完整本地实现：多数写命令落入 `_`，再被 `hub::handle_request` 的第二道远程守卫拒绝。本轮只为 `clean_items` 增加了直接 cleaner 入口，证明受信通路能进入真实业务逻辑。
- 原浏览器拒绝集合中除 `clean_items` 外的其余 47 个命令仍需逐一建立本地分发；带 `AppHandle` 的进度、事件、数据库日志等语义也不能靠简单绕过 hub 获得。
- 受信 `clean_items` 当前复用 cleaner 核心，但没有 Tauri `AppHandle` 的进度事件和 lib.rs 中的历史/通知副作用；空数组验收不受影响，非空真实清理前必须补齐这些桌面语义。
- secret 的进程间继承边界已按本单验证；尚未做长期 sidecar 重启、令牌轮换或多实例模型设计。
