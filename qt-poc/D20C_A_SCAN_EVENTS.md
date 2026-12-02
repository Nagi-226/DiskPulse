# D-20c §A 报告：扫描进度与取消

## §A 进度与取消

| # | 操作 | 结果 | 关键数据 |
|---|---|---|---|
| A1 | 对 `qt-poc/build/CMakeFiles/diskpulse_qt_poc.dir` 执行 `scan_directory` | 通过 | 扫描 HTTP 200；产生 walking / streaming / complete 三类真实事件，next=3 |
| A2 | 第一次记 `next=3`，随后 `GET /desktop/events?since=3` | 通过 | HTTP 200，`events:[]`、`next:3`，旧事件没有重复返回 |
| A3 | 对 `.fingerprint` 小文件目录启动扫描，25 ms 后 `cancel_scan` | 通过 | cancel HTTP 200；扫描 HTTP 403，`error:"Scan cancelled"` |
| A3 | 取消后调用 `list_drives` | 通过 | HTTP 200，真实 `["C","D","E","F","G"]`，服务未退出 |
| A4 | 缓冲上限 | 已实现 | 512 条；达到上限时 `pop_front()` 丢弃最旧，再追加新事件 |
| 回归 | cargo test --release / clippy | 通过 | 175 passed / 退出码 0 |

事件样例（真实完成事件）：

```json
{
  "seq": 3,
  "kind": "scan_progress",
  "data": {
    "current_path": "E:\\Github Project\\DiskPulse-poc\\qt-poc\\build\\CMakeFiles\\diskpulse_qt_poc.dir",
    "drive_letter": "E:",
    "partial_results": null,
    "phase": "complete",
    "processed": 1,
    "total": 1
  }
}
```

- `since` 增量验证：`since=0` 返回 seq 1、2、3；`since=3` 返回空数组。
- 取消后服务存活验证：扫描明确返回 `Scan cancelled` 后，`list_drives` 仍 200。
- `scan_directory` 新增回调式变体，原函数保留为无回调薄包装；浏览器 `/api/cmd` 路径未改。
- `scan_drive` / `scan_drive_dirs` / `find_large_files` / `scan_duplicates` / `analyze_file_aging` 已接入各自进度 kind 和对应取消 token。

## §B 覆盖表

未开始。本段只完成扫描事件与取消，覆盖计数保持 `implemented=78 / unsupported=0 / hub_fallback=8`，未虚报最后 8 条完成。

## §B 判据

留待下一段。

## §C 一句话结论

扫描回调、事件增量和真实取消已打通；最后 8 条 AppHandle 命令尚待 Emitter 改造。

## 安全确认

- 全盘扫描：**没有**。仅扫描 worktree 内小构建目录和 `.fingerprint` 小文件目录。
- 文件删除：**没有**。
- settings 改前/改后/恢复后：本段未修改 settings。
- 未 commit / push，主工作区未触碰。

## 我没把握的地方

- 尚未验证 aging/duplicates/large-files 的真实长任务事件，只完成其代码接线；本段实测为 `scan_progress`。
- 8 条 AppHandle 命令和 scheduler Emitter 尚未开始。
- 取消接口在扫描已经结束时无法 retroactively 取消；本段通过有限目录工作量捕获了真实 `Scan cancelled`，不是 mock。
