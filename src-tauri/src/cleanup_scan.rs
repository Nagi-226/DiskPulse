//! 清理候选扫描：按风险规则在整盘上找出「可清理目录」，并累计其真实占用量。
//!
//! 为什么需要它：清理页原先的「预览」用的是写死的安全夹具（C:\Windows +
//! 一个不存在的路径，size 都是 1），只能验证"受保护路径被拦截"，不是清理功能。
//!
//! 算法要点：
//!   1. 规则集 = 内置 19 条 + 用户自定义；跳过「死规则」（patterns 空且既无
//!      name_match 也无 file_category）—— 否则它会匹配一切。
//!   2. 单趟深度优先遍历，维护一个「命中的祖先目录」栈：
//!      文件的字节数归属到**最深的那条命中祖先**，因此不需要对每个命中目录
//!      再单独 walk 一遍（那是 O(n²)）。
//!   3. 受保护路径不进去，但压一个"吸收帧"，避免它的字节数漏到外层祖先上。
//!   4. 产出按大小降序、截断 200 条。
//!
//! 进度事件做了**节流**：aging 那轮实测每秒上万条事件会把轮询打爆（seq 断档），
//! 这里按「每 2000 个文件或每 300ms」发一条。

use crate::cleaner::{is_path_safe_for_cleanup, CleanItem};
use crate::db;
use crate::risk::{built_in_rules, RiskLevel, RiskRule};
use crate::scanner::{self, DirInfo};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::atomic::AtomicBool;
use std::time::{Duration, Instant};

/// 单次扫描最多返回多少条候选（按大小降序取前 N）。
pub const MAX_CANDIDATES: usize = 200;

/// 进度事件负载。字段名刻意用 dirs_processed / files_processed / candidates_found，
/// 不要写 processed/total —— 那两个字段在事件里从来不存在（前面踩过）。
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CleanupScanProgress {
    pub drive_letter: String,
    pub dirs_processed: usize,
    pub files_processed: usize,
    pub candidates_found: usize,
    pub current_path: Option<String>,
}

/// 扫描结果。刻意返回对象而不是裸数组：调用方需要知道"截断前一共多少"，
/// 否则界面上 200 条会被误解成"全盘只有 200 项"。
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CleanupCandidates {
    /// 前 MAX_CANDIDATES 条，按大小降序
    pub items: Vec<CleanItem>,
    /// 截断**之前**的条数
    pub total_candidates: usize,
    /// 截断**之前**的总字节（含被测为禁删的项 —— 用户想知道真实占用）
    pub total_bytes: u64,
    /// 截断**之前**、`safe_to_delete == true` 的累计字节（真正可执行的量）。
    /// 必须和 total_bytes 在同一层统计，否则口径不一致：
    /// top-200 里 Accepted 的合计只是下界。
    pub cleanable_bytes: u64,
    pub truncated: bool,
}

struct PendingItem {
    name: String,
    path: String,
    bytes: u64,
    risk_level: RiskLevel,
    safe_to_delete: bool,
}

/// 遍历栈里的一帧：一个命中的目录，或一个"受保护吸收帧"。
struct Frame {
    path: PathBuf,
    /// None = 受保护目录，只吸收字节，不产出候选
    item: Option<PendingItem>,
}

/// 规则是否"永远不会命中"——patterns 空且没有 name_match / file_category。
///
/// 防御性检查：内置 19 条规则目前**全部**都有 patterns，这里没有命中项
/// （旧注释说"现有 3 条就是这种"是 F5 补 patterns 之前的事实，已过期）。
/// 之所以留着：空规则在 `matches()` 里是"零条件恒真"，一旦有人加一条空规则，
/// 整盘扫描会把**每个目录**都判成命中 —— 那是误删方向上最坏的一类失效。
/// 自定义规则是外部输入，这条防线不能因为"现在用不上"就拆掉。
fn is_dead_rule(rule: &RiskRule) -> bool {
    rule.patterns.is_empty() && rule.name_match.is_none() && rule.file_category.is_none()
}

fn active_rules() -> Vec<RiskRule> {
    let mut rules = built_in_rules();
    if let Ok(custom) = db::get_custom_rules() {
        rules.extend(custom);
    }
    rules.retain(|rule| !is_dead_rule(rule));
    rules
}

fn matching_rule<'a>(path: &Path, rules: &'a [RiskRule]) -> Option<&'a RiskRule> {
    let name = path
        .file_name()
        .map(|value| value.to_string_lossy().to_string())
        .unwrap_or_default();
    if name.is_empty() {
        return None;
    }
    // matches() 只读 name / path / 由 path 派生的类别，size 传 0 即可。
    let probe = DirInfo {
        name,
        path: path.to_string_lossy().to_string(),
        size_bytes: 0,
        file_count: 0,
        dir_count: 0,
        risk_level: None,
        is_approximate: false,
    };
    rules.iter().find(|rule| rule.matches(&probe))
}

fn drive_root(drive: &str) -> PathBuf {
    let letter = drive
        .trim()
        .trim_end_matches(':')
        .trim_end_matches('\\')
        .trim_end_matches('/');
    PathBuf::from(format!("{}:\\", letter.to_uppercase()))
}

/// 把栈顶那些「不包含当前路径」的帧结算掉（深度优先，父先于子，所以栈有效）。
fn settle(stack: &mut Vec<Frame>, current: &Path, finished: &mut Vec<PendingItem>) {
    while let Some(top) = stack.last() {
        if current.starts_with(&top.path) {
            break;
        }
        let frame = stack.pop().expect("checked by last()");
        if let Some(item) = frame.item {
            if item.bytes > 0 {
                finished.push(item);
            }
        }
    }
}

/// 扫描一个盘符，返回按大小降序的清理候选（最多 MAX_CANDIDATES 条）。
///
/// `on_progress` 会被**节流**调用；`cancel` 每个条目检查一次。
pub fn scan_cleanup_candidates<F>(
    drive: &str,
    on_progress: F,
    cancel: Option<&AtomicBool>,
) -> Result<CleanupCandidates, String>
where
    F: Fn(CleanupScanProgress),
{
    let root = drive_root(drive);
    if !root.exists() {
        return Err(format!("Drive {} does not exist", drive));
    }
    let drive_letter = drive.trim().trim_end_matches(':').to_uppercase();
    scan_path(&root, &drive_letter, on_progress, cancel)
}

/// 扫一个具体根路径（单测用临时目录进来，避免依赖真实盘符）。
fn scan_path<F>(
    root: &Path,
    drive_letter: &str,
    on_progress: F,
    cancel: Option<&AtomicBool>,
) -> Result<CleanupCandidates, String>
where
    F: Fn(CleanupScanProgress),
{
    let rules = active_rules();
    if rules.is_empty() {
        return Err("No active risk rules".to_string());
    }

    let drive_letter = drive_letter.to_string();
    let mut stack: Vec<Frame> = Vec::new();
    let mut finished: Vec<PendingItem> = Vec::new();

    let mut dirs_processed = 0usize;
    let mut files_processed = 0usize;
    let mut last_emit = Instant::now();
    let mut last_path: Option<String> = None;

    let emit = |dirs: usize, files: usize, found: usize, path: &Option<String>| {
        on_progress(CleanupScanProgress {
            drive_letter: drive_letter.clone(),
            dirs_processed: dirs,
            files_processed: files,
            candidates_found: found,
            current_path: path.clone(),
        });
    };

    for entry in jwalk::WalkDir::new(root).follow_links(false) {
        if scanner::is_cancelled(cancel) {
            return Err("Cleanup scan cancelled".to_string());
        }
        let Ok(entry) = entry else {
            continue;
        };
        let path = entry.path();
        if path == root {
            continue;
        }
        settle(&mut stack, &path, &mut finished);

        let file_type = entry.file_type();
        if file_type.is_dir() {
            dirs_processed += 1;
            last_path = Some(path.to_string_lossy().to_string());

            let path_string = path.to_string_lossy().to_string();
            if !is_path_safe_for_cleanup(&path_string) {
                // 受保护目录：压吸收帧，防止它的字节数漏到外层命中祖先上
                stack.push(Frame {
                    path: path.clone(),
                    item: None,
                });
            } else if let Some(rule) = matching_rule(&path, &rules) {
                let name = path
                    .file_name()
                    .map(|value| value.to_string_lossy().to_string())
                    .unwrap_or_default();
                if !name.is_empty() {
                    // #56：判定必须与删除期同源。
                    //
                    // 旧写法直接把 `rule.safe_to_delete` / `rule.risk_level` 抄进候选，
                    // 于是扫描期没有白名单检查、没有规则否决权 —— 实测 C 盘上
                    // 「OneDrive\文档\Tencent Files\...\ThumbTemp」「Edge\User Data\Default」
                    // 这类危险项在 UI 上全标"可清理"，直到 preview_cleanup 才被拒。
                    // 一个清理工具告诉用户"我要删你文档目录里的东西"，哪怕后端最后会拒，
                    // 也不能接受。
                    //
                    // 这里用**词法版**判定（零 IO），规则表复用外层已加载的那一份：
                    // 详见 `pathguard::derive_risk_lexical` 的注释（残留差的方向是安全的）。
                    let (final_risk, final_safe) = crate::cleaner::derive_risk_lexical(
                        &path_string,
                        &rule.risk_level,
                        rule.safe_to_delete,
                        &rules,
                    );

                    // 外层已经是**可清理**候选时，不再为后代建帧：后代的字节并入外层。
                    //
                    // 为什么只对"可清理"的外层这么做：
                    //   `D:\SomeApp\cache`（末段 cache 但不在 AppData 下 → 被拦）
                    //   `D:\SomeApp\cache\Cache_Data`（末段 Cache_Data → 白名单内 → 可清理）
                    // 如果无条件停止下探，这个真正可清理的子目录就永远进不了候选 ——
                    // 那是拿"记账正确"换"漏找"，比记账错更糟。
                    // 所以：外层可清理 → 停止下探（用户要删就删外层）；
                    //       外层被拦   → 继续下探（后代可能自己可清理）。
                    let inside_cleanable = stack
                        .iter()
                        .any(|frame| frame.item.as_ref().is_some_and(|item| item.safe_to_delete));

                    if !inside_cleanable {
                        stack.push(Frame {
                            path: path.clone(),
                            item: Some(PendingItem {
                                name,
                                path: path_string,
                                bytes: 0,
                                risk_level: final_risk,
                                safe_to_delete: final_safe,
                            }),
                        });
                    }
                }
            }
        } else if file_type.is_file() {
            files_processed += 1;
            if let Some(top) = stack.last_mut() {
                if top.item.is_some() {
                    if let Ok(metadata) = entry.metadata() {
                        if let Some(item) = top.item.as_mut() {
                            item.bytes += metadata.len();
                        }
                    }
                }
            }
        }

        // 节流：每 2000 个文件或每 300ms 发一条
        if files_processed > 0 && files_processed.is_multiple_of(2000)
            || last_emit.elapsed() >= Duration::from_millis(300)
        {
            last_emit = Instant::now();
            emit(
                dirs_processed,
                files_processed,
                finished.len() + stack.len(),
                &last_path,
            );
        }
    }

    // 收尾：把栈里剩下的帧全部结算
    while let Some(frame) = stack.pop() {
        if let Some(item) = frame.item {
            if item.bytes > 0 {
                finished.push(item);
            }
        }
    }

    let mut items: Vec<CleanItem> = finished
        .into_iter()
        .filter(|pending| pending.bytes > 0) // 0 字节的命中没有清理价值，会把界面塞满空行
        .map(|pending| CleanItem {
            name: pending.name,
            path: pending.path,
            size_bytes: pending.bytes,
            risk_level: pending.risk_level,
            safe_to_delete: pending.safe_to_delete,
        })
        .collect();

    // 安装树内的命中强制降级：不删掉它们（用户要知道"这里有一坨 cache 但别动"），
    // 但 safe_to_delete=false + risk=High，让 preview_cleanup 把它们判成 Blocked。
    //
    // #56 之后这段**不再需要单独实现**：`derive_risk_lexical` 的第一道硬红线里
    // 就有 `is_inside_install_tree`，候选在入队时已经降级过了。
    // 留着这个空位是为了说明清楚"它去哪了"，不保留重复实现 ——
    // 两份判定正是这个 bug 的成因。

    let total_candidates = items.len();
    let total_bytes: u64 = items.iter().map(|item| item.size_bytes).sum();
    let cleanable_bytes: u64 = items
        .iter()
        .filter(|item| item.safe_to_delete)
        .map(|item| item.size_bytes)
        .sum();

    items.sort_by_key(|item| std::cmp::Reverse(item.size_bytes));
    items.truncate(MAX_CANDIDATES);
    let truncated = total_candidates > items.len();

    emit(dirs_processed, files_processed, total_candidates, &last_path);
    Ok(CleanupCandidates {
        items,
        total_candidates,
        total_bytes,
        cleanable_bytes,
        truncated,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;
    use std::sync::atomic::Ordering;

    fn temp_root(tag: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("diskpulse_cleanup_scan_test_{tag}"));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn finds_temp_dir_and_sums_bytes() {
        // 夹具必须放在**任何临时根之外**：`matches()` 恢复"纯词 pattern 也测 path"之后
        // （见 risk::tests::matches_semantics_are_pinned），
        // 落在 %TEMP% 之下的目录会因为祖先目录名带 `temp` 而全部命中 temp-files，
        // 那时"keep 不该出现"就不再成立 —— 那是语义正确的结果，不是 bug。
        // 用一个不含 `temp`/`tmp` 字样的根来测"命中与不命中"的边界。
        // 位置很讲究：不能落在 %TEMP% 之下（祖先名带 temp 会让所有子目录都命中），
        // 也不能落在 `target/` 之下（会被 classify_path 判成构建产物，
        // 由 `file-category-build` 的类别早退命中，同样会让 keep 变成候选）。
        let root = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .join("..")
            .join("scan_fixture_hit");
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(&root).unwrap();
        let temp = root.join("temp");
        fs::create_dir_all(&temp).unwrap();
        fs::write(temp.join("a.bin"), vec![0u8; 4096]).unwrap();
        fs::create_dir_all(root.join("keep")).unwrap();
        fs::write(root.join("keep").join("b.bin"), vec![0u8; 2048]).unwrap();

        let result = scan_path(&root, "T", |_| {}, None).unwrap();
        assert_eq!(result.items.len(), 1, "只有 temp 命中，keep 不该出现：{:?}", result.items);
        assert_eq!(result.items[0].name, "temp");
        assert_eq!(result.items[0].size_bytes, 4096);
        assert_eq!(result.total_candidates, 1);
        assert_eq!(result.total_bytes, 4096);
        // 这个夹具**不在清理白名单**里（既不在临时根下，名字也不是缓存目录名），
        // 所以它是"候选但不可清理"（#56 之后扫描期与删除期同源判定）。
        // 可清理的情形由 `legit_temp_candidate_stays_cleanable` 覆盖。
        assert_eq!(result.cleanable_bytes, 0);
        assert!(!result.truncated);

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn empty_match_is_filtered_out() {
        let root = temp_root("empty");
        fs::create_dir_all(root.join("temp")).unwrap(); // 空目录，0 字节

        let result = scan_path(&root, "T", |_| {}, None).unwrap();
        assert!(result.items.is_empty(), "0 字节命中必须被过滤，否则界面会被空行塞满");
        assert_eq!(result.total_candidates, 0);

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn install_tree_candidate_is_downgraded() {
        // 夹具必须在临时根之外：在 %TEMP% 下时，路径里的 `temp` 会让外层目录先命中，
        // 而后代字节按"外层可清理就并进外层"的规则被吸收，深层的安装树目录就不会单独成候选。
        let root = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .join("..")
            .join("scan_install_fixture");
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(&root).unwrap();
        // 模拟 Unity：...\Editor\Data\PlaybackEngines\...\cache\sysroot
        // 用 `temp` 作末段：它一定被 temp-files 的纯词 pattern 命中（name 探针），
        // 这样测的才是"安装树降级"，而不是"名字根本没命中任何规则"。
        let deep = root
            .join("Editor")
            .join("Data")
            .join("PlaybackEngines")
            .join("WebGLSupport")
            .join("BuildTools")
            .join("Emscripten")
            .join("temp");
        fs::create_dir_all(&deep).unwrap();
        fs::write(deep.join("a.o"), vec![0u8; 1024]).unwrap();
        // 真缓存：名字像缓存、路径不在安装树里
        let real_cache = root
            .join("ui")
            .join("uicache")
            .join("Cache")
            .join("Cache_Data");
        fs::create_dir_all(&real_cache).unwrap();
        fs::write(real_cache.join("b.png"), vec![0u8; 512]).unwrap();

        let result = scan_path(&root, "T", |_| {}, None).unwrap();
        assert_eq!(result.items.len(), 2, "实际候选：{:?}", result.items);

        let install = result
            .items
            .iter()
            .find(|item| item.path.contains("Emscripten"))
            .expect("安装树内的 cache 必须仍在列表里（只是被降级）");
        assert!(!install.safe_to_delete, "安装树内命中必须禁删");
        assert_eq!(install.risk_level, RiskLevel::High);

        let real = result
            .items
            .iter()
            .find(|item| item.path.contains("uicache"))
            .expect("真缓存必须保留");
        assert!(real.safe_to_delete, "真缓存不能被误降级");
        assert_ne!(real.risk_level, RiskLevel::High);

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn dangerous_match_outside_whitelist_is_not_marked_cleanable() {
        // #56 回归钉子：扫描期必须和删除期同源判定。
        //
        // 造一个「规则命中、但不在清理白名单里」的目录（名字带 temp）。
        // 旧实现只看 `rule.safe_to_delete`，会把它标成 低风险/可清理 ——
        // 实测就是 `OneDrive\文档\Tencent Files\...\ThumbTemp` 那一类：
        // UI 告诉用户可以删，preview_cleanup 才报 "does not match whitelist pattern"。
        //
        // 夹具放在 `target/` 下：它不在 %TEMP% 里，所以路径本身不带 `/temp/` 白名单词，
        // 才测得出"白名单外不许标可清理"。
        let root = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .join("target")
            .join("scan_veto_fixture");
        let _ = fs::remove_dir_all(&root);
        let risky = root.join("Documents").join("ThumbTemp");
        fs::create_dir_all(&risky).unwrap();
        fs::write(risky.join("a.bin"), vec![0u8; 1024]).unwrap();

        let result = scan_path(&root, "T", |_| {}, None).unwrap();
        assert_eq!(
            result.items.len(),
            1,
            "名字带 temp 的目录仍应成为候选（要让用户看见这里有一坨东西）：{:?}",
            result.items
        );
        let item = &result.items[0];
        assert!(
            !item.safe_to_delete,
            "白名单外的目录绝不能被标成可清理（#56）：{}",
            item.path
        );
        assert_eq!(item.risk_level, RiskLevel::High);
        assert_eq!(result.cleanable_bytes, 0, "不可清理项不能计入 cleanable_bytes");

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn legit_temp_candidate_stays_cleanable() {
        // 反向钉子：修 #56 不能把合法缓存一起误杀。
        // %TEMP% 下的 temp 目录必须仍然是 可清理/低风险。
        let root = temp_root("still_cleanable");
        let temp = root.join("temp");
        fs::create_dir_all(&temp).unwrap();
        fs::write(temp.join("a.bin"), vec![0u8; 4096]).unwrap();

        let result = scan_path(&root, "T", |_| {}, None).unwrap();
        assert_eq!(result.items.len(), 1);
        assert!(
            result.items[0].safe_to_delete,
            "合法 temp 目录被误杀：{:?}",
            result.items[0]
        );
        assert_ne!(result.items[0].risk_level, RiskLevel::High);
        assert_eq!(result.cleanable_bytes, 4096);

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn cancel_token_stops_scan() {
        let root = temp_root("cancel");
        let temp = root.join("temp");
        fs::create_dir_all(&temp).unwrap();
        fs::write(temp.join("a.bin"), vec![0u8; 1024]).unwrap();

        // 预先置位：第一次循环检查就应该中止
        let token = AtomicBool::new(true);
        let err = scan_path(&root, "T", |_| {}, Some(&token)).unwrap_err();
        assert_eq!(err, "Cleanup scan cancelled");
        assert!(token.load(Ordering::Relaxed));

        let _ = fs::remove_dir_all(&root);
    }

    // ── 字节归属：外层可清理时不再为后代建帧（#60）────────────

    #[test]
    fn cleanable_outer_frame_absorbs_descendants() {
        // 外层是**可清理**候选时，后代不应再产出候选，字节全记在外层。
        // 夹具放在临时根之下：这样外层目录本身可清理（白名单放行 + temp 规则命中）。
        let root = temp_root("frame_absorb");
        let deep = root.join("sub").join("cache").join("Cache_Data");
        fs::create_dir_all(&deep).unwrap();
        fs::write(deep.join("a.bin"), vec![0u8; 4096]).unwrap();
        fs::write(root.join("sub").join("b.bin"), vec![0u8; 2048]).unwrap();

        let result = scan_path(&root, "T", |_| {}, None).unwrap();
        assert_eq!(
            result.items.len(),
            1,
            "外层可清理时后代不该再产出候选：{:?}",
            result.items
        );
        let outer = &result.items[0];
        assert!(outer.safe_to_delete, "外层应可清理：{:?}", outer);
        assert_eq!(
            outer.size_bytes, 6144,
            "后代的 4096 字节必须并入外层（外层自身还有 2048）"
        );
        assert_eq!(result.total_bytes, 6144);
        assert_eq!(result.cleanable_bytes, 6144);

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn blocked_outer_still_descends_to_cleanable_child() {
        // 反向：外层被拦（`...\cache` 末段在 AppData 之外 → 不在白名单），
        // 里层 `Cache_Data` 在末段白名单里 → **仍必须产出候选**。
        // 无条件"停止下探"会把这个真正可清理的子目录永久藏起来。
        let root = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .join("..")
            .join("scan_frame_descend");
        let _ = fs::remove_dir_all(&root);
        // 外层 `npm-cache`：规则命中（name_match）但**不在白名单** → 被拦
        // 里层 `Cache_Data`：末段在白名单 → 可清理，且路径含 `npm-cache` 仍被规则认领
        let cache = root.join("npm-cache");
        let cache_data = cache.join("Cache_Data");
        fs::create_dir_all(&cache_data).unwrap();
        fs::write(cache_data.join("x.bin"), vec![0u8; 8192]).unwrap();
        // 外层也要有**直接**文件：0 字节的候选会被"0 字节没有清理价值"过滤掉，
        // 那样测的就不是"外层被拦"，而是"外层不存在"了
        fs::write(cache.join("meta.json"), vec![0u8; 512]).unwrap();

        let result = scan_path(&root, "T", |_| {}, None).unwrap();
        let outer = result.items.iter().find(|item| item.name == "npm-cache");
        let inner = result.items.iter().find(|item| item.name == "Cache_Data");
        let outer = outer.expect("外层 npm-cache 应当仍是候选（只是被拦）");
        let inner = inner.expect("里层 Cache_Data 必须仍是候选（可清理）");
        assert!(!outer.safe_to_delete, "外层 npm-cache 不在白名单，应被拦");
        assert!(
            inner.safe_to_delete,
            "里层 Cache_Data 在白名单内，必须可清理：{inner:?}"
        );
        assert_eq!(inner.size_bytes, 8192);

        let _ = fs::remove_dir_all(&root);
    }
}
