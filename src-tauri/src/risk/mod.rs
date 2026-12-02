use crate::scanner::{DirInfo, DriveInfo};
use serde::{Deserialize, Serialize};
use std::path::Path;

/// Risk level for cleanup safety
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub enum RiskLevel {
    #[serde(rename = "low")]
    Low,
    #[serde(rename = "medium")]
    Medium,
    #[serde(rename = "high")]
    High,
}

impl std::fmt::Display for RiskLevel {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            RiskLevel::Low => write!(f, "low"),
            RiskLevel::Medium => write!(f, "medium"),
            RiskLevel::High => write!(f, "high"),
        }
    }
}

/// A classified item in the risk report
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RiskItem {
    pub name: String,
    pub path: String,
    pub size_bytes: u64,
    pub file_count: u64,
    pub dir_count: u64,
    pub risk_level: RiskLevel,
    pub category: String,
    pub explanation: String,
    pub safe_to_delete: bool,
}

/// Summary statistics for a risk report
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RiskSummary {
    pub total_items: usize,
    pub low_risk_count: usize,
    pub medium_risk_count: usize,
    pub high_risk_count: usize,
    pub low_risk_bytes: u64,
    pub medium_risk_bytes: u64,
    pub high_risk_bytes: u64,
    pub safe_deletable_bytes: u64,
}

/// Complete risk report
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RiskReport {
    pub drive_letter: String,
    pub items: Vec<RiskItem>,
    pub summary: RiskSummary,
}

/// A risk classification rule
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct RiskRule {
    pub id: String,
    pub patterns: Vec<String>,
    pub risk_level: RiskLevel,
    pub category: String,
    pub explanation: String,
    pub safe_to_delete: bool,
    pub name_match: Option<String>,
    #[serde(default)]
    pub file_category: Option<String>,
    /// 只按**目录名**匹配，不测整条路径。
    ///
    /// 为什么需要第三种模式：`matches()` 原本只有"带分隔符 → 只测 path"和
    /// "纯词 → path + name"两种。`cache` 这种词放进纯词模式会命中路径中段的
    /// 任意 `\cache\` 子目录，导致候选数翻倍（实测 50,625 → 105,172）、
    /// 扫描耗时 2.1×（63→145s）、峰值内存 477 MB。它需要的是"只认名字"。
    ///
    /// `#[serde(default)]`：DB 里存的自定义规则和 IPC 传来的规则都没有这个字段，
    /// 缺省 false 才能反序列化不炸。
    #[serde(default)]
    pub name_only: bool,
}

impl RiskRule {
    pub fn matches(&self, dir: &DirInfo) -> bool {
        let lower_name = normalize_match_text(&dir.name);
        let lower_path = normalize_match_text(&dir.path);
        let category_matches = self
            .file_category
            .as_ref()
            .map(|expected| {
                let actual = crate::fileclass::category_id(&crate::fileclass::classify_path(
                    Path::new(&dir.path),
                ));
                actual == expected
            })
            .unwrap_or(true);

        if !category_matches {
            return false;
        }
        if self.file_category.is_some() {
            return true;
        }

        if let Some(ref name_pat) = self.name_match {
            let pat = normalize_match_text(name_pat);
            // 带分隔符的 pattern 拿目录名去测永远不可能命中（`windows/installer`），
            // 只能测整条路径；纯词 pattern（`temp`/`logs`）**两边都要测** ——
            // `D:\Temp\subdir` 这种"关键词只在祖先目录名里"的情况，只有 path 测得到。
            let hit = if pat.contains('/') || pat.contains('\\') {
                lower_path == pat || lower_path.contains(&pat)
            } else {
                lower_name == pat
                    || lower_name.contains(&pat)
                    || lower_path == pat
                    || lower_path.contains(&pat)
            };
            if hit {
                return true;
            }
        }

        // 技术债：`matches()` 目前只有两种匹配模式 ——
        //   * 带分隔符的 pattern → **只**测整条 path（`windows/installer`、`chrome/user data`）
        //   * 纯词 pattern      → path **和** name 都测（`temp`、`cache`）
        // **缺少第三种：只测 name**。
        // 真实需求已经在 `cache` 上出现了：我们想认"名字正好是 cache 的目录"，
        // 却不想让"路径中段出现过 cache"的任意子目录都命中（那会让候选数翻倍，
        // 实测 D 盘 5 万 → 10.5 万）。现在的绕法是把 `cache` 放进规则模式表、
        // 靠白名单（appdata 门控）兜底，属于"用下游门控补上游表达力不足"。
        // 现已补上第三种（`RiskRule::name_only`，只认目录名），`cache` 走的就是它；
        // 该字段的语义在 `matches()` / `pathguard::hits_for_veto` 两处同步，
        // 回归断言见 `name_only_matches_name_but_not_path_segment`。
        if self.patterns.is_empty() {
            return self.file_category.is_some();
        }

        self.patterns.iter().any(|pattern| {
            if self.name_only {
                test_rule_pattern(pattern, &lower_name)
            } else if pattern.contains('/') || pattern.contains('\\') {
                test_rule_pattern(pattern, &lower_path)
            } else {
                test_rule_pattern(pattern, &lower_path) || test_rule_pattern(pattern, &lower_name)
            }
        })
    }
}

/// Default risk ruleset — embedded in binary, can be overridden later.
fn default_rules() -> Vec<RiskRule> {
    vec![
        RiskRule {
            id: "temp-files".into(),
            patterns: vec!["temp".into(), "tmp".into()],
            risk_level: RiskLevel::Low,
            category: "temporary_files".into(),
            explanation: "临时文件：可安全清理，需要时会自动重建"
                .into(),
            safe_to_delete: true,
            name_match: None,
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "browser-cache".into(),
            patterns: vec![
                "chrome/user data".into(),
                "firefox/profiles".into(),
                "edge/user data".into(),
            ],
            risk_level: RiskLevel::Low,
            category: "browser_cache".into(),
            explanation: "浏览器缓存：可安全清理，后续使用时会重新下载".into(),
            safe_to_delete: true,
            // 这里原本是 `Some("cache")`：会把**任何**名字里带 cache 的目录
            // （`ccache`、`notacache`）都抢过来标成"浏览器缓存" —— 语义错误。
            // 而 `matching_rule` 用 `find()` 取第一条命中规则，`browser-cache` 排第 2，
            // 于是 `ccache` 会被它遮蔽掉真正的归属。
            // 现在只靠下面三条浏览器 profile 路径 pattern 命中；
            // `ccache` / `Cache_Data` 交给 `file-category-dev-cache` 与删除期白名单。
            name_match: None,
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "nvidia-dx-cache".into(),
            patterns: vec!["nvidia/dxcache".into(), "amd/dxcache".into()],
            risk_level: RiskLevel::Low,
            category: "gpu_cache".into(),
            explanation: "GPU 着色器缓存：可安全清理，下次启动游戏时自动重建".into(),
            safe_to_delete: true,
            name_match: Some("/dxcache".into()),
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "npm-cache".into(),
            patterns: vec![".npm".into(), "npm-cache".into()],
            risk_level: RiskLevel::Low,
            category: "developer_cache".into(),
            explanation: "npm 包缓存：可安全清理，下次安装依赖时重新下载".into(),
            safe_to_delete: true,
            name_match: Some("npm-cache".into()),
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "pip-cache".into(),
            patterns: vec!["pip/cache".into(), ".cache/pip".into()],
            risk_level: RiskLevel::Low,
            category: "developer_cache".into(),
            explanation: "pip 包缓存：可安全清理，下次安装依赖时重新下载".into(),
            safe_to_delete: true,
            name_match: Some("pip".into()),
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "cargo-cache".into(),
            patterns: vec![".cargo/registry".into(), ".cargo/git".into()],
            risk_level: RiskLevel::Low,
            category: "developer_cache".into(),
            explanation: "Cargo 注册表缓存：可安全清理，下次构建时重新下载"
                .into(),
            safe_to_delete: true,
            name_match: Some(".cargo".into()),
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "delivery-optimization".into(),
            patterns: vec!["deliveryoptimization".into()],
            risk_level: RiskLevel::Low,
            category: "windows_cache".into(),
            explanation: "Windows 传递优化文件：可安全清理".into(),
            safe_to_delete: true,
            name_match: Some("deliveryoptimization".into()),
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "recycle-bin".into(),
            patterns: vec!["$recycle.bin".into()],
            risk_level: RiskLevel::Low,
            category: "recycle_bin".into(),
            explanation: "回收站内容：其中的文件已由用户标记为删除".into(),
            safe_to_delete: true,
            name_match: Some("$recycle.bin".into()),
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "file-category-dev-cache".into(),
            patterns: vec!["/.cache".into(), "/.pytest_cache".into(), "/.mypy_cache".into(), "/.ruff_cache".into()],
            risk_level: RiskLevel::Low,
            category: "developer_cache".into(),
            explanation: "开发工具缓存：由分类器或路径识别，可按需清理".into(),
            safe_to_delete: true,
            name_match: None,
            file_category: Some("dev_cache".into()),
            name_only: false,
        },
        RiskRule {
            id: "file-category-build".into(),
            patterns: vec!["/cmakefiles".into(), "/debug".into(), "/release".into(), "/.ninja".into()],
            risk_level: RiskLevel::Medium,
            category: "build_output".into(),
            explanation: "构建产物：由分类器或路径识别，清理前请确认项目未在使用".into(),
            safe_to_delete: false,
            name_match: None,
            file_category: Some("build".into()),
            name_only: false,
        },
        RiskRule {
            id: "file-category-dependency".into(),
            patterns: vec!["/.venv".into(), "/site-packages".into(), "/.m2/repository".into(), "/.cargo/registry".into()],
            risk_level: RiskLevel::Medium,
            category: "dependency_cache".into(),
            explanation: "依赖内容：由分类器或路径识别，清理前请确认没有活跃项目依赖".into(),
            safe_to_delete: false,
            name_match: None,
            file_category: Some("dependency".into()),
            name_only: false,
        },
        RiskRule {
            id: "downloads-old".into(),
            patterns: vec!["downloads".into(), "download".into()],
            risk_level: RiskLevel::Medium,
            category: "downloads".into(),
            explanation: "下载目录：清理前请检查其中文件".into(),
            safe_to_delete: false,
            name_match: Some("downloads".into()),
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "large-logs".into(),
            patterns: vec!["/logs".into(), "\\logs".into(), "logs".into()],
            risk_level: RiskLevel::Medium,
            category: "log_files".into(),
            explanation: "日志文件：清理前请确认不再需要用于排障".into(),
            safe_to_delete: false,
            name_match: Some("log".into()),
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "winsxs".into(),
            patterns: vec!["winsxs".into()],
            risk_level: RiskLevel::Medium,
            category: "windows_components".into(),
            explanation: "Windows 组件存储：请使用 DISM 清理，不要手动删除".into(),
            safe_to_delete: false,
            name_match: Some("winsxs".into()),
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "windows-installer".into(),
            patterns: vec!["windows/installer".into()],
            risk_level: RiskLevel::High,
            category: "system_installer".into(),
            explanation: "Windows Installer 数据库：禁止删除，卸载软件仍需使用"
                .into(),
            safe_to_delete: false,
            name_match: Some("installer".into()),
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "windows-system".into(),
            patterns: vec!["windows/system32".into(), "windows/syswow64".into()],
            risk_level: RiskLevel::High,
            category: "system_critical".into(),
            explanation: "Windows 系统目录：禁止删除，否则操作系统会损坏".into(),
            safe_to_delete: false,
            name_match: None,
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "program-files".into(),
            patterns: vec!["program files (x86)".into(), "program files".into()],
            risk_level: RiskLevel::High,
            category: "installed_applications".into(),
            explanation: "已安装应用：仅通过系统“设置 > 应用”卸载".into(),
            safe_to_delete: false,
            name_match: None,
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "wechat-qq-data".into(),
            patterns: vec![
                "wechat files".into(),
                "tencent files".into(),
                "qq files".into(),
            ],
            risk_level: RiskLevel::High,
            category: "chat_user_data".into(),
            explanation: "聊天应用用户数据：包含个人文件和历史记录，禁止清理".into(),
            safe_to_delete: false,
            name_match: None,
            file_category: None,
            name_only: false,
        },
        RiskRule {
            id: "appdata-config".into(),
            // 只保护 Roaming（真正的用户配置）；**不**保护 AppData\Local：
            // Local 下面有 Temp、各类 Cache 这些合法清理目标，整片禁删会误杀
            // （实测把 `AppData\Local\Temp\test` 判成"高危禁删"，打挂了 cleaner 的取消用例）。
            // Local 里真正需要保护的目录本来就不在删除白名单里，会被硬红线挡住。
            patterns: vec!["appdata/roaming".into()],
            risk_level: RiskLevel::High,
            category: "user_config".into(),
            explanation: "应用配置目录：包含用户设置和数据，禁止清理".into(),
            safe_to_delete: false,
            name_match: None,
            file_category: None,
            name_only: false,
        },
    ]
}

/// Classify a scan result into risk levels
pub fn classify_risks(drive_info: &DriveInfo) -> RiskReport {
    let rules = default_rules();
    classify_risks_with_rules(drive_info, &rules)
}

/// Classify a scan result with a supplied registry of built-in/custom rules.
pub fn classify_risks_with_rules(drive_info: &DriveInfo, rules: &[RiskRule]) -> RiskReport {
    let mut items: Vec<RiskItem> = Vec::new();

    for dir in &drive_info.top_dirs {
        let (risk_level, category, explanation, safe_to_delete) = match_rule(dir, rules);

        items.push(RiskItem {
            name: dir.name.clone(),
            path: dir.path.clone(),
            size_bytes: dir.size_bytes,
            file_count: dir.file_count,
            dir_count: dir.dir_count,
            risk_level,
            category,
            explanation,
            safe_to_delete,
        });
    }

    // Sort: high risk first (for visibility), then by size
    items.sort_by(|a, b| {
        let risk_order = |r: &RiskLevel| match r {
            RiskLevel::High => 0,
            RiskLevel::Medium => 1,
            RiskLevel::Low => 2,
        };
        risk_order(&a.risk_level)
            .cmp(&risk_order(&b.risk_level))
            .then(b.size_bytes.cmp(&a.size_bytes))
    });

    let mut summary = RiskSummary {
        total_items: items.len(),
        low_risk_count: 0,
        medium_risk_count: 0,
        high_risk_count: 0,
        low_risk_bytes: 0,
        medium_risk_bytes: 0,
        high_risk_bytes: 0,
        safe_deletable_bytes: 0,
    };
    for item in &items {
        match item.risk_level {
            RiskLevel::Low => {
                summary.low_risk_count += 1;
                summary.low_risk_bytes += item.size_bytes;
            }
            RiskLevel::Medium => {
                summary.medium_risk_count += 1;
                summary.medium_risk_bytes += item.size_bytes;
            }
            RiskLevel::High => {
                summary.high_risk_count += 1;
                summary.high_risk_bytes += item.size_bytes;
            }
        }
        if item.safe_to_delete {
            summary.safe_deletable_bytes += item.size_bytes;
        }
    }

    RiskReport {
        drive_letter: drive_info.drive_letter.clone(),
        items,
        summary,
    }
}

fn match_rule(dir: &DirInfo, rules: &[RiskRule]) -> (RiskLevel, String, String, bool) {
    // Check for developer project detection (medium risk)
    if is_developer_project(&dir.path) {
        return (
            RiskLevel::Medium,
            "developer_project".into(),
            "检测到活跃开发项目：包含 .git 或项目清单，禁止自动清理".into(),
            false,
        );
    }

    for rule in rules {
        if rule.matches(dir) {
            return (
                rule.risk_level.clone(),
                rule.category.clone(),
                rule.explanation.clone(),
                rule.safe_to_delete,
            );
        }
    }

    // Default: unknown directories are medium risk
    (
        RiskLevel::Medium,
        "unknown".into(),
        "未知目录：操作前请人工检查".into(),
        false,
    )
}

/// Check if a path looks like an active developer project.
fn is_developer_project(path: &str) -> bool {
    let lower = normalize_match_text(path);
    lower.contains("/.git")
        || lower.contains("/cargo.toml")
        || lower.contains("/package.json")
        || lower.contains("/pyproject.toml")
        || lower.contains("/go.mod")
        || lower.contains("/node_modules")
        || lower.contains("/target")
}

fn normalize_match_text(input: &str) -> String {
    input.replace('\\', "/").to_lowercase().trim().to_string()
}

/// Test whether a user rule pattern matches a path/name.
///
/// Plain patterns keep the legacy "contains" behavior; patterns with `*` or `?`
/// are treated as simple globs against normalized, case-insensitive paths.
pub fn test_rule_pattern(pattern: &str, test_path: &str) -> bool {
    let pattern = normalize_match_text(pattern);
    let test_path = normalize_match_text(test_path);
    if pattern.is_empty() || test_path.is_empty() {
        return false;
    }

    if !pattern.contains('*') && !pattern.contains('?') {
        return test_path.contains(&pattern);
    }

    glob_matches(&pattern, &test_path) || glob_matches(&format!("*{}*", pattern), &test_path)
}

fn glob_matches(pattern: &str, text: &str) -> bool {
    let pattern = pattern.as_bytes();
    let text = text.as_bytes();
    let mut matched = vec![vec![false; text.len() + 1]; pattern.len() + 1];
    matched[0][0] = true;

    for p in 1..=pattern.len() {
        if pattern[p - 1] == b'*' {
            matched[p][0] = matched[p - 1][0];
        }
    }

    for p in 1..=pattern.len() {
        for t in 1..=text.len() {
            matched[p][t] = match pattern[p - 1] {
                b'*' => matched[p - 1][t] || matched[p][t - 1],
                b'?' => matched[p - 1][t - 1],
                value => value == text[t - 1] && matched[p - 1][t - 1],
            };
        }
    }

    matched[pattern.len()][text.len()]
}

/// Get all rules with user overrides applied.
pub fn get_rules_with_overrides(
    overrides: &std::collections::HashMap<String, bool>,
) -> Vec<RiskRule> {
    default_rules()
        .into_iter()
        .map(|mut rule| {
            if let Some(&safe) = overrides.get(&rule.id) {
                rule.safe_to_delete = safe;
            }
            rule
        })
        .collect()
}

pub fn risk_level_from_str(value: &str) -> Option<RiskLevel> {
    match value.to_ascii_lowercase().as_str() {
        "low" => Some(RiskLevel::Low),
        "medium" => Some(RiskLevel::Medium),
        "high" => Some(RiskLevel::High),
        _ => None,
    }
}

pub fn built_in_rules() -> Vec<RiskRule> {
    let mut rules = default_rules();

    // 「可重建缓存」规则：认领 `pathguard` 白名单里的那些末段名字。
    //
    // 为什么需要它：`judge()` 有一条"一条规则都没命中 = 我们不了解它 = 不许删"。
    // 白名单（`is_path_allowed`）认得 `ccache` / `Cache_Data` / `Code Cache` …，
    // 但规则表一条都不认识 → 这些目录全被判禁删（实测：13 个白名单名字里 12 个
    // `allowed_any = false`）。白名单和规则表是同一份知识的两个消费者，
    // 所以名字表**只有一份**，就放在 `pathguard`，这里只做引用。
    //
    // 必须**追加在最后**：`matching_rule` 用 `find()` 取第一条命中，
    // 放末尾它就只能"填空"，永远不会遮蔽已有的具体规则。
    // 规则一：12 个精确名。纯词模式（path + name 都测）——这些名字够独特，
    // 祖先目录里出现它们恰恰说明里面也是缓存。
    rules.push(RiskRule {
        id: "rebuildable-cache".into(),
        patterns: crate::cleaner::REBUILDABLE_CACHE_NAMES
            .iter()
            .map(|name| (*name).to_string())
            .collect(),
        risk_level: RiskLevel::Low,
        category: "developer_cache".into(),
        explanation: "可重建的应用/编译缓存：清理后程序会按需重建".into(),
        safe_to_delete: true,
        name_match: None,
        file_category: None,
        name_only: false,
    });

    // 规则二：`cache` 单独一条，且**只认目录名**。
    //
    // 为什么不能和上面合并：`cache` 太泛，用纯词模式会命中路径中段的任意
    // `\cache\` 子目录 → 候选数翻倍（50,625 → 105,172）、扫描 2.1×（63 → 145s）。
    // 拆开后 `...\AppData\Local\SomeApp\cache` 本体仍被认领（白名单 (b) 分支不再是死代码），
    // 但它下面的 `js`/`data_0` 这类子目录不会跟着变成候选。
    rules.push(RiskRule {
        id: "rebuildable-cache-loose".into(),
        patterns: vec![crate::cleaner::REBUILDABLE_CACHE_LOOSE_NAME.to_string()],
        risk_level: RiskLevel::Low,
        category: "developer_cache".into(),
        explanation: "应用自建的缓存目录（末段为 cache）：清理后会自动重建".into(),
        safe_to_delete: true,
        name_match: None,
        file_category: None,
        name_only: true,
    });

    rules
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::scanner::DirInfo;

    fn make_dir(name: &str, path: &str) -> DirInfo {
        DirInfo {
            name: name.into(),
            path: path.into(),
            size_bytes: 1_000_000_000,
            file_count: 100,
            dir_count: 10,
            risk_level: None,
            is_approximate: false,
        }
    }

    #[test]
    fn test_temp_is_low_risk() {
        let dir = make_dir("Temp", "C:\\Windows\\Temp");
        let rules = default_rules();
        let (level, category, _, safe) = match_rule(&dir, &rules);
        assert_eq!(level, RiskLevel::Low);
        assert_eq!(category, "temporary_files");
        assert!(safe);
    }

    #[test]
    fn test_windows_is_high_risk() {
        // Program Files match
        let dir = make_dir("Program Files", "C:\\Program Files");
        let rules = default_rules();
        let (level, category, _, safe) = match_rule(&dir, &rules);
        assert_eq!(level, RiskLevel::High);
        assert_eq!(category, "installed_applications");
        assert!(!safe);
    }

    #[test]
    fn test_npm_cache_is_low_risk() {
        let dir = make_dir("npm-cache", "C:\\Users\\user\\AppData\\Local\\npm-cache");
        let rules = default_rules();
        let (level, _, _, safe) = match_rule(&dir, &rules);
        assert_eq!(level, RiskLevel::Low);
        assert!(safe);
    }

    #[test]
    fn test_rule_pattern_matches_plain_text_and_globs() {
        assert!(test_rule_pattern(
            "Users/*/AppData/Local/*Cache",
            r"C:\Users\alice\AppData\Local\ShaderCache"
        ));
        assert!(test_rule_pattern("archive-cache", r"D:\data\archive-cache"));
        assert!(!test_rule_pattern(
            "Users/*/AppData/Local/*Cache",
            r"C:\Users\alice\AppData\Roaming\ShaderCache"
        ));
    }

    #[test]
    fn test_classify_risks_generates_report() {
        let drive = DriveInfo {
            drive_letter: "C".into(),
            total_bytes: 500_000_000_000,
            used_bytes: 300_000_000_000,
            free_bytes: 200_000_000_000,
            top_dirs: vec![
                make_dir("Windows", "C:\\Windows"),
                make_dir("Temp", "C:\\Windows\\Temp"),
                make_dir("Users", "C:\\Users"),
                make_dir("Program Files", "C:\\Program Files"),
            ],
        };
        let report = classify_risks(&drive);
        assert_eq!(report.summary.total_items, 4);
        assert!(report.summary.high_risk_count >= 1);
        assert!(report.summary.low_risk_count >= 1);
        assert!(report.summary.safe_deletable_bytes > 0);
    }

    #[test]
    fn test_risk_level_serialization() {
        let level = RiskLevel::Low;
        let json = serde_json::to_string(&level).unwrap();
        assert_eq!(json, r#""low""#);

        let parsed: RiskLevel = serde_json::from_str(r#""high""#).unwrap();
        assert_eq!(parsed, RiskLevel::High);
    }

    // ── matches() 语义钉子（#59）──────────────────────────────
    //
    // 之前有人为了"让带分隔符 pattern 生效"，顺手把**纯词** pattern 的 path 匹配
    // 一起取消了 —— 于是 `D://Temp//subdir` 这种"关键词只在祖先目录名里"的目录
    // 不再命中 `temp-files`，而这类目录根本量不出来（不进候选的样本看不见）。
    // 这条测试把两种 pattern 的语义分别锁住。
    fn probe(name: &str, path: &str) -> DirInfo {
        DirInfo {
            name: name.into(),
            path: path.into(),
            size_bytes: 0,
            file_count: 0,
            dir_count: 0,
            risk_level: None,
            is_approximate: false,
        }
    }

    #[test]
    fn matches_semantics_are_pinned() {
        // ① 带分隔符的 pattern：只能测 path（拿 name 测永远不命中）
        //    `windows/installer` 命中的是 path，name 只是 installer
        let rule = RiskRule {
            id: "pin-sep".into(),
            patterns: vec!["windows/installer".into()],
            risk_level: RiskLevel::High,
            category: "system_installer".into(),
            explanation: "pin".into(),
            safe_to_delete: false,
            name_match: None,
            file_category: None,
            name_only: false,
        };
        assert!(
            rule.matches(&probe("Installer", r"C:/Windows/Installer")),
            "带分隔符 pattern 必须按 path 命中"
        );
        // name 里含 installer，但 path 不含 `windows/installer` → 必须不命中
        assert!(
            !rule.matches(&probe("installer", r"D:/tools/installer")),
            "带分隔符 pattern 不能靠 name 命中"
        );

        // ② 纯词 pattern：name 命中 → true
        let temp_rule = RiskRule {
            id: "pin-word".into(),
            patterns: vec!["temp".into(), "tmp".into()],
            risk_level: RiskLevel::Low,
            category: "temporary_files".into(),
            explanation: "pin".into(),
            safe_to_delete: true,
            name_match: None,
            file_category: None,
            name_only: false,
        };
        assert!(temp_rule.matches(&probe("Temp", r"D:/Temp")));

        // ③ 纯词 pattern：name 不命中、但 path 含 \temp\ → 必须 true（关键回归点）
        assert!(
            temp_rule.matches(&probe("subdir", r"D:/Temp/subdir")),
            "纯词 pattern 必须保留 path 匹配：关键词只在祖先目录名里也要命中"
        );

        // ④ 完全不相关 → false
        assert!(!temp_rule.matches(&probe("photos", r"D:/photos/2024")));
    }

    #[test]
    fn name_only_matches_name_but_not_path_segment() {
        // `cache` 这类"只认名字"的词：目录本身叫 cache 要命中；
        // 路径中段出现 \cache\ 但自己叫别的名字，**不能**命中。
        // 这是 2.1× 扫描回归的钉子（候选数翻倍的根因就是后者被命中）。
        let loose = RiskRule {
            id: "pin-name-only".into(),
            patterns: vec!["cache".into()],
            risk_level: RiskLevel::Low,
            category: "developer_cache".into(),
            explanation: "pin".into(),
            safe_to_delete: true,
            name_match: None,
            file_category: None,
            name_only: true,
        };

        // ① 名字命中
        assert!(loose.matches(&probe("cache", r"D:/AppData/Local/SomeApp/cache")));
        // ② 路径中段含 cache，但自己叫 js → 不命中
        assert!(
            !loose.matches(&probe("js", r"D:/AppData/Local/SomeApp/cache/js")),
            "name_only 的规则不能命中路径中段的 \\cache\\ 子目录"
        );
        // ③ 同理：路径里出现 cache 但名字是 data_0
        assert!(!loose.matches(&probe("data_0", r"C:/Users/me/AppData/Local/x/cache/data_0")));

        // ④ 对照组：同样的 pattern 用纯词模式（name_only=false）就会命中 ② —— 证明差异来自该字段
        let mut word = loose.clone();
        word.name_only = false;
        word.id = "pin-word".into();
        assert!(
            word.matches(&probe("js", r"D:/AppData/Local/SomeApp/cache/js")),
            "纯词模式应当命中路径中段（这是既有语义，不能被 name_only 改动影响）"
        );
    }
}
