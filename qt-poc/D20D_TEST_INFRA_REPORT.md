# D-20D 测试基建报告（P0-A / P0-B）

## P0-A 测试清单

- 原补丁 `DISKPULSE_TEST_MANIFEST=1 + cargo:rustc-link-arg` 可恢复 lib 测试，但设置变量后完整构建会把 `resource.lib` 重复传给 bin，实测 LNK1123。
- 最终采用 `#[cfg(all(test, windows, diskpulse_test_manifest))]` 下的 `#[link(name="resource", kind="static")]`；build.rs 仅设置 cfg 和 OUT_DIR 搜索路径，不向 bin 追加链接参数。

实测：

| 检查 | 结果 |
|---|---|
| `DISKPULSE_TEST_MANIFEST=1 cargo test --lib` | **175 passed; 0 failed** |
| 不设变量 `cargo build --release` | 通过 |
| 设变量 `cargo build --release` | 通过，无重复 resource.lib |

## P0-B clippy

- `cleaner/mod.rs`：`last()` → `next_back()`，等价替换。
- `lib.rs`：将 `mod tests` 移到所有非测试 item 之后，注册表和 run 函数体未改。
- `cargo clippy --release --all-targets -- -D warnings`：通过。
- 再次 `DISKPULSE_TEST_MANIFEST=1 cargo test --lib`：175 passed。

## 181 vs 175 对账

源码 `#[test]` 共 181，Windows 测试桩列出 175。缺少的 6 条全部是条件编译，非 ignore、非宏重复：

- `mft-scanner` 门控 4 条：`mft_strategy_requires_admin_flag`、`parses_usn_record_v2_name_and_parent`、`aggregates_records_into_top_level_dirs`、`admin_privilege_check_is_callable`。
- Linux inotify 1 条：`parse_inotify_events_reads_multiple_records`。
- Linux `/proc/mounts` 1 条：`parses_external_mounts_from_proc_mounts`。

181 - 4 - 1 - 1 = 175，口径自洽。

## 死依赖

- `package.json` / `package-lock.json` 删除 `d3`、`@types/d3`、`lucide-react`。
- lock 删除 63 个条目；保留 `echarts`。
- 未 npm install；临时 junction 复用主仓 node_modules，结束后用 `cmd /c rmdir` 安全解除。
- `npm run typecheck`：0 error。
- `npm run build:web`：683 modules，成功。

## 边界

未改 D-20 通道；未调用自动清理、未删除文件；未触碰主仓和板端工作。
