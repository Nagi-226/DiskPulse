# D-20c 止损点 1 报告：健康检查有界等待 + 事件出口

## §1 get_disk_health

- 根因 / 采用方案：未继续定位底层 SMART/WMI 阻塞点；仅在受信桌面分发新增线程 + `mpsc::recv_timeout(5s)`，浏览器 `/api/cmd` 分支不变。
- `{"drive":"C"}` 实测：**5412 ms，HTTP 403**，明确超时响应：

```json
{"id":"web-dashboard","ok":false,"payload":null,"error":"disk_health timeout after 5s (drive=C)"}
```

满足 6 秒内必定返回，不再挂起 UI。超时后后台 worker 仍可能继续底层调用，本方案是有界等待，不是底层阻塞根因修复。

## §2 事件出口

- 新增 512 条 VecDeque 环形缓冲和 AtomicU64 序列号。
- `GET /desktop/events?since=N` 复用同一 secret、同一个小写 header 查询和 `ct_eq`。
- 正确 token、空缓冲实测：HTTP 200：

```json
{"id":"web-dashboard","ok":true,"payload":{"events":[],"next":0},"error":null}
```

- 无 token：HTTP 403，`error:"desktop channel disabled"`。
- 错 token：HTTP 403，响应与无 token 逐字节相同。
- 事件生产方和最后 8 条重命令尚未接入，因此本轮没有宣称 J4 扫描进度已产生。

## §3 覆盖表（J2）

本止损点不增加命令覆盖：仍为 `implemented=78 / unsupported=0 / hub_fallback=8`。最后 8 条留下一阶段，未伪报 `hub_fallback=0`。

## 判据

| # | 操作 | 结果 |
|---|---|---|
| J1 | 桌面 get_disk_health `{"drive":"C"}` | 5412 ms 返回明确 5 秒超时，低于 6 秒上限 |
| J6 | 无 token / 错 token 访问 `/desktop/events` | 均 403，文案完全相同 |
| 正确 token 轮询 | `/desktop/events?since=0` | 200，空 events、next=0 |
| Rust 回归 | `cargo test --release` | **175 passed，0 failed** |
| clippy | `cargo clippy -- -D warnings` | 退出码 0 |

## 安全确认

- 是否跑过全盘扫描：**没有**。
- 是否有文件被删除：**没有**。
- settings 是否已恢复原值：**是**，本轮未修改 settings。
- 未 commit / push，主工作区未触碰。

## 我没把握的地方

- 健康检查只是响应超时保护，底层阻塞调用未取消，仍需后续根因治理。
- 事件缓冲目前证明路由、空结果与鉴权；真实扫描事件、`since` 增量和取消链路需下一阶段验收。
- 最后 8 条 AppHandle 命令仍未实现。
