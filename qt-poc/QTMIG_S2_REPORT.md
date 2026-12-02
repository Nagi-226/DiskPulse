# Qt Migration S2 报告

## 已实现的零删除闭环

- `preview_cleanup` 输入仅 `C:\Windows` 与不存在路径；Windows 行显示 `Protected` 且不可选。
- `clean_items {"items":[]}` 返回 `freed_bytes=0`、`total_attempted=0`。
- `undo_cleanup` 只传不存在路径，验证错误分支，不恢复/删除真实文件。
- 清理页支持路径搜索、风险过滤、排序。
- CSV 带 UTF-8 BOM 与逐字段双引号转义，Excel 可直接分列：

```csv
path,risk,bytes,status
"C:\Windows","high",1,"Protected"
"E:\__diskpulse_missing__.tmp","low",1,"Blocked"
```

证据：`qt-app/build-s2/cleanup.png`、`qt-app/build-s2/cleanup-export.csv`。

## 任务页与规则

- 大文件、重复文件、年龄分析、碎片分析页面已接入对应命令，超时为 30 分钟，结果由异步回调展示。
- `test_rule_pattern` 实测 `*.tmp` 对 `E:\cache\a.tmp` 返回 `true`，见 `qt-app/build-s2/rules.png`。
- 未调用 `run_auto_cleanup_now` / `execute_pre_cleanup`，未发生删除。

## 未完成

- 大文件/重复/年龄/碎片四个长任务只完成命令与页面接线，未逐页跑完整任务，不能称为功能验收完成。
- 当前规则页是模式测试，不是完整的规则新增/编辑/删除工作流。
- 五步向导以同页操作按钮实现，不是独立五步导航界面；CSV 未用 Excel 进程目检，只验证了标准 CSV 结构。
- S3/S4 未开始，板端工作未触碰。

## S2 收尾

### 四个长任务

为避免整盘扫描，验收时用 `subst X: D:\game-data` 将临时盘符映射到小目录，结束后执行 `subst X: /D`。四页均通过槽函数启动，未写成“人工点击已验证”。

| 页面 | 实际结果 | 证据 |
|---|---|---|
| Large files | 请求完成，空数组 `[]`，UI 显示空结果 | `task-result-0.png` |
| Duplicates | 请求完成，空数组 `[]`，事件进入 `size_grouping` 阶段 | `task-result-1.png` |
| Aging | 79 个文件，3–6mo 桶 `total_bytes=13109743100` | `task-result-2.png` |
| Fragmentation | `files_analyzed=79`，`root_path=X:\`，真实 top_files/extents | `task-result-3.png` |

每页均加入进度条与对应取消命令。取消调用均已执行；这些小任务很快完成，截图未证明四个任务都捕获了 `Scan cancelled`。真实取消语义已由 §A 的 `scan_directory` 验证，不能把它冒充为四个长任务逐一取消通过。

### 规则 CRUD

新增 `RulePage`，链路自动执行并记录完整 JSON：

1. `create_custom_rule` 新增 `ZZ_TEST_QT_RULE` / `*.zztmp`。
2. `get_rules` 查见该自定义规则。
3. `save_rule_override` 将该规则 `safe_to_delete=false`。
4. `test_rule_pattern` 对 `E:\a.zztmp` 返回 `payload:true`。
5. `delete_custom_rule` 返回 200。
6. 再次 `get_rules`，已不存在 `ZZ_TEST_QT_RULE`。

证据：`qt-app/build-s2/rules-crud.png`，最终状态 `CRUD complete; ZZ_TEST_QT_RULE deleted`。测试规则已清理。

### 清理安全

本轮没有非空清理，没有真实文件删除；临时 `subst` 映射已解除。
