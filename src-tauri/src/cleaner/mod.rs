mod pathguard;

pub(crate) use pathguard::{
    derive_risk_lexical, is_inside_install_tree, is_path_allowed, normalize_for_check,
    REBUILDABLE_CACHE_LOOSE_NAME, REBUILDABLE_CACHE_NAMES,
};

use crate::risk::{RiskItem, RiskLevel};
use serde::{Deserialize, Serialize};
use std::path::Path;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;

/// A cleanup candidate validated for preview and execution.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CleanItem {
    pub name: String,
    pub path: String,
    pub size_bytes: u64,
    pub risk_level: RiskLevel,
    pub safe_to_delete: bool,
}

/// Per-item cleanup status.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub enum CleanItemStatus {
    /// Successfully moved to Recycle Bin.
    Success,
    /// Skipped — no error, but blocked by safety rules.
    Skipped,
    /// Failed with an error reason.
    Failed,
}

/// Detailed result for a single cleaned item.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CleanItemResult {
    pub path: String,
    pub name: String,
    pub size_bytes: u64,
    pub status: CleanItemStatus,
    pub reason: Option<String>,
    /// Original path before deletion (for undo reference).
    pub original_path: Option<String>,
}

/// Result of a restore operation.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RestoreResult {
    pub attempted: usize,
    pub restored: usize,
    pub failed: usize,
    pub items: Vec<RestoreItemResult>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RestoreItemResult {
    pub original_path: String,
    pub restored: bool,
    pub reason: Option<String>,
}

/// Validation result before any cleanup action is allowed.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CleanValidationResult {
    pub allowed: bool,
    pub valid_items: usize,
    pub blocked_items: usize,
    pub total_bytes: u64,
    pub blocked_reason: Option<String>,
}

/// Cleanup preview payload returned to the frontend.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CleanPreview {
    pub accepted: Vec<CleanItem>,
    pub blocked: Vec<CleanItem>,
    /// 每个 `blocked` 条目被拒的**具体**原因（与 `blocked` 同序同长）。
    ///
    /// 为什么单独开一个字段而不是把 `blocked` 换成 `CleanItemResult`：
    /// `blocked` 是既有 wire 格式（Qt 侧在读），换类型会连带丢掉
    /// `risk_level` / `safe_to_delete`。这里是**纯增量**，老调用方不受影响。
    #[serde(default)]
    pub blocked_details: Vec<CleanItemResult>,
    pub validation: CleanValidationResult,
    /// Items that failed pre-delete safety checks (locked files, missing paths, etc.)
    pub unsafe_items: Vec<CleanItemResult>,
}

/// Cleanup execution result with per-item tracking.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CleanResult {
    pub total_attempted: usize,
    pub succeeded: usize,
    pub skipped: usize,
    pub failed: usize,
    pub freed_bytes: u64,
    pub items: Vec<CleanItemResult>,
}

/// Progress event emitted during batch cleanup.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CleanProgress {
    pub current: usize,
    pub total: usize,
    pub current_item: Option<String>,
    pub status: Option<String>,
}

impl From<&RiskItem> for CleanItem {
    fn from(item: &RiskItem) -> Self {
        Self {
            name: item.name.clone(),
            path: item.path.clone(),
            size_bytes: item.size_bytes,
            risk_level: item.risk_level.clone(),
            safe_to_delete: item.safe_to_delete,
        }
    }
}

// ── Safety validation ──────────────────────────────────────

// 白名单已下沉到 pathguard（`is_path_allowed`）：它现在是"目录身份识别"，
// 与删除期/扫描期共用的判定放在一起，避免又出现两套实现。
// 旧实现是 9 条自由子串匹配（`/temp/` `/tmp/` …），任何路径里出现这几个词就算
// 白名单内 —— 于是 `C:\Users\FJL03\api-worker\tmp`（AI worker 的消息队列工作目录，
// 10,349 个文件）只因为目录名叫 tmp 就被判成可删并真被删掉。

pub(crate) fn is_path_safe_for_cleanup(path: &str) -> bool {
    let normalized = format!("/{}/", path.replace('\\', "/").to_lowercase());
    !(normalized.contains("/windows/")
        || normalized.contains("/program files/")
        || normalized.contains("/program files (x86)/")
        || normalized.contains("/system volume information/")
        || normalized.contains("/$recycle.bin/")
        || normalized.contains("/windows/installer/"))
}

fn check_file_locked(path: &str) -> bool {
    use std::os::windows::ffi::OsStrExt;
    use windows::core::PCWSTR;
    use windows::Win32::Foundation::HANDLE;
    use windows::Win32::Storage::FileSystem::{
        CreateFileW, FILE_ATTRIBUTE_NORMAL, FILE_FLAG_BACKUP_SEMANTICS, FILE_GENERIC_READ,
        FILE_SHARE_DELETE, FILE_SHARE_READ, FILE_SHARE_WRITE, OPEN_EXISTING,
    };

    let wide: Vec<u16> = std::ffi::OsStr::new(path)
        .encode_wide()
        .chain(std::iter::once(0))
        .collect();

    // 打开**目录**必须带 FILE_FLAG_BACKUP_SEMANTICS，否则 CreateFileW 必然失败，
    // 于是每个目录候选都被判成"被占用" —— 而扫描产出的候选全是目录，
    // 结果就是清理永远删不掉任何东西（实测：目录 skipped、同目录下文件 succeeded）。
    let is_dir = std::fs::metadata(path)
        .map(|meta| meta.is_dir())
        .unwrap_or(false);
    let flags = if is_dir {
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_BACKUP_SEMANTICS
    } else {
        FILE_ATTRIBUTE_NORMAL
    };

    let handle: Result<HANDLE, _> = unsafe {
        CreateFileW(
            PCWSTR(wide.as_ptr()),
            FILE_GENERIC_READ.0,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            None,
            OPEN_EXISTING,
            flags,
            None,
        )
        .map_err(|_| ())
    };

    if let Ok(h) = handle {
        unsafe { windows::Win32::Foundation::CloseHandle(h).ok() };
        false
    } else {
        true
    }
}

/// Rule-based checks only — no filesystem access. Used during preview.
fn rule_check(item: &CleanItem) -> Result<(), String> {
    // 先规范化：`C://Windows.//Temp` 这类写法能同时绕过黑名单、命中白名单；
    // 8.3 短名 `C://PROGRA~1//` 同理。判定必须基于真实路径。
    let normalized = normalize_for_check(&item.path);

    // 安装树禁删必须在这里复查 —— 扫描期标的"已拦截"只是显示层，
    // 删除链原来没有这道判定，等于扫描怎么说就怎么删。
    if is_inside_install_tree(&normalized) {
        return Err("Path is inside an installed application tree".into());
    }
    if !is_path_safe_for_cleanup(&normalized) {
        return Err("Path is in a system-protected location".into());
    }
    if !is_path_allowed(&normalized) {
        return Err("Path does not match whitelist pattern".into());
    }
    // 白名单只代表"允许进入"，不代表"可以删"：规则表在这里有否决权，
    // 并把否决它的规则 id 带出来，便于调用方/排障看清原因。
    if let Some(rule_id) = pathguard::veto_reason(&normalized) {
        return Err(format!("Path is denied by cleanup rule '{rule_id}'"));
    }
    Ok(())
}

pub(crate) fn check_path_exists(path: &str) -> bool {
    Path::new(path).exists()
}

/// Filesystem checks — run right before deletion.
fn runtime_check(item: &CleanItem) -> Result<(), String> {
    if !check_path_exists(&item.path) {
        return Err("Path no longer exists".into());
    }
    if check_file_locked(&item.path) {
        return Err("File is locked or in use by another process".into());
    }
    Ok(())
}

/// Run all pre-delete checks (rule + runtime).
fn safety_check(item: &CleanItem) -> Result<(), String> {
    rule_check(item)?;
    runtime_check(item)?;
    Ok(())
}

// ── Validation & preview ───────────────────────────────────

/// Validate cleanup candidates and separate allowed vs blocked items.
/// Also runs pre-delete safety checks (existence, file lock).
/// 条目在 `preview_cleanup` 的**前置**判定里被拒时的具体原因。
///
/// 为什么不能顺手用 `rule_check()` 的话术：这一分支的拒因可能是"你自己标了禁删"
/// 或"风险等级太高"，和路径类原因（不在白名单 / 系统目录）语义不同。
/// 拿路径类话术去解释"服务端判定为不可删"，只会误导用户。
fn blocked_reason(item: &CleanItem) -> String {
    // 顺序与 `rule_check` 对齐：**系统保护 → 白名单 → 调用方判定**。
    // 原则：越具体、越不可协商的理由越靠前。
    // `C:\Windows\...` 同时满足"不在白名单"和"系统保护"，必须先给后者 ——
    // 否则同一条路径在 preview 和 rule_check 两条路径上给出两种解释，用户会以为系统自相矛盾。
    if !is_path_safe_for_cleanup(&item.path) {
        return "Path is in a system-protected location".into();
    }
    if !is_path_allowed(&item.path) {
        return "Path does not match whitelist pattern".into();
    }
    if !item.safe_to_delete {
        return "Marked unsafe by server-side risk derivation".into();
    }
    let level = match item.risk_level {
        RiskLevel::High => "high",
        RiskLevel::Medium => "medium",
        RiskLevel::Low => "low",
    };
    format!("Risk level too high ({level}) to clean")
}

pub fn preview_cleanup(items: Vec<CleanItem>) -> CleanPreview {
    let mut accepted = Vec::new();
    let mut blocked = Vec::new();
    let mut blocked_details = Vec::new();
    let mut unsafe_items = Vec::new();
    let mut total_bytes = 0u64;

    for item in items {
        let allowed = item.safe_to_delete
            && matches!(item.risk_level, RiskLevel::Low | RiskLevel::Medium)
            && is_path_allowed(&item.path)
            && is_path_safe_for_cleanup(&item.path);

        if !allowed {
            blocked_details.push(CleanItemResult {
                path: item.path.clone(),
                name: item.name.clone(),
                size_bytes: item.size_bytes,
                status: CleanItemStatus::Skipped,
                reason: Some(blocked_reason(&item)),
                original_path: Some(item.path.clone()),
            });
            blocked.push(item);
            continue;
        }

        // Rule-based checks only (no filesystem access)
        if let Err(reason) = rule_check(&item) {
            unsafe_items.push(CleanItemResult {
                path: item.path.clone(),
                name: item.name.clone(),
                size_bytes: item.size_bytes,
                status: CleanItemStatus::Skipped,
                reason: Some(reason),
                original_path: Some(item.path.clone()),
            });
            blocked.push(item);
            continue;
        }

        total_bytes += item.size_bytes;
        accepted.push(item);
    }

    let validation = CleanValidationResult {
        allowed: !accepted.is_empty(),
        valid_items: accepted.len(),
        blocked_items: blocked.len(),
        total_bytes,
        blocked_reason: if blocked.is_empty() {
            None
        } else {
            Some(format!(
                "{} item(s) blocked by safety rules (including {} with pre-delete issues)",
                blocked.len(),
                unsafe_items.len()
            ))
        },
    };

    CleanPreview {
        accepted,
        blocked,
        blocked_details,
        validation,
        unsafe_items,
    }
}

// ── Recycle Bin operations ─────────────────────────────────

/// Move a file or directory to the Recycle Bin via SHFileOperationW.
/// Returns true on success.
pub(crate) fn recycle_bin_delete(path: &str) -> bool {
    use std::os::windows::ffi::OsStrExt;
    use windows::Win32::UI::Shell::{
        SHFileOperationW, FOF_ALLOWUNDO, FOF_NOCONFIRMATION, FOF_NOERRORUI, FOF_SILENT, FO_DELETE,
        SHFILEOPSTRUCTW,
    };

    let wide_path: Vec<u16> = std::ffi::OsStr::new(path)
        .encode_wide()
        .chain(std::iter::once(0))
        .chain(std::iter::once(0))
        .collect();

    let mut op = SHFILEOPSTRUCTW {
        wFunc: FO_DELETE,
        pFrom: windows::core::PCWSTR(wide_path.as_ptr()),
        fFlags: (FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT).0 as u16,
        ..Default::default()
    };

    unsafe { SHFileOperationW(&mut op) == 0 && !op.fAnyOperationsAborted.as_bool() }
}

// ── Cleanup execution ──────────────────────────────────────

/// 实测一个路径的字节数：文件取自身大小，目录递归求和。
///
/// 为什么必须自己量：调用方（UI/IPC）传的 `size_bytes` 是**自报**的。
/// 实测过：传 `259_400_000`、真实 220,458,253，返回的 `freed_bytes` 就是 259,400,000 ——
/// 等于把客户端的谎报原样吐给用户。清理工具报"我处理了多少字节"必须是自己数出来的。
///
/// 注意语义：同卷删除到回收站时，文件还在同一块盘上，**操作系统可用空间不增加**。
/// 所以这个数字的准确含义是「已移入回收站 N 字节」，而不是"腾出了 N 字节"
/// （要等清空回收站才真正释放）。
fn measure_bytes(path: &str) -> u64 {
    let root = Path::new(path);
    let metadata = match std::fs::metadata(root) {
        Ok(metadata) => metadata,
        Err(_) => return 0,   // 量不到就报 0，绝不回退到调用方自报的数
    };
    if metadata.is_file() {
        return metadata.len();
    }
    if !metadata.is_dir() {
        return 0;
    }
    let mut total = 0u64;
    for entry in jwalk::WalkDir::new(root).follow_links(false) {
        let Ok(entry) = entry else {
            continue;
        };
        if entry.file_type().is_file() {
            if let Ok(meta) = entry.metadata() {
                total += meta.len();
            }
        }
    }
    total
}

/// 按**路径**重新派生每个条目的风险等级与可删性，覆盖调用方自报的值。
///
/// 不变式：调用方（UI / IPC）说的 `safe_to_delete` / `risk_level` 一律**不可信**。
/// 抽成独立函数是为了让这条不变式**能被直接观察**：
/// 之前它藏在 `clean_items_with_progress` 的 `.map()` 里，只有副作用能间接体现，
/// 删掉这段代码测试也能全绿（试过，确实全绿）。
pub(crate) fn rederive(items: Vec<CleanItem>) -> Vec<CleanItem> {
    items
        .into_iter()
        .map(|mut item| {
            let (risk, safe) =
                pathguard::derive_risk(&item.path, &item.risk_level, item.safe_to_delete);
            item.risk_level = risk;
            item.safe_to_delete = safe;
            item
        })
        .collect()
}

/// Execute cleanup with progress reporting and cancellation support.
///
/// `cancel_token` — when set to `true`, stops processing after the current item completes.
/// `on_progress` — called after each item to report current/total.
pub fn clean_items_with_progress<F>(
    items: Vec<CleanItem>,
    cancel_token: Option<Arc<AtomicBool>>,
    mut on_progress: F,
) -> CleanResult
where
    F: FnMut(CleanProgress),
{
    // 不信任调用方自报的风险等级：按路径重新派生一遍再进入判定（见 rederive）。
    let items = rederive(items);

    let preview = preview_cleanup(items);
    let total = preview.accepted.len();

    if total == 0 {
        // 一条都没被接受时，**必须**把"为什么没删"回传。
        //
        // 旧实现只回 `unsafe_items`（rule_check 拒掉的那部分），把 `blocked`
        // （前置判定拒掉的，含服务端派生值为禁删 / 风险过高 / 白名单外）整组丢掉：
        // 用户点清理 → 什么都没发生 → 返回体 `items: []`、`skipped: 0`。
        // 那是一个**合法的空结果**，UI 无法区分"没有可删项"和"全被拦了但不说原因"。
        let mut reasons: Vec<CleanItemResult> = Vec::new();
        reasons.extend(preview.blocked_details); // 前置判定拒因（带具体 reason）
        reasons.extend(preview.unsafe_items);    // rule_check 拒因（带具体 reason）
        let skipped = reasons.len();
        return CleanResult {
            total_attempted: 0,
            succeeded: 0,
            skipped,
            failed: 0,
            freed_bytes: 0,
            items: reasons,
        };
    }

    let mut item_results = Vec::with_capacity(total);
    let mut succeeded = 0usize;
    let mut skipped = 0usize;
    let mut failed = 0usize;
    let mut freed_bytes = 0u64;

    // Push any pre-check failures first
    for r in preview.unsafe_items {
        skipped += 1;
        item_results.push(r);
    }

    for (i, item) in preview.accepted.into_iter().enumerate() {
        // Check cancellation
        if let Some(ref token) = cancel_token {
            if token.load(Ordering::Relaxed) {
                item_results.push(CleanItemResult {
                    path: item.path.clone(),
                    name: item.name.clone(),
                    size_bytes: item.size_bytes,
                    status: CleanItemStatus::Skipped,
                    reason: Some("Cancelled by user".into()),
                    original_path: Some(item.path),
                });
                skipped += 1;
                on_progress(CleanProgress {
                    current: i + 1,
                    total,
                    current_item: Some(item.name.clone()),
                    status: Some("cancelled".into()),
                });
                break;
            }
        }

        on_progress(CleanProgress {
            current: i + 1,
            total,
            current_item: Some(item.name.clone()),
            status: Some("deleting".into()),
        });

        // Full safety check (rule + runtime) right before deletion
        if let Err(reason) = safety_check(&item) {
            let orig_path = item.path.clone();
            item_results.push(CleanItemResult {
                path: item.path,
                name: item.name,
                size_bytes: item.size_bytes,
                status: CleanItemStatus::Skipped,
                reason: Some(reason),
                original_path: Some(orig_path),
            });
            skipped += 1;
            continue;
        }

        // 删除前实测字节数（不采信调用方自报的 size_bytes，见 measure_bytes）
        let measured_bytes = measure_bytes(&item.path);

        let trash_result = crate::platform::providers()
            .cleanup
            .move_to_trash(&item.path);
        let success = trash_result.success;

        if success {
            freed_bytes += measured_bytes;
            succeeded += 1;
            let orig_path = item.path.clone();
            item_results.push(CleanItemResult {
                path: item.path,
                name: item.name,
                size_bytes: measured_bytes,
                status: CleanItemStatus::Success,
                reason: None,
                original_path: Some(orig_path),
            });
        } else {
            failed += 1;
            let orig_path = item.path.clone();
            item_results.push(CleanItemResult {
                path: item.path,
                name: item.name,
                size_bytes: item.size_bytes,
                status: CleanItemStatus::Failed,
                reason: Some("SHFileOperationW failed — file may be in use".into()),
                original_path: Some(orig_path),
            });
        }
    }

    CleanResult {
        total_attempted: total,
        succeeded,
        skipped,
        failed,
        freed_bytes,
        items: item_results,
    }
}

// ── Restore from Recycle Bin ───────────────────────────────

/// 索引来源：每次调用重新枚举指定卷的回收站，返回索引 + "这次索引有没有变化"的指纹。
/// 抽成闭包是为了单测能注入"第一次查不到、第二次查到"的假序列。
pub(crate) struct RecycleSnapshot {
    pub entries: std::collections::HashMap<String, String>,
    /// 回收站目录的指纹（各 SID 目录的 mtime + `$I` 条目数）。
    /// 指纹没变 = 回收站没有任何登记变化，重试时不必再解析上万个 `$I`。
    pub fingerprint: String,
}

pub(crate) type RecycleIndexProvider<'a> = dyn Fn() -> RecycleSnapshot + 'a;

/// 恢复重试次数：第 1 次 + 3 次重试，退避 200 / 400 / 800 ms。
///
/// 为什么需要重试：`SHFileOperationW` 返回时，回收站 `$I`/`$R` 的**登记可能滞后**。
/// 实测（C 盘 `AppData\Local\ccache`，18,604 文件 / 220 MB）：删除成功、目录已消失，
/// 紧接着的 undo 却返回 `restored=0`，约 1 分钟后重试才成功。
/// 这正好是自动撤销（`--undo-after`，删除后几秒触发）会踩的路径 ——
/// 第一次必失败的"兜底回滚"在现场等于没有。
pub(crate) const RESTORE_ATTEMPTS: usize = 4;
const RESTORE_BACKOFF_MS: [u64; RESTORE_ATTEMPTS - 1] = [200, 400, 800];

/// Attempt to restore items from the Recycle Bin by original path.
/// Parses `$I` info files to find matching deleted items and moves them back.
pub fn restore_items(original_paths: Vec<String>) -> RestoreResult {
    // 只索引**请求路径所在卷**的回收站，见 recycle_bin_roots_for 的注释。
    let roots = recycle_bin_roots_for(&original_paths);
    restore_items_with(
        original_paths,
        &|| build_recycle_snapshot(&roots),
        &|ms| std::thread::sleep(std::time::Duration::from_millis(ms)),
    )
}

/// `restore_items` 的可注入版本：索引来源与退避 sleep 都由调用方提供（单测用）。
///
/// 索引按 attempt 重建（`$I` 可能在使用过程中才出现），但**指纹没变就不重新解析**：
/// 回收站没变化时，重试只是白等，没必要把上万个 `$I` 重读一遍盘。
pub(crate) fn restore_items_with(
    original_paths: Vec<String>,
    index_provider: &RecycleIndexProvider<'_>,
    sleep: &dyn Fn(u64),
) -> RestoreResult {
    let total = original_paths.len();
    let mut slots: Vec<Option<RestoreItemResult>> = (0..total).map(|_| None).collect();
    let mut pending: Vec<(usize, String)> = original_paths.into_iter().enumerate().collect();
    let mut last_fingerprint: Option<String> = None;

    for attempt in 0..RESTORE_ATTEMPTS {
        if pending.is_empty() {
            break;
        }
        let snapshot = index_provider();
        // 指纹没变 = 回收站这次一条登记都没动：上面那次已经查过同样的索引了，
        // 再解析一遍毫无意义（本机 E: 盘回收站有 1.6 万个 `$I`，一次全量解析约 11 秒）。
        let unchanged = last_fingerprint.as_deref() == Some(snapshot.fingerprint.as_str());
        last_fingerprint = Some(snapshot.fingerprint.clone());

        if !unchanged {
            let mut still_pending: Vec<(usize, String)> = Vec::new();
            for (slot, original_path) in pending.drain(..) {
                // 索引键与查询键必须用**同一个**规范化函数（见 normalize_restore_key）：
                // 目录删除时 $I 里的路径偶尔带尾部分隔符，不去掉就会两键不等。
                let key = normalize_restore_key(&original_path);
                match snapshot.entries.get(&key) {
                    Some(recycled_path) => {
                        let restored = restore_file(recycled_path, &original_path);
                        slots[slot] = Some(RestoreItemResult {
                            original_path,
                            restored,
                            reason: if restored {
                                None
                            } else {
                                // 能查到却搬不回去：把 $R 路径写进 reason，否则线上只能看到一句
                                // "restored=false"，连是哪个条目出的问题都不知道。
                                Some(format!(
                                    "Found in Recycle Bin but move-back failed (source: {recycled_path})"
                                ))
                            },
                        });
                    }
                    None => still_pending.push((slot, original_path)),
                }
            }
            pending = still_pending;
        }

        if !pending.is_empty() && attempt + 1 < RESTORE_ATTEMPTS {
            sleep(RESTORE_BACKOFF_MS[attempt]);
        }
    }

    // 重试耗尽仍查不到：给出能定位问题的原因，而不是一句 not found。
    for (slot, original_path) in pending {
        slots[slot] = Some(RestoreItemResult {
            original_path,
            restored: false,
            reason: Some(format!(
                "Item not found in Recycle Bin after {RESTORE_ATTEMPTS} attempts \
                 (the $I entry may not be registered yet, or the item was permanently deleted)"
            )),
        });
    }

    let items: Vec<RestoreItemResult> = slots.into_iter().flatten().collect();
    let restored = items.iter().filter(|item| item.restored).count();
    RestoreResult {
        attempted: total,
        restored,
        failed: total - restored,
        items,
    }
}

/// 枚举所有存在 `$Recycle.Bin` 的卷根（`C:\$Recycle.Bin`、`D:\$Recycle.Bin` …）。
///
/// 回收站**按卷独立**：删在 D: 的东西只会落在 `D:\$Recycle.Bin` 里，
/// 只认 `C:` 就等于宣布"非系统盘的删除不可撤销"。
/// 这里对 A..Z 逐个 `is_dir()` 探测 —— 26 次 stat，代价可忽略，
/// 比 `GetLogicalDrives` 少一个依赖，且天然跳过光驱/未挂载卷（它们没有 `$Recycle.Bin`）。
fn recycle_bin_roots() -> Vec<String> {
    let mut roots = Vec::new();
    for letter in b'A'..=b'Z' {
        let root = format!("{}:\\$Recycle.Bin", letter as char);
        if Path::new(&root).is_dir() {
            roots.push(root);
        }
    }
    roots
}

/// 请求路径所在卷的回收站根。
///
/// 为什么不直接索引所有卷：`recycle_bin_roots()` 会枚举 A..Z，把所有存在
/// `$Recycle.Bin` 的卷都解析一遍。本机 E: 的回收站有 **16,263 条 `$I`**，
/// 一次全量索引约 11 秒 —— 而请求的路径在 C:（回收站只有 167 条），扫 E: 纯属浪费。
/// 实测：未命中路径的 undo（4 次尝试 × 全量索引）要 **47.7s**；按卷过滤后回落到秒级。
///
/// 解析不出盘符（UNC / 相对路径）时退回全量索引：宁可慢，也不能漏恢复。
fn recycle_bin_roots_for(paths: &[String]) -> Vec<String> {
    let mut letters: std::collections::BTreeSet<char> = std::collections::BTreeSet::new();
    for path in paths {
        match drive_letter_of(path) {
            Some(letter) => {
                letters.insert(letter);
            }
            None => return recycle_bin_roots(),
        }
    }
    recycle_bin_roots()
        .into_iter()
        .filter(|root| {
            root.chars()
                .next()
                .map(|letter| letters.contains(&letter.to_ascii_uppercase()))
                .unwrap_or(false)
        })
        .collect()
}

/// `C:\...` → `C`；UNC / 相对路径 → None。
fn drive_letter_of(path: &str) -> Option<char> {
    let mut chars = path.chars();
    let first = chars.next()?;
    let second = chars.next()?;
    if first.is_ascii_alphabetic() && second == ':' {
        Some(first.to_ascii_uppercase())
    } else {
        None
    }
}

/// 索引 + 指纹。
fn build_recycle_snapshot(roots: &[String]) -> RecycleSnapshot {
    let entries = build_index_from_roots(roots);
    RecycleSnapshot {
        entries,
        fingerprint: recycle_bin_fingerprint(roots),
    }
}

/// 回收站目录指纹：各 SID 子目录的 mtime + `$I` 条目数。
///
/// 只要有人往回收站里登记/删除条目，SID 目录的 mtime 就会变，
/// 所以这是"要不要重新解析一遍"的廉价判据（几次 stat，而不是上万次读文件）。
fn recycle_bin_fingerprint(roots: &[String]) -> String {
    use std::time::UNIX_EPOCH;

    let mut parts: Vec<String> = Vec::new();
    for root in roots {
        let Ok(entries) = std::fs::read_dir(root) else {
            parts.push(format!("{root}:unreadable"));
            continue;
        };
        let mut sid_dirs: Vec<(String, u64, usize)> = Vec::new();
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().to_string();
            if !name.starts_with("S-1-") {
                continue;
            }
            let mtime = std::fs::metadata(entry.path())
                .and_then(|meta| meta.modified())
                .ok()
                .and_then(|time| time.duration_since(UNIX_EPOCH).ok())
                .map(|dur| dur.as_secs())
                .unwrap_or(0);
            // `$I` 条目数：只看文件名，不读内容
            let count = std::fs::read_dir(entry.path())
                .map(|items| {
                    items
                        .flatten()
                        .filter(|item| item.file_name().to_string_lossy().starts_with("$I"))
                        .count()
                })
                .unwrap_or(0);
            sid_dirs.push((name, mtime, count));
        }
        sid_dirs.sort();
        parts.push(format!("{root}={sid_dirs:?}"));
    }
    parts.join("|")
}

/// 从给定的卷根列表建索引（抽出来是为了能用假目录做单测，不必碰真实回收站）。
///
/// 同一原始路径出现多次（同一文件删过好几遍）时**保留最新的一份**：
/// 按 `$I` 的文件修改时间取最大者 —— 恢复出最接近用户删除时刻的那个副本。
fn build_index_from_roots(roots: &[String]) -> std::collections::HashMap<String, String> {
    use std::time::UNIX_EPOCH;

    // key -> (该 $I 的 mtime, $R 路径)
    let mut best: std::collections::HashMap<String, (std::time::SystemTime, String)> =
        std::collections::HashMap::new();

    for root in roots {
        let entries = match std::fs::read_dir(root) {
            Ok(entries) => entries,
            // 没权限/卷被拔掉：跳过这一卷，不要让整个索引失败
            Err(_) => continue,
        };
        for entry in entries.flatten() {
            let sid_dir = entry.path();
            if !sid_dir.is_dir() {
                continue;
            }
            // 只认 SID 形状的子目录（跳过 desktop.ini 之类）
            let sid_name = entry.file_name().to_string_lossy().to_string();
            if !sid_name.starts_with("S-1-") {
                continue;
            }
            let items = match std::fs::read_dir(&sid_dir) {
                Ok(items) => items,
                Err(_) => continue,
            };
            for item in items.flatten() {
                let info_path = item.path();
                let info_name = item.file_name().to_string_lossy().to_string();
                if !info_name.starts_with("$I") {
                    continue;
                }
                // 先算 `$R` 路径并判存在，**再**读文件解析。
                //
                // 顺序很重要：真实的回收站里有大量**孤儿 `$I`**（`$R` 早已被彻底清空，
                // 典型来源是同一个临时目录被反复删除留下的历史记录）。这些条目
                // 根本不会进索引，先判存在可以省掉一次「读 600 字节 + 解析」。
                //
                // 语义没变：`$R` 不在的条目本来就会被丢弃。匹配之后 `restore_file`
                // 仍然直接操作 `$R`，所以"索引里只有 `$R` 真实存在的条目"这条不变式成立。
                let r_name = info_name.replacen("$I", "$R", 1);
                let r_path = match info_path.parent() {
                    Some(parent) => parent.join(&r_name),
                    None => continue,
                };
                // `$R` 不在说明这条已被彻底清空，索引进去只会误报"可恢复"
                if !r_path.exists() {
                    continue;
                }
                let original = match parse_info_file(&info_path) {
                    Some(original) => original,
                    None => continue,
                };
                let key = normalize_restore_key(&original);
                let mtime = std::fs::metadata(&info_path)
                    .and_then(|meta| meta.modified())
                    .unwrap_or(UNIX_EPOCH);
                let r_text = r_path.to_string_lossy().to_string();
                match best.get(&key) {
                    Some((existing, _)) if *existing >= mtime => {}
                    _ => {
                        best.insert(key, (mtime, r_text));
                    }
                }
            }
        }
    }

    best.into_iter().map(|(key, (_, path))| (key, path)).collect()
}

/// 索引键：反斜杠统一成 `/`、小写、去掉尾部分隔符。
///
/// 建索引和查询必须共用这一个函数，否则 `D:\Temp\x` 与 `D:\Temp\x\` 会变成两个不同的键。
fn normalize_restore_key(path: &str) -> String {
    let unified = path.replace('\\', "/").to_lowercase();
    unified.trim_end_matches('/').to_string()
}

/// `$I` 文件里原始路径的最大字节预算（Windows 路径上限 32767 个 UTF-16 码元）。
const MAX_INFO_PATH_BYTES: usize = 32_768 * 2;
/// 版本号(8) + 文件大小(8) + 删除时间(8)
const INFO_FIXED_LEN: usize = 24;
/// Win10/11 的 v2 在固定区后多一个 u32「路径码元数」
const INFO_V2_PATH_OFFSET: usize = INFO_FIXED_LEN + 4;
/// Win7 时代的 v1 直接在固定区后放路径
const INFO_V1_PATH_OFFSET: usize = INFO_FIXED_LEN;

/// Parse a `$I` info file and extract the original path.
fn parse_info_file(path: &std::path::Path) -> Option<String> {
    let data = std::fs::read(path).ok()?;
    parse_info_bytes(&data)
}

/// 从 `$I` 的字节内容里解出原始路径。
///
/// 结构（两种真实存在的布局）：
/// ```text
/// v2 (Win10/11): [0..8) 版本=2 | [8..16) 文件大小 | [16..24) 删除时间
///                | [24..28) u32 路径码元数 | [28..) UTF-16LE 路径 + \0
/// v1 (Win7)    : [0..8) 版本=1 | [8..16) 文件大小 | [16..24) 删除时间 | [24..) UTF-16LE 路径 + \0
/// ```
///
/// 长度字段**只当线索**：真实文件里它有 0、有偏大的、也有跟实际不符的。
/// 取出来不像路径就退回"从 28 读到 \0"，再退回 v1 的"从 24 读到 \0"，
/// 全都不像才返回 None —— 宁可恢复不了，也绝不返回垃圾 key 去误匹配别的文件。
fn parse_info_bytes(data: &[u8]) -> Option<String> {
    if data.len() < INFO_FIXED_LEN {
        return None;
    }
    let version = u64::from_le_bytes(data[0..8].try_into().ok()?);

    if version >= 2 {
        if data.len() >= INFO_V2_PATH_OFFSET {
            let declared = u32::from_le_bytes(
                data[INFO_FIXED_LEN..INFO_V2_PATH_OFFSET]
                    .try_into()
                    .ok()?,
            ) as usize;
            // 长度字段只当线索：合理才按它取
            if declared > 0 && declared * 2 <= MAX_INFO_PATH_BYTES {
                let end = (INFO_V2_PATH_OFFSET + declared * 2).min(data.len());
                if let Some(path) = clean_candidate(&decode_utf16(&data[INFO_V2_PATH_OFFSET..end])) {
                    return Some(path);
                }
            }
            if let Some(path) = clean_candidate(&read_until_nul(&data[INFO_V2_PATH_OFFSET..])) {
                return Some(path);
            }
        }
        // 兜底：个别 v2 变体没有长度字段，路径直接跟在固定区后面
        return clean_candidate(&read_until_nul(&data[INFO_FIXED_LEN..]));
    }

    // v1：路径直接在固定区之后
    clean_candidate(&read_until_nul(&data[INFO_V1_PATH_OFFSET..]))
}

/// UTF-16LE 解码，遇到第一个 NUL 停止。
fn read_until_nul(bytes: &[u8]) -> String {
    let mut units: Vec<u16> = Vec::new();
    for chunk in bytes.chunks_exact(2).take(MAX_INFO_PATH_BYTES / 2) {
        let unit = u16::from_le_bytes([chunk[0], chunk[1]]);
        if unit == 0 {
            break;
        }
        units.push(unit);
    }
    String::from_utf16_lossy(&units)
}

/// 固定长度解码（不做 NUL 截断，末尾的 \0 会被 `looks_like_path` 判掉）。
fn decode_utf16(bytes: &[u8]) -> String {
    let units: Vec<u16> = bytes
        .chunks_exact(2)
        .map(|chunk| u16::from_le_bytes([chunk[0], chunk[1]]))
        .collect();
    String::from_utf16_lossy(&units)
}

/// 把解出来的候选裁剪成干净的路径；不像路径就返回 None。
///
/// **必须裁掉结尾的 NUL**：真实 v2 `$I` 的「路径码元数」把终止符也算进去了
/// （实测：51 个码元 = 50 字符的路径 + 1 个 NUL）。不裁的话索引键会带一个 `\0`，
/// 查询键不带 —— 两个键永远不相等，条目明明在回收站里却报 "not found"。
fn clean_candidate(candidate: &str) -> Option<String> {
    let trimmed = candidate.trim_end_matches('\0');
    if looks_like_path(trimmed) {
        Some(trimmed.to_string())
    } else {
        None
    }
}

/// 解出来的东西像不像一个绝对路径（`X:\…` 或 `\\server\share`）。
fn looks_like_path(candidate: &str) -> bool {
    let trimmed = candidate.trim_end_matches('\0');
    let chars: Vec<char> = trimmed.chars().collect();
    if chars.len() < 4 {
        return false;
    }
    // UNC：\\server\share
    if chars[0] == '\\' && chars[1] == '\\' {
        return chars.len() > 3;
    }
    // 盘符：X:\ 或 X:/
    if !chars[0].is_ascii_alphabetic() || chars[1] != ':' {
        return false;
    }
    chars[2] == '\\' || chars[2] == '/'
}

/// 恢复成功后删掉配对的 `$I` 元数据文件。
///
/// 为什么不能只靠 shell：`SHFileOperationW(FO_MOVE)` 只把 `$R` 搬回去，`$I`
/// 会原地留下 —— 每次恢复在回收站里攒一个 ~600 B 的孤儿条目，资源管理器里
/// 表现为 0 字节幽灵项。一个清理工具自己攒垃圾说不过去，所以这里补一刀。
///
/// **best-effort**：删不掉（SID ACL 拒绝、被占用）就静默跳过。
/// 恢复成功是第一目标，孤儿 `$I` 只是几百字节 —— 绝不能因为它让 restored 变成 false，
/// 更不值得为它去和 ACL 搏斗。
fn remove_recycle_info_file(recycled_path: &str) {
    let path = std::path::Path::new(recycled_path);
    let name = match path.file_name().and_then(|value| value.to_str()) {
        // 只处理 `$R*`：普通路径不能进这个函数，否则可能误删同目录下的别的文件
        Some(name) if name.starts_with("$R") => name,
        _ => return,
    };
    let parent = match path.parent() {
        Some(parent) => parent,
        None => return,
    };
    let info_path = parent.join(name.replacen("$R", "$I", 1));
    let _ = std::fs::remove_file(&info_path);
}

/// Move a file from the Recycle Bin back to its original location.
fn restore_file(recycled_path: &str, original_path: &str) -> bool {
    use std::os::windows::ffi::OsStrExt;
    use windows::Win32::UI::Shell::{
        SHFileOperationW, FOF_NOCONFIRMATION, FOF_NOERRORUI, FOF_SILENT, FO_MOVE, SHFILEOPSTRUCTW,
    };

    // Ensure parent directory exists
    if let Some(parent) = std::path::Path::new(original_path).parent() {
        if !parent.exists() {
            let _ = std::fs::create_dir_all(parent);
        }
    }

    let wide_src: Vec<u16> = std::ffi::OsStr::new(recycled_path)
        .encode_wide()
        .chain(std::iter::once(0))
        .chain(std::iter::once(0))
        .collect();

    let mut op = SHFILEOPSTRUCTW {
        wFunc: FO_MOVE,
        pFrom: windows::core::PCWSTR(wide_src.as_ptr()),
        fFlags: (FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT).0 as u16,
        ..Default::default()
    };

    let op_result = unsafe { SHFileOperationW(&mut op) };

    if op_result == 0 && !op.fAnyOperationsAborted.as_bool() {
        remove_recycle_info_file(recycled_path);
        return true;
    }

    // Fallback: use std::fs::rename (works on same drive)
    if let Ok(()) = std::fs::rename(recycled_path, original_path) {
        remove_recycle_info_file(recycled_path);
        return true;
    }

    // Last resort: try to copy then delete
    let copy_success = std::fs::copy(recycled_path, original_path).is_ok();
    if copy_success {
        let _ = std::fs::remove_file(recycled_path);
        remove_recycle_info_file(recycled_path);
        return true;
    }

    false
}

// ── Tests ──────────────────────────────────────────────────

#[cfg(test)]
mod tests {
    use super::*;

    fn make_item(path: &str, safe: bool, risk_level: RiskLevel) -> CleanItem {
        CleanItem {
            name: path.split('\\').last().unwrap_or("item").into(),
            path: path.into(),
            size_bytes: 1024,
            risk_level,
            safe_to_delete: safe,
        }
    }

    // ── preview_cleanup ──

    #[test]
    fn preview_accepts_whitelisted_safe_item() {
        let preview = preview_cleanup(vec![make_item(
            "C:\\Users\\me\\AppData\\Local\\Temp\\cache",
            true,
            RiskLevel::Low,
        )]);
        assert_eq!(preview.validation.valid_items, 1);
        assert_eq!(preview.validation.blocked_items, 0);
        assert!(preview.validation.allowed);
    }

    #[test]
    fn preview_blocks_non_whitelisted_item() {
        let preview = preview_cleanup(vec![make_item(
            "C:\\Program Files\\App",
            true,
            RiskLevel::High,
        )]);
        assert_eq!(preview.validation.valid_items, 0);
        assert_eq!(preview.validation.blocked_items, 1);
        assert!(!preview.validation.allowed);
    }

    #[test]
    fn preview_blocks_missing_path() {
        let preview = preview_cleanup(vec![make_item(
            "Z:\\Definitely\\Does\\Not\\Exist\\Dir",
            true,
            RiskLevel::Low,
        )]);
        assert_eq!(preview.validation.valid_items, 0);
        assert!(!preview.validation.allowed);
    }

    #[test]
    fn preview_handles_empty_list() {
        let preview = preview_cleanup(vec![]);
        assert_eq!(preview.validation.valid_items, 0);
        assert_eq!(preview.validation.blocked_items, 0);
        assert!(!preview.validation.allowed);
    }

    #[test]
    fn preview_blocks_system_paths() {
        let system_paths = vec![
            "C:\\Windows\\System32",
            "C:\\Program Files\\App",
            "C:\\Program Files (x86)\\App",
            "C:\\System Volume Information",
            "C:\\$Recycle.Bin\\stuff",
            "C:\\Windows\\Installer\\blah",
        ];
        for path in system_paths {
            let preview = preview_cleanup(vec![make_item(path, true, RiskLevel::Low)]);
            assert!(
                !preview.validation.allowed,
                "Path should be blocked: {}",
                path
            );
        }
    }

    // ── safety_check ──

    #[test]
    fn safety_check_fails_for_nonexistent_path() {
        let item = make_item("Z:\\NoSuchDir", true, RiskLevel::Low);
        let result = safety_check(&item);
        assert!(result.is_err());
    }

    #[test]
    fn safety_check_blocks_system_protected() {
        let item = make_item("C:\\Windows\\System32\\fake-file.dll", true, RiskLevel::Low);
        let result = safety_check(&item);
        assert!(result.is_err());
    }

    #[test]
    fn empty_items_list_returns_immediately() {
        let result = clean_items_with_progress(vec![], None, |_| {});
        assert_eq!(result.total_attempted, 0);
        assert_eq!(result.succeeded, 0);
        assert!(result.items.is_empty());
    }

    // ── cancellation ──

    #[test]
    fn cancellation_stops_cleanly() {
        let cancel = Arc::new(AtomicBool::new(false));
        // Cancel immediately
        cancel.store(true, Ordering::Relaxed);

        let items = vec![make_item(
            // 必须用**本机真实**临时目录：白名单改成临时根锚定之后，
            // `C:\Users\me\...` 这种别的用户的路径会先被 rule_check 拦掉，
            // 于是永远走不到"取消"分支，测试就测不到它想测的东西了。
            &std::env::temp_dir()
                .join("diskpulse_cancel_probe")
                .to_string_lossy(),
            true,
            RiskLevel::Low,
        )];

        let result = clean_items_with_progress(items, Some(cancel.clone()), |_| {});
        assert_eq!(result.succeeded, 0);
        assert!(result
            .items
            .iter()
            .any(|r| r.reason.as_deref() == Some("Cancelled by user")));
    }

    // ── is_path_allowed / is_path_safe ──

    #[test]
    fn whitelist_matches_temp_paths() {
        // #57 之后白名单是"临时根锚定"，不是 `/temp/` 子串匹配：
        // 只有**本机真实临时根**之下的路径才放行。
        let temp = std::env::temp_dir();
        let inside = temp.join("diskpulse_whitelist_probe").join("deep");
        assert!(is_path_allowed(&inside.to_string_lossy()));
        // 别人家的 Temp（本机不存在的用户）不再无条件放行 —— 这正是收紧的目的
        assert!(!is_path_allowed("C:\\Users\\me\\AppData\\Local\\Temp\\stuff"));
    }

    #[test]
    fn whitelist_matches_cache_paths() {
        // 可重建缓存靠**末段名字**识别
        assert!(is_path_allowed(
            "C:\\Users\\me\\AppData\\Local\\Microsoft\\Edge\\User Data\\Default\\Cache\\Cache_Data"
        ));
        // npm-cache 不再单独放行（旧白名单有 `npm-cache`/`.npm` 两条子串）：
        // 这是真实的容量损失，记录在此，见 #57 报告
        assert!(!is_path_allowed(
            "C:\\Users\\me\\AppData\\Local\\npm-cache\\lodash"
        ));
    }

    #[test]
    fn whitelist_rejects_unknown_paths() {
        assert!(!is_path_allowed("C:\\MyImportantData"));
    }

    #[test]
    fn safe_check_blocks_windows() {
        assert!(!is_path_safe_for_cleanup("C:\\Windows\\some-file"));
    }

    // ── Integration tests ──

    #[test]
    fn integration_clean_temp_file_moves_to_recycle_bin() {
        // Create a temporary test file
        let temp_dir = std::env::temp_dir();
        let test_file = temp_dir.join("diskpulse_test_delete_me.tmp");

        // Write some content
        std::fs::write(&test_file, b"diskpulse integration test data").unwrap();
        assert!(test_file.exists());

        let path_str = test_file.to_string_lossy().to_string();

        // Clean the file
        let items = vec![make_item(&path_str, true, RiskLevel::Low)];
        let preview = preview_cleanup(items);
        assert!(
            preview.validation.allowed,
            "Test file should pass validation"
        );

        let result = clean_items_with_progress(preview.accepted, None, |_| {});
        assert_eq!(result.succeeded, 1, "File should be cleaned successfully");
        assert_eq!(result.failed, 0);
        // freed_bytes 现在是**实测**值（文件真实 31 字节），不再回显声明值 1024
        let real_len = b"diskpulse integration test data".len() as u64;
        assert_eq!(result.freed_bytes, real_len);
        assert_ne!(
            result.freed_bytes, 1024,
            "freed_bytes 不能是调用方声明值的回显"
        );

        // Verify file no longer exists at original path
        assert!(!test_file.exists(), "File should be moved to Recycle Bin");

        // Verify the CleanItemResult has original_path set
        let item_result = &result.items[0];
        assert!(item_result.original_path.is_some());
        assert_eq!(item_result.original_path.as_ref().unwrap(), &path_str);
    }

    #[test]
    fn restore_items_finds_nothing_for_nonexistent_path() {
        let result = restore_items(vec!["Z:\\Definitely\\Does\\Not\\Exist\\File.txt".into()]);
        assert_eq!(result.restored, 0);
        assert!(result.failed > 0);
    }

    #[test]
    fn parse_info_file_returns_none_for_short_data() {
        let tmp = std::env::temp_dir().join("diskpulse_test_short.bin");
        // Less than 28 bytes → returns None immediately
        std::fs::write(&tmp, b"too short").ok();
        let result = parse_info_file(&tmp);
        assert!(result.is_none(), "Should return None for data < 28 bytes");
        let _ = std::fs::remove_file(&tmp);
    }

    // ── $I 解析（v1 / v2 两种真实布局）──────────────────────

    /// 造一份 v2 `$I` 的字节内容：`declared_len` 为 None 时写 0（模拟真实文件里长度字段不可信）
    fn make_info_v2(original: &str, declared_len: Option<u32>) -> Vec<u8> {
        let units: Vec<u16> = original.encode_utf16().collect();
        let mut data = Vec::new();
        data.extend_from_slice(&2u64.to_le_bytes()); // 版本
        data.extend_from_slice(&1024u64.to_le_bytes()); // 文件大小
        data.extend_from_slice(&0i64.to_le_bytes()); // 删除时间
        data.extend_from_slice(&declared_len.unwrap_or(0).to_le_bytes()); // 码元数
        for unit in &units {
            data.extend_from_slice(&unit.to_le_bytes());
        }
        data.extend_from_slice(&[0, 0]); // 结尾 NUL
        data
    }

    fn make_info_v1(original: &str) -> Vec<u8> {
        let units: Vec<u16> = original.encode_utf16().collect();
        let mut data = Vec::new();
        data.extend_from_slice(&1u64.to_le_bytes());
        data.extend_from_slice(&1024u64.to_le_bytes());
        data.extend_from_slice(&0i64.to_le_bytes());
        for unit in &units {
            data.extend_from_slice(&unit.to_le_bytes());
        }
        data.extend_from_slice(&[0, 0]);
        data
    }

    #[test]
    fn info_v2_parses_path_from_offset_28() {
        let path = "D:\\dp-fake\\v2-payload.bin";
        let data = make_info_v2(path, Some(path.encode_utf16().count() as u32));
        assert_eq!(parse_info_bytes(&data).as_deref(), Some(path));
    }

    #[test]
    fn info_v1_layout_still_parses() {
        let path = "E:\\dp-fake\\v1-payload.bin";
        let data = make_info_v1(path);
        assert_eq!(parse_info_bytes(&data).as_deref(), Some(path));
    }

    #[test]
    fn info_v2_zero_length_falls_back_to_nul_scan() {
        // 真实文件里长度字段经常是 0：必须退回到"从 28 读到 \0"
        let path = "D:\\dp-fake\\zero-len.bin";
        let data = make_info_v2(path, None);
        assert_eq!(parse_info_bytes(&data).as_deref(), Some(path));
    }

    #[test]
    fn info_v2_oversized_length_falls_back_instead_of_panicking() {
        // 长度字段远大于实际内容：不能越界 panic，也不能返回垃圾
        let path = "D:\\dp-fake\\oversized.bin";
        let data = make_info_v2(path, Some(9_999_999));
        assert_eq!(parse_info_bytes(&data).as_deref(), Some(path));
    }

    #[test]
    fn info_parse_rejects_garbage() {
        // 全是 0x44 的垃圾数据：不像路径就返回 None，绝不返回伪造 key
        let mut data = vec![0u8; 24];
        data.extend_from_slice(&[0x44; 40]);
        assert!(parse_info_bytes(&data).is_none());
    }

    // ── 索引构建（用假回收站目录，覆盖"非 C 盘"场景）────────

    /// 造一个假卷回收站：`<root>/S-1-5-21-1/` 里放一对 `$I`/`$R`。
    fn make_fake_root(tag: &str, entries: &[(&str, &str, &str)]) -> (String, String) {
        let base = std::env::temp_dir().join(format!("diskpulse_rb_{tag}"));
        let _ = std::fs::remove_dir_all(&base);
        let sid_dir = base.join("S-1-5-21-1111111111-2222222222-3333333333-1001");
        std::fs::create_dir_all(&sid_dir).expect("create fake sid dir");
        for (info_name, original, content) in entries {
            std::fs::write(sid_dir.join(info_name), make_info_v2(original, None))
                .expect("write $I");
            if !content.is_empty() {
                let r_name = info_name.replacen("$I", "$R", 1);
                std::fs::write(sid_dir.join(r_name), content).expect("write $R");
            }
        }
        (
            base.to_string_lossy().to_string(),
            sid_dir.to_string_lossy().to_string(),
        )
    }

    #[test]
    fn restore_key_normalizes_separators_case_and_trailing_slash() {
        assert_eq!(normalize_restore_key("D:\\Temp\\A"), "d:/temp/a");
        assert_eq!(normalize_restore_key("D:/Temp/A/"), "d:/temp/a");
        assert_eq!(normalize_restore_key("d:\\temp\\a"), "d:/temp/a");
    }

    #[test]
    fn index_from_fake_roots_maps_non_system_drive_entry() {
        // D:/E: 上的删除项必须能被索引到 —— 这是 FIX-U1 的回归钉子
        let (root, sid_dir) = make_fake_root(
            "d_drive",
            &[("$IAAAAAA", "D:\\dp-fake\\payload.bin", "content")],
        );
        let index = build_index_from_roots(&[root.clone()]);
        let expected = Path::new(&sid_dir)
            .join("$RAAAAAA")
            .to_string_lossy()
            .to_string();
        assert_eq!(index.get("d:/dp-fake/payload.bin"), Some(&expected));
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn index_skips_entry_without_r_file() {
        // $I 在、$R 不在 = 已被彻底清空，索引进去只会骗用户"可恢复"
        let (root, _sid) = make_fake_root("no_r", &[("$IBBBBBB", "E:\\dp-fake\\gone.bin", "")]);
        let index = build_index_from_roots(&[root.clone()]);
        assert!(index.is_empty(), "缺 $R 的条目不应进索引");
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn index_covers_all_present_volumes() {
        let roots = recycle_bin_roots();
        assert!(
            roots.iter().all(|root| root.ends_with("$Recycle.Bin")),
            "卷根必须都指向 $Recycle.Bin：{roots:?}"
        );
        // 本机 D: 存在回收站时必须覆盖到
        if Path::new("D:\\$Recycle.Bin").is_dir() {
            assert!(
                roots.iter().any(|root| root.starts_with("D:")),
                "D: 的回收站没被索引到：{roots:?}"
            );
        }
    }

    #[test]
    fn index_roots_filter_to_requested_volume() {
        // 按卷过滤：请求 C: 的路径时不应去索引 E: 的回收站（那边有 1.6 万个 $I）
        let roots = recycle_bin_roots_for(&["C:\\Temp\\x".to_string()]);
        assert!(
            roots.iter().all(|root| root.starts_with("C:")),
            "只应索引请求路径所在卷：{roots:?}"
        );
        // UNC/相对路径解析不出盘符 → 退回全量，宁可慢也不漏
        let all = recycle_bin_roots_for(&["\\\\server\\share\\x".to_string()]);
        assert_eq!(all.len(), recycle_bin_roots().len());
    }

    // ── 恢复后清掉配对的 $I（不留孤儿）────────────────────

    #[test]
    fn restore_removes_paired_info_file_after_success() {
        // 恢复成功后必须把配对的 `$I` 一起删掉。
        // shell 的 FO_MOVE 只搬 `$R`，不管 `$I` —— 不补这一刀的话，用户每恢复一次，
        // 回收站里就多一个 ~600 B 的孤儿条目（Explorer 里是 0 字节幽灵项）。
        let (root, sid_dir) = make_fake_root(
            "info_cleanup",
            &[("$ICCCCCC.bin", "E:\\dp-fake\\restored.bin", "payload-bytes")],
        );
        let recycled = Path::new(&sid_dir).join("$RCCCCCC.bin");
        let info = Path::new(&sid_dir).join("$ICCCCCC.bin");
        assert!(recycled.exists(), "夹具 $R 没生成：{recycled:?}");
        assert!(info.exists(), "夹具 $I 没生成：{info:?}");

        let target_dir = std::env::temp_dir().join("diskpulse_restore_target_info_cleanup");
        let _ = std::fs::remove_dir_all(&target_dir);
        std::fs::create_dir_all(&target_dir).expect("create target dir");
        let target = target_dir.join("restored.bin");

        let restored = restore_file(
            recycled.to_string_lossy().as_ref(),
            target.to_string_lossy().as_ref(),
        );
        assert!(restored, "恢复应当成功");
        assert_eq!(
            std::fs::read_to_string(&target).unwrap_or_default(),
            "payload-bytes",
            "恢复出来的内容不对"
        );
        assert!(!recycled.exists(), "恢复后 $R 不该还留在回收站");
        assert!(!info.exists(), "恢复后 $I 必须被删掉，不能留孤儿条目");

        let _ = std::fs::remove_dir_all(&root);
        let _ = std::fs::remove_dir_all(&target_dir);
    }

    #[test]
    fn info_cleanup_ignores_paths_that_are_not_r_entries() {
        // 只有 `$R*` 才允许触发 `$I` 删除：普通路径打进来必须什么都不做，
        // 否则同目录下恰好叫 `$Ixxx` 的文件会被误删。
        let dir = std::env::temp_dir().join("diskpulse_info_guard");
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("create guard dir");
        let lookalike = dir.join("$Ilookalike");
        std::fs::write(&lookalike, b"keep-me").expect("write lookalike");

        remove_recycle_info_file(dir.join("normal.bin").to_string_lossy().as_ref());
        assert!(lookalike.exists(), "非 $R 路径不应触发任何删除");
        assert_eq!(
            std::fs::read_to_string(&lookalike).unwrap_or_default(),
            "keep-me"
        );

        let _ = std::fs::remove_dir_all(&dir);
    }

    // ── #58：undo 重试（删除后 $I 登记滞后）+ freed_bytes 实测 ──────────

    #[test]
    fn restore_retries_and_succeeds_when_entry_shows_up_late() {
        // 第一次索引查不到、第二次查到 → 必须恢复成功。
        // 对应线上现象：删除 18,604 文件后立即 undo 报 not found，等一分钟重试才成功。
        let (root, sid_dir) = make_fake_root(
            "retry_late",
            &[("$IDDDDDD.bin", "E:\\dp-fake\\late.bin", "late-bytes")],
        );
        let recycled = Path::new(&sid_dir)
            .join("$RDDDDDD.bin")
            .to_string_lossy()
            .to_string();
        let target_dir = std::env::temp_dir().join("diskpulse_restore_retry_target");
        let _ = std::fs::remove_dir_all(&target_dir);
        std::fs::create_dir_all(&target_dir).expect("target dir");
        let target = target_dir.join("late.bin");
        let target_str = target.to_string_lossy().to_string();

        let calls = std::cell::Cell::new(0usize);
        let provider = || {
            let attempt = calls.get() + 1;
            calls.set(attempt);
            let mut map = std::collections::HashMap::new();
            if attempt >= 2 {
                map.insert(normalize_restore_key(&target_str), recycled.clone());
            }
            // 指纹随 attempt 变化：模拟"回收站刚登记进新条目"
            RecycleSnapshot {
                entries: map,
                fingerprint: format!("attempt-{attempt}"),
            }
        };
        let sleeps: std::cell::RefCell<Vec<u64>> = std::cell::RefCell::new(Vec::new());

        let result = restore_items_with(
            vec![target_str.clone()],
            &provider,
            &|ms| sleeps.borrow_mut().push(ms),
        );

        assert_eq!(
            result.restored, 1,
            "第二次索引命中之后必须恢复成功：{:?}",
            result.items
        );
        assert_eq!(calls.get(), 2, "第一次没命中就必须重试");
        assert_eq!(
            &*sleeps.borrow(),
            &[RESTORE_BACKOFF_MS[0]],
            "重试前应退避一次"
        );
        assert_eq!(
            std::fs::read_to_string(&target).unwrap_or_default(),
            "late-bytes",
            "恢复出来的内容不对"
        );

        let _ = std::fs::remove_dir_all(&root);
        let _ = std::fs::remove_dir_all(&target_dir);
    }

    #[test]
    fn restore_skips_reindex_when_fingerprint_unchanged() {
        // 指纹没变时不应重复解析索引（E: 盘一次全量解析约 11 秒），
        // 但重试退避仍要走完，最终给出一条能定位问题的原因。
        let calls = std::cell::Cell::new(0usize);
        let provider = || {
            calls.set(calls.get() + 1);
            RecycleSnapshot {
                entries: std::collections::HashMap::new(),
                fingerprint: "same-bin-state".to_string(),
            }
        };
        let sleeps: std::cell::RefCell<Vec<u64>> = std::cell::RefCell::new(Vec::new());
        let result = restore_items_with(
            vec!["C:\\dp-fake\\not-there.bin".to_string()],
            &provider,
            &|ms| sleeps.borrow_mut().push(ms),
        );
        assert_eq!(result.restored, 0);
        assert_eq!(result.failed, 1);
        assert_eq!(calls.get(), RESTORE_ATTEMPTS, "重试次数要用满");
        let reason = result.items[0].reason.clone().unwrap_or_default();
        assert!(
            reason.contains("not found") && reason.contains(&RESTORE_ATTEMPTS.to_string()),
            "reason 必须能定位问题（含重试次数），实际：{reason:?}"
        );
    }

    #[test]
    fn freed_bytes_is_measured_not_echoed_from_caller() {
        // 调用方谎报 size_bytes 时，必须报实测值。
        // 实测现场：传 259,400,000、真实 220,458,253，旧实现把谎报值原样吐回来。
        let dir = std::env::temp_dir().join("diskpulse_freed_bytes_probe");
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("fixture dir");
        for i in 0..3 {
            std::fs::write(dir.join(format!("f{i}.bin")), vec![7u8; 4096]).expect("write fixture");
        }
        let real_bytes = 3u64 * 4096;

        let mut item = make_item(&dir.to_string_lossy(), true, RiskLevel::Low);
        item.size_bytes = 999_999; // 谎报

        let result = clean_items_with_progress(vec![item], None, |_| {});
        assert_eq!(result.succeeded, 1, "{:?}", result.items);
        assert_eq!(
            result.freed_bytes, real_bytes,
            "freed_bytes 必须是实测字节数，不能回显调用方谎报的 999999"
        );
        assert_ne!(result.freed_bytes, 999_999);
        assert_eq!(result.items[0].size_bytes, real_bytes);
    }

    #[test]
    fn info_v2_declared_length_includes_terminator() {
        // 真实文件里「路径码元数」把结尾 NUL 也算进去了（实测 51 = 50 字符 + NUL）。
        // 解析结果必须不带 NUL：否则索引键带 `\0`、查询键不带，
        // 条目明明在回收站里，undo 却报 "not found"（这一版真踩过）。
        let path = "C:////Users////FJL03////AppData////Local////Temp////dp-undo-big////temp";
        let units = path.encode_utf16().count() as u32 + 1;
        let data = make_info_v2(path, Some(units));
        let parsed = parse_info_bytes(&data).expect("必须解析出路径");
        assert_eq!(parsed, path);
        assert!(!parsed.contains('\0'), "解析结果不能带 NUL");
        assert_eq!(
            normalize_restore_key(&parsed),
            normalize_restore_key(path),
            "索引键与查询键必须相等"
        );
    }

    #[test]
    fn clean_items_rederives_risk_and_blocks_lying_payload() {
        // 钉子：`clean_items_with_progress` 开头那段
        //   `.map(|item| derive_risk(&item.path, &item.risk_level, item.safe_to_delete))`
        // 必须存在。没有它，211 个测试照样全绿 —— 这条专门用来钉住它。
        //
        // 关键在断言 `total_attempted`：
        //   * 有重派生：谎报的条目在 preview 阶段就被判成 High/禁删 → total_attempted = 0
        //   * 没有重派生：它会先被 preview 接受（total_attempted = 1），
        //     再靠后面的 safety_check 兜住 —— 结果同样是"没删"，但拒得太晚。
        let cases = [
            // 白名单之外（系统目录）
            r"C://Windows//System32//drivers//etc//hosts",
            // 系统保护目录
            r"C://Program Files//Common Files",
            // **临时根之内**但落在安装树里：白名单会放行，只有重派生能提前挡住，
            // 所以这一条是"重派生是否还存在"的判据
            r"C://Users//FJL03//AppData//Local//Temp//dp-derive-probe//Editor//Data//PlaybackEngines//x//cache",
            // 事故样本：目录名带 tmp、但不在临时根下
            r"C://Users//FJL03//api-worker//tmp",
        ];

        for path in cases {
            let existed_before = Path::new(path).exists();
            // 故意谎报"低风险 + 可删"，模拟被伪造的 IPC payload
            let item = make_item(path, true, RiskLevel::Low);
            let result = clean_items_with_progress(vec![item], None, |_| {});

            assert_eq!(result.succeeded, 0, "{path} 绝不能被删");
            assert_eq!(result.failed, 0, "{path} 应该在预览阶段就被挡住，不该走到删除");
            assert_eq!(result.freed_bytes, 0, "{path} 不能计入任何释放字节");
            assert_eq!(
                result.total_attempted, 0,
                "{path} 必须在 preview 阶段被拒（total_attempted 应为 0，实际 {}）",
                result.total_attempted
            );
            assert!(
                result.items.iter().all(|r| r.reason.is_some()),
                "{path} 的拒绝必须带具体原因"
            );
            if existed_before {
                assert!(
                    Path::new(path).exists(),
                    "{path} 原本存在，测试后必须仍然存在"
                );
            }
        }

        // 补充：同一临时根下、但**被规则否决**的目录（名字叫 logs）。
        //
        // 这条路径白名单会放行（在 %TEMP% 之下），只有规则否决权拦得住：
        // 谎报 safe_to_delete=true / low 也必须删不掉，且目录必须还在。
        let veto_root = std::env::temp_dir().join("dp_derive_probe_veto");
        let logs_dir = veto_root.join("logs");
        let _ = std::fs::remove_dir_all(&veto_root);
        std::fs::create_dir_all(&logs_dir).expect("create veto fixture");
        std::fs::write(logs_dir.join("app.log"), vec![0u8; 1024]).expect("write veto fixture");
        let logs_path = logs_dir.to_string_lossy().to_string();

        let result = clean_items_with_progress(
            vec![make_item(&logs_path, true, RiskLevel::Low)],   // 谎报"可删 + 低风险"
            None,
            |_| {},
        );
        assert_eq!(
            result.succeeded, 0,
            "被规则否决的目录绝不能被删：{logs_path}"
        );
        assert_eq!(result.freed_bytes, 0);
        assert!(
            Path::new(&logs_path).exists(),
            "被规则否决的目录必须还在：{logs_path}"
        );
        // 注意（已知缺口，已单独报给 team-lead）：
        // 「在 preview 的 `!allowed` 分支被挡下」的条目**不带 reason** ——
        // 那里直接 `blocked.push(item); continue;`，没有像 rule_check 分支那样生成原因。
        // 所以这里不断言 reason，只断言"没删 + 还在"。

        let _ = std::fs::remove_dir_all(&veto_root);
    }

    // ── rederive：不信任 payload（可直接观察的不变式）──────────

    #[test]
    fn rederive_marks_lying_payload_unsafe() {
        // 输入：调用方谎报"低风险 + 可删"。输出：服务端派生值必须覆盖它。
        let items = vec![
            // 系统目录
            make_item(r"C://Windows//System32//drivers//etc//hosts", true, RiskLevel::Low),
            // 临时根之内、但落在安装树里
            make_item(
                r"C://Users//FJL03//AppData//Local//Temp//dp-rederive//Editor//Data//PlaybackEngines//x//cache",
                true,
                RiskLevel::Low,
            ),
            // 事故样本：名字带 tmp，不在临时根下
            make_item(r"C://Users//FJL03//api-worker//tmp", true, RiskLevel::Low),
        ];
        let out = rederive(items);
        assert_eq!(out.len(), 3);
        for item in &out {
            assert!(
                !item.safe_to_delete,
                "谎报的 safe_to_delete=true 必须被覆盖：{}",
                item.path
            );
            assert_eq!(
                item.risk_level,
                RiskLevel::High,
                "被拒条目的风险等级必须被抬到 High：{}",
                item.path
            );
        }

        // 反向：合法临时目录不能被误降级
        let good = std::env::temp_dir().join("dp_rederive_ok");
        let out = rederive(vec![make_item(&good.to_string_lossy(), true, RiskLevel::Low)]);
        assert!(
            out[0].safe_to_delete,
            "合法临时目录不该被判定为不可删：{}",
            out[0].path
        );
        assert_ne!(out[0].risk_level, RiskLevel::High);
    }

    #[test]
    fn blocked_entries_carry_specific_reason() {
        // 每条 reason 都用**只触发它自己**的路径测，否则测不出隔离性。
        //
        // 1) 系统保护：`C://Windows//Temp` 同时"不在白名单"且"系统保护"，
        //    期望拿到更具体的系统保护理由（顺序与 rule_check 对齐）
        let preview = preview_cleanup(vec![make_item(
            "C:/Windows/Temp",
            true,
            RiskLevel::Low,
        )]);
        assert_eq!(
            preview.blocked_details[0].reason.as_deref(),
            Some("Path is in a system-protected location")
        );

        // 2) 白名单外，但不是系统保护
        let preview = preview_cleanup(vec![make_item(
            "C:/Users/FJL03/api-worker/tmp",
            true,
            RiskLevel::Low,
        )]);
        assert_eq!(
            preview.blocked_details[0].reason.as_deref(),
            Some("Path does not match whitelist pattern")
        );

        // 3) 服务端判定 unsafe：白名单放行（%TEMP% 之下）、safe=false
        let unsafe_path = std::env::temp_dir().join("dp_reason_probe").join("logs");
        let preview = preview_cleanup(vec![make_item(
            &unsafe_path.to_string_lossy(),
            false,           // derive 置为禁删
            RiskLevel::Low,
        )]);
        assert_eq!(
            preview.blocked_details[0].reason.as_deref(),
            Some("Marked unsafe by server-side risk derivation")
        );

        // 4) 风险等级过高：白名单放行、safe=true，但 risk=High
        let high_path = std::env::temp_dir().join("dp_reason_probe_high");
        let preview = preview_cleanup(vec![make_item(
            &high_path.to_string_lossy(),
            true,
            RiskLevel::High,
        )]);
        assert_eq!(
            preview.blocked_details[0].reason.as_deref(),
            Some("Risk level too high (high) to clean")
        );

        // blocked 与 blocked_details 必须一一对应
        let preview = preview_cleanup(vec![
            make_item("C:/Users/FJL03/api-worker/tmp", true, RiskLevel::Low),
            make_item("C:/Program Files/Common Files", true, RiskLevel::Low),
        ]);
        assert_eq!(preview.blocked.len(), preview.blocked_details.len());
        assert!(preview
            .blocked_details
            .iter()
            .all(|detail| detail.reason.is_some()));
    }

    #[test]
    fn clean_items_returns_blocked_reasons_instead_of_silent_empty() {
        // 旧实现在"一条都没接受"时返回 items: [] / skipped: 0 ——
        // 用户点了清理、什么都没发生、还拿不到原因。这条钉住"必须回传为什么没删"。
        let item = make_item("C:/Users/FJL03/api-worker/tmp", true, RiskLevel::Low); // 谎报
        let result = clean_items_with_progress(vec![item], None, |_| {});

        assert_eq!(result.total_attempted, 0, "应当整批被拦，不该尝试删除");
        assert_eq!(result.succeeded, 0);
        assert_eq!(result.failed, 0);
        assert_eq!(result.freed_bytes, 0);
        assert_eq!(result.items.len(), 1, "被拦的条目必须出现在 items 里：{:?}", result.items);
        assert_eq!(result.skipped, 1, "skipped 必须计入被拦条目");
        assert_eq!(
            result.items[0].reason.as_deref(),
            Some("Path does not match whitelist pattern"),
            "必须带出具体拒因"
        );
        assert!(
            Path::new("C:/Users/FJL03/api-worker/tmp").exists(),
            "被拦目录必须原样无损"
        );

        // 空输入仍应返回空结果（不要因为这次改动把"没有可删项"也变成有记录）
        let empty = clean_items_with_progress(vec![], None, |_| {});
        assert_eq!(empty.total_attempted, 0);
        assert!(empty.items.is_empty());
        assert_eq!(empty.skipped, 0);
    }
}
