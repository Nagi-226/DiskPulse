# Quest A-3：Qt → Rust HTTP 链路修复报告

## Stage（实际做到哪个）

Stage 1 和授权的 Stage 2 都已实施并分别构建、实测，但均未通过。随后执行了诊断 1（裸 `QTcpSocket`）；两次均收到服务端 `400 Missing HTTP headers`。按两轮限制停止，未继续改请求读取逻辑。

## 改了什么

| 文件 | 函数 | 改动 |
|---|---|---|
| `qt-poc/main.cpp` | `performHttpRequest` | 每请求独立堆分配 QNAM，finished 后销毁；5 秒超时；打印数值错误码、错误名和 HTTP 状态 |
| `qt-poc/main.cpp` | `pauseBetweenHttpRequests` / `runHttp` | 四请求严格串行，请求间等待 300 ms；裸盘符转换为 `C:\`；窗口增加 total/free 原始字节对账 |
| `qt-poc/main.cpp` | `runRawHttp` | 诊断专用 QTcpSocket health GET；第二次移除连接后、写入前的日志延迟 |
| `src-tauri/src/web/mod.rs` | `run_web_server` | 仅 Stage 2 授权的两项：每连接一个线程；非 WouldBlock accept 错误等待 10 ms 后继续 |

未改路由、守卫、响应头、React、主工作区，未 commit / push。

## 判据

| # | 请求 | HTTP 码 | error 码/名 | 响应关键行 | 结果 |
|---|---|---:|---|---|---|
| J1 | Qt + webd 构建 | — | — | Qt 链接成功；Rust `Finished release profile [optimized] target(s) in 1m 08s` | 通过，0 error |
| J2 | Stage 1 health | 200 | `0(Unknown error)` | `{"mode":"localhost_read_only","service":"diskpulse-web","version":"0.9.3"}` | 单次通过 |
| J2 | Stage 2 health | 0 | `2(Connection closed)` | 空响应 | 失败 |
| J3 | Stage 1 list_drives | 200 | `0(Unknown error)` | `payload:["C","D","E","F","G"]` | 单次通过 |
| J3 | Stage 2 list_drives | 0 | `5(Operation canceled)` | 空响应 | 失败 |
| J4 | Stage 1 get_storage_info，参数 `C:\` | 0 | `5(Operation canceled)` | 空响应 | 失败 |
| J4 | Stage 2 | — | — | list 失败后探针改用 get_system_info，未取得 storage JSON | 失败 |
| J5 | Stage 1 / Stage 2 clean_items | 0 | `5(Operation canceled)` | 空响应 | 失败，未得到预期 403 |
| J6 | 窗口真实数字 | — | — | `No drive data returned` | 失败 |
| J7 | 连续三轮 | — | — | Stage 1、Stage 2 都在第 1 轮失败，测试循环停止 | 失败 |

## J6 对账

- 窗口显示：盘数无有效值；首盘无有效值；total 无有效值；free 无有效值。
- J4 JSON：未取得 Qt storage 响应。
- 是否一致：无法对账，J6 未通过。
- 当前截图：`E:/Github Project/DiskPulse-poc/qt-poc/http-window.png`，显示 `No drive data returned`。

## J7 三轮结果

| 轮 | health | list | storage | clean(403) |
|---|---|---|---|---|
| Stage 1 · 1 | 200 / error 0 | 200 / error 0 | 0 / error 5 | 0 / error 5，非 403 |
| Stage 1 · 2–3 | 未运行 | 未运行 | 未运行 | 未运行 |
| Stage 2 · 1 | 0 / error 2 | 0 / error 5 | 未执行 storage | 0 / error 5 |
| Stage 2 · 2–3 | 未运行 | 未运行 | 未运行 | 未运行 |

## 若失败：诊断结论

1. **裸 QTcpSocket**：TCP 连接成功、请求写入成功，但服务端返回：

   ```text
   HTTP/1.1 400 Bad Request
   {"error":"bad_request","message":"Missing HTTP headers"}
   ```

   第二次移除连接后、写入前的日志延迟，结果相同。说明问题不能仅归因于 QNAM 缓存/预连接；服务端在 Qt 请求上未读到完整 `\r\n\r\n`，随后 500 ms 读超时进入解析并返回 400。

2. **服务端 stdout**：只有 `diskpulse web listening on http://127.0.0.1:19742`，没有额外请求日志；400 响应体是实际获得的 `bad_request` 证据。
3. **监听队列**：诊断 1 已给出明确失败边界，未继续执行 netstat，避免在同一问题上扩大尝试。

当前已确认：Stage 2 的 accept/线程改动不足以修复；剩余故障位于 Qt 发送与服务端 `read_http_request` 的完整读取/超时交互。该函数不在本单 Stage 2 授权范围内，因此未修改。

## 我没把握的地方

- 尚未抓到 Qt 实际 TCP 分段，不能断言具体是哪一个发送分片或延迟触发服务端超时。
- `400 Missing HTTP headers` 是确定证据；“500 ms 内未收齐请求”是结合源码的解释，不是抓包结论。
- 本单没有修通 J2–J7；不能把 Stage 1 前两个成功响应写成链路已恢复。
- webd 已停止，worktree 保留；后续若要继续，需要明确授权处理 `read_http_request` 的完整读取逻辑或先进行 TCP 抓包。
