//! 路径安全判定的公共部件。
//!
//! 原先「安装树禁删」只写在 `cleanup_scan.rs`（扫描期），删除链的 `rule_check()`
//! 根本没有这道判定 —— 扫描期标的"已拦截"只是显示层，删除期没人复查。
//! 这里把它下沉成底层能力，扫描期与删除期共用一份，避免两边再次漂移。

use crate::risk::{built_in_rules, RiskLevel, RiskRule};
use crate::scanner::DirInfo;
use std::path::{Path, PathBuf};

/// 这些路径片段表明目标位于**已安装软件的安装树内部**：那里的 cache/temp
/// 子目录是构建工具链的一部分（例如 Unity 的 Emscripten sysroot），
/// 名字像缓存但不是缓存，删掉会破坏软件功能。
///
/// 判定刻意**保守**：宁可漏降级几条（用户还能自己判断），也不能错杀真缓存。
/// 所以绝不放 `\steamapps\` / `\common\` / `\program\` 这类宽泛词。
pub(crate) const INSTALL_PATH_MARKERS: &[&str] = &[
    "\\editor\\data\\",
    "\\playbackengines\\",
    "\\buildtools\\",
    "\\toolchain",
    "\\toolchains\\",
    "\\sdk\\",
    "\\ndk\\",
    "\\llvm\\",
    "\\msvc\\",
    "\\windows kits\\",
];

/// 路径（或其后代）是否位于安装树内部。
pub(crate) fn is_inside_install_tree(path: &str) -> bool {
    let lower = path.to_lowercase().replace('/', "\\");
    INSTALL_PATH_MARKERS.iter().any(|marker| lower.contains(marker))
}

/// 清理白名单：从「路径里含有某个词」改成「目录身份可识别」。
///
/// 旧实现（已删除）是 9 条自由子串：
/// ```text
/// /temp/  /tmp/  /cache/  npm-cache  .npm  /dxcache/
/// /deliveryoptimization/  /downloads/  /logs/
/// ```
/// 只要路径里出现这几个词就算白名单内。于是：
/// - `C:\Users\FJL03\api-worker\tmp`（AI worker 的消息队列工作目录，**10,349 个文件**）
///   因为目录名叫 `tmp` 被判成可删，**真被删掉过一次**（undo 完整恢复）
/// - `C:\Users\FJL03\Documents\temp\论文.docx` 同理
///
/// 新实现只认两种**锚定**身份，不做自由子串：
///   1. 位于已知临时根之下（`is_under_temp_root`）
///   2. 本身是已知的可重建缓存目录（`is_rebuildable_cache_dir`）
///
/// 旧 → 新覆盖对照（每一条都能说清被谁接住）：
/// | 旧子串                  | 新归属                                                |
/// |------------------------|-------------------------------------------------------|
/// | `/temp/`、`/tmp/`       | 临时根清单（%TEMP% / %TMP% / %LOCALAPPDATA%\Temp / `X:\Temp`、`X:\tmp`）|
/// | `/cache/`               | 可重建缓存目录表（见 `REBUILDABLE_CACHE_NAMES` + 应用数据根下的 `cache`）|
/// | `/dxcache/`             | 末段 `dxcache`                                        |
/// | `npm-cache`、`.npm`     | **不再单独放行**：npm 缓存位于 `X:\dev-cache\npm\_cacache` 这类路径，
/// |                          | 末段不是缓存名 → 被拦。能力损失已记录，见报告            |
/// | `/deliveryoptimization/`| **不再单独放行**：同上，靠末段/临时根判定；本机无命中   |
/// | `/downloads/`、`/logs/` | **不再放行**：下载目录与日志目录从来不是"可重建缓存"    |
///
/// 注意：**这个函数只回答"能不能进入候选"，不代表能删**。规则否决权在 `judge()` 里，
/// 两道门都要过。
pub(crate) fn is_path_allowed(path: &str) -> bool {
    let normalized = normalize_lexical_cmp(path);
    // 用户数据区优先否决：末段叫 `component_crx_cache` 也不行。
    // 实测样本：`C:\Users\FJL03\OneDrive\文档\Rockstar Games\Launcher\component_crx_cache`
    // 在改白名单之前是被拒的（当时靠"没有 /cache/ 子串"），换成末段表之后会变成可删 ——
    // 这属于**放宽**，必须堵掉：文档目录里的任何东西都不该由清理工具决定去留。
    if is_inside_user_data(&normalized) {
        return false;
    }
    is_under_temp_root(&normalized) || is_rebuildable_cache_dir(&normalized)
}

/// 用户数据区（文档 / 桌面 / OneDrive）：无论末段叫什么，一律不进白名单。
///
/// 局限（已知、已记录）：这是**路径字面量**匹配，依赖系统语言与目录名。
/// 如果用户把"文档"重定向到 `D:\MyDocs` 这种不含 `documents`/`文档` 字样的路径，
/// 这一层拦不住 —— 那种情况应改用 `SHGetKnownFolderPath` 拿真实已知文件夹再比较。
/// 之所以本轮不上那个 API：它会引入一次 shell 调用 + 一组 GUID 常量，
/// 而当前事故样本（OneDrive\文档）用字面量能拦住。
const USER_DATA_MARKERS: &[&str] = &[
    r"\documents\",
    r"\文档\",
    r"\桌面\",
    r"\desktop\",
    r"\onedrive\",
];

fn is_inside_user_data(normalized: &str) -> bool {
    let probe = format!("{normalized}\\");
    USER_DATA_MARKERS.iter().any(|marker| probe.contains(marker))
}

/// 可重建缓存目录的**末段名字**（小写比较）。
///
/// 判据是"删掉以后程序自己会重建"，且不是普通用户会给目录起的名字。
/// `cache` 单独一个词**不在此表** —— 它太常见，见 `is_rebuildable_cache_dir` 的第二条。
pub(crate) const REBUILDABLE_CACHE_NAMES: &[&str] = &[
    "cache_data",
    "code cache",
    "gpucache",
    "shadercache",
    "dxcache",
    "glcache",
    "ccache",
    "urlcache",
    "crx_cache",
    "component_crx_cache",
    "httpcache",
    "htmlcache",
];

/// 只认"位于应用数据根之下"的那个 `cache`（太泛，不能进精确名表）。
///
/// 为什么单独成一个常量而不是塞进 `REBUILDABLE_CACHE_NAMES`：那张表同时被
/// `is_path_allowed`（白名单）和删除期的规则表使用。把 `cache` 塞进去等于
/// 让 `C://Users//X//api-worker//cache` 这种路径也进白名单 —— 正是 #57 修掉的回归。
/// 这里拆开，白名单继续用 appdata 门控，规则表则可以引用两者。
pub(crate) const REBUILDABLE_CACHE_LOOSE_NAME: &str = "cache";

/// 应用数据根：只有落在这些根之下的 `...\cache` 才算"应用自建的缓存"。
///
/// 这样 `AppData\Local\X\cache` 放行，而 `C:\Users\X\api-worker\cache`、
/// `C:\Users\X\Documents\cache` 因为不在应用数据根下，不会被放行。
const APP_DATA_ROOTS: &[&str] = &[
    r"\appdata\local\",
    r"\appdata\roaming\",
    r"\appdata\locallow\",
    r"\programdata\",
];

/// 词法规范化：统一分隔符 + 小写 + 折叠重复分隔符 + 去尾部反斜杠。
///
/// 折叠必须做：调用方传进来的路径可能是 `C://Users//me//Temp`（双分隔符），
/// 不折叠的话 `starts_with(root + "\\")` 会因为多出来的反斜杠失配 ——
/// 于是合法的临时文件被判成"白名单外"（实测打挂 `appdata_local_temp_must_be_deletable`）。
fn normalize_lexical_cmp(path: &str) -> String {
    let lowered = path.to_ascii_lowercase();
    let parts: Vec<&str> = lowered
        .split(['\\', '/'])
        .filter(|segment| !segment.is_empty())
        .collect();
    parts.join("\\")
}

fn last_segment(path: &str) -> &str {
    path.rsplit('\\').next().unwrap_or("")
}

fn is_rebuildable_cache_dir(path: &str) -> bool {
    let normalized = normalize_lexical_cmp(path);
    let last = last_segment(&normalized);
    if last.is_empty() {
        return false;
    }
    if REBUILDABLE_CACHE_NAMES.contains(&last) {
        return true;
    }
    last == REBUILDABLE_CACHE_LOOSE_NAME
        && APP_DATA_ROOTS.iter().any(|root| normalized.contains(root))
}

fn is_under_temp_root(path: &str) -> bool {
    let normalized = normalize_lexical_cmp(path);
    cached_temp_roots().iter().any(|root| {
        normalized == *root
            // 允许删临时根**本身**（删完系统/程序会重建），以及它下面的一切
            || normalized.starts_with(&format!("{root}\\"))
    })
}

/// 已就绪的盘符（固定盘 + 可移动盘；跳过光驱与未就绪卷）。
fn ready_drive_letters() -> Vec<char> {
    use windows::Win32::Storage::FileSystem::{GetDriveTypeW, GetLogicalDrives};

    // 2 = DRIVE_REMOVABLE，3 = DRIVE_FIXED；1 = 未就绪，5 = 光驱
    const DRIVE_REMOVABLE: u32 = 2;
    const DRIVE_FIXED: u32 = 3;

    let mask = unsafe { GetLogicalDrives() };
    let mut letters = Vec::new();
    for i in 0..26u32 {
        if mask & (1 << i) == 0 {
            continue;
        }
        let letter = (b'A' + i as u8) as char;
        let wide: Vec<u16> = format!("{letter}:\\")
            .encode_utf16()
            .chain(std::iter::once(0))
            .collect();
        let kind = unsafe { GetDriveTypeW(windows::core::PCWSTR(wide.as_ptr())) };
        if kind == DRIVE_FIXED || kind == DRIVE_REMOVABLE {
            letters.push(letter);
        }
    }
    letters
}

/// **纯函数**的临时根计算：环境变量、LOCALAPPDATA、盘符、存在性全部由调用方注入。
/// 抽成纯函数是为了能测"注入假 TEMP 变量能不能正确解析"，不必改真实环境。
fn temp_roots_from(
    env_values: &[Option<String>],
    local_app_data: Option<&str>,
    drive_letters: &[char],
    exists: &dyn Fn(&str) -> bool,
) -> Vec<String> {
    let mut roots: Vec<String> = Vec::new();
    let mut push = |raw: &str| {
        let normalized = normalize_lexical_cmp(raw);
        if !normalized.is_empty() && !roots.contains(&normalized) {
            roots.push(normalized);
        }
    };

    for value in env_values.iter().flatten() {
        push(value);
    }
    if let Some(base) = local_app_data {
        let temp = format!("{base}\\Temp");
        if exists(&temp) {
            push(&temp);
        }
        let locallow = format!("{base}\\LocalLow\\Temp");
        if exists(&locallow) {
            push(&locallow);
        }
    }
    for letter in drive_letters {
        for name in ["Temp", "tmp"] {
            let candidate = format!("{letter}:\\{name}");
            if exists(&candidate) {
                push(&candidate);
            }
        }
    }
    roots
}

/// 运行时的临时根清单。
///
/// **不硬编码盘符**：临时根取决于这台机器（`%TEMP%`、`%TMP%`、`%LOCALAPPDATA%\Temp`、
/// 每个就绪盘根下的 `Temp`/`tmp`、`%LOCALAPPDATA%\LocalLow\Temp`）。
fn temp_roots() -> Vec<String> {
    let temp_env = std::env::var("TEMP").ok();
    let tmp_env = std::env::var("TMP").ok();
    let local_app_data = std::env::var("LOCALAPPDATA").ok();
    let drives = ready_drive_letters();
    temp_roots_from(
        &[temp_env, tmp_env],
        local_app_data.as_deref(),
        &drives,
        &|candidate| Path::new(candidate).is_dir(),
    )
}

/// 缓存一份：`is_path_allowed` 在整盘扫描里会被调用 2 万多次，
/// 每次重新枚举盘符 + `is_dir` 会让 40 秒变成几分钟。
/// 代价是运行期改 `%TEMP%` 不会被感知 —— 对清理工具来说可以接受（进程生命周期内）。
fn cached_temp_roots() -> &'static [String] {
    static CACHE: std::sync::OnceLock<Vec<String>> = std::sync::OnceLock::new();
    CACHE.get_or_init(temp_roots).as_slice()
}

/// 判定用的规范化路径。
///
/// 为什么要它：`rule_check` 原来是纯子串匹配，`C:\Windows.\Temp` 这种写法
/// 能同时绕过 `/windows/` 黑名单和命中 `/temp/` 白名单（Windows 会把
/// `Windows.` 解析成 `Windows`），8.3 短名 `C:\PROGRA~1\` 同理。
///
/// `canonicalize` 会把这类写法解析成真实路径，但它返回的路径带 `\\?\` 前缀，
/// 判定前必须剥掉，否则所有含 `/windows/` 的判断都会因为前缀不同而失配。
///
/// 路径不存在时 `canonicalize` 会失败 —— 这时回退到原字符串；后续
/// `runtime_check` 会因为"路径不存在"拒绝，不会因此漏放。
pub(crate) fn normalize_for_check(path: &str) -> String {
    match canonical_form(path) {
        Some(canonical) => canonical,
        // 路径不存在（或没有权限）时 canonicalize 会失败。这时不能直接回退原文：
        // `C://Windows.//Temp//x` 这种写法会让 `/windows/` 黑名单失配、`/temp/` 白名单命中，
        // 于是"受保护路径"被放行（实测 reason 会变成"Path no longer exists"而不是"system-protected"）。
        // 所以再做一层**词法**规范化：Win32 会忽略每个路径段末尾的「点」和「空格」。
        None => lexical_normalize(path),
    }
}

/// 词法规范化：统一分隔符，并去掉每个路径段末尾的「点」与「空格」。
/// （`Win32` 的路径解析规则：`C://Windows.//Temp` == `C://Windows//Temp`）
fn lexical_normalize(path: &str) -> String {
    let unified = path.replace('/', "\\");
    let mut parts: Vec<String> = Vec::new();
    for segment in unified.split('\\') {
        let trimmed = segment.trim_end_matches(['.', ' ']);
        parts.push(trimmed.to_string());
    }
    parts.join("\\")
}

fn canonical_form(path: &str) -> Option<String> {
    let canon: PathBuf = std::fs::canonicalize(Path::new(path)).ok()?;
    let text = canon.to_string_lossy().to_string();
    Some(strip_verbatim(&text).to_string())
}

/// 去掉 Windows 规范化路径的 `\\?\` 与 `\\?\UNC\` 前缀。
fn strip_verbatim(path: &str) -> &str {
    if let Some(rest) = path.strip_prefix(r"\\?\UNC\") {
        // UNC 需要还原成 \\server\share 形式才能参与子串判定
        return rest;
    }
    if let Some(rest) = path.strip_prefix(r"\\?\") {
        return rest;
    }
    path
}

/// 服务端**自己**按路径派生风险等级与可删性。
///
/// 为什么不能让调用方说了算：`clean_items` 原来直接读 payload 里的
/// `safe_to_delete` / `risk_level`，等于把"能不能删"的决策交给了客户端。
/// 构造一个 `{"path": "...Unity...", "safe_to_delete": true, "risk_level": "low"}`
/// 就能绕过所有显示层的"已拦截"。
pub(crate) fn derive_risk(
    path: &str,
    claimed_risk: &RiskLevel,
    claimed_safe: bool,
) -> (RiskLevel, bool) {
    judge(
        &normalize_for_check(path),
        claimed_risk,
        claimed_safe,
        &active_rules(),
    )
}

/// **扫描期专用**：和 `derive_risk` 同一套判定，但路径规范化只走词法（零 IO），
/// 规则表由调用方一次性传入。
///
/// 为什么必须有个词法版本：`derive_risk` 内部 `normalize_for_check` 会
/// `fs::canonicalize`，那是**每个候选一次文件系统调用**。C 盘一次扫描有
/// 26,402 个候选，全量 canonicalize 会把 41 秒拖成几分钟 —— 而整盘扫描本身
/// 已经是用户能忍受的上限了。
///
/// 残留差异（**方向是安全的**）：
/// - `C:\Windows.\Temp` 这类「点号别名」、8.3 短名 `PROGRA~1`，词法规范化只能
///   去掉段尾的点/空格，解析不出真实目录 —— 扫描期可能把它当合法缓存标"可清理"，
///   但删除期 `derive_risk` 会 canonicalize 出真实路径并拒绝。
/// - 符号链接/junction 同理：扫描期看的是字面路径，删除期看的是目标路径。
///
/// 也就是说：**扫描期最多比删除期乐观，绝不会比它激进**。UI 上多显示一条
/// "可清理"、点下去被后端拦住，是可以接受的（后端会给出中文原因）；
/// 反过来才是灾难：UI 说不能删、后端真删了。
pub(crate) fn derive_risk_lexical(
    path: &str,
    claimed_risk: &RiskLevel,
    claimed_safe: bool,
    rules: &[RiskRule],
) -> (RiskLevel, bool) {
    judge(&lexical_normalize(path), claimed_risk, claimed_safe, rules)
}

/// 三道判定的**唯一实现**（删除期/扫描期共用，避免两边再次漂移）。
fn judge(
    normalized: &str,
    claimed_risk: &RiskLevel,
    claimed_safe: bool,
    rules: &[RiskRule],
) -> (RiskLevel, bool) {
    // ── 硬红线：由**路径本身**决定，payload 无权覆盖 ──
    // 安装树 / 系统保护位置 / 白名单之外，一律高危禁删。
    // 这三条是 F1/F2 的核心保证：谎报 safe_to_delete 也删不掉 Unity 工具链。
    if is_inside_install_tree(normalized)
        || !super::is_path_safe_for_cleanup(normalized)
        || !is_path_allowed(normalized)
    {
        return (RiskLevel::High, false);
    }

    // ── 第二层：规则否决权 ──
    // 白名单只代表"允许进入"，不代表"可以删"。规则引擎在这里有**否决权**：
    // 只要有任何一条命中规则说不可删，就不能删。
    //
    // 为什么不用 `find` 取第一条命中的规则：宽泛规则会遮蔽更具体的规则。
    // `appdata-config` 原来的 pattern 里有 `appdata/local` 这个路径子串，
    // 正是它把 `AppData\Local\Temp\test` 这种标准临时目录误判成"高危禁删"
    // （已改成只保护 `appdata/roaming`）。
    // 为什么不能"调用方说 true 就放行"：那等于把删除决策交给 IPC 调用方，
    // 与 F5 修掉的"谎报 safe_to_delete 删掉 Unity 工具链"是同一个漏洞。
    let verdict = rule_verdict_with(normalized, rules);
    if verdict.veto.is_some() {
        return (RiskLevel::High, false);
    }
    // 一条规则都没命中 = 我们不了解它 = 不许删（保守口径）
    if !verdict.allowed_any {
        return (RiskLevel::High, false);
    }
    // ── 第三层：调用方声明 ──
    // 规则允许之后，仍要求调用方自己也认为可删：绝不比调用方更激进。
    (claimed_risk.clone(), claimed_safe)
}

/// 规则裁决结果。
pub(crate) struct RuleVerdict {
    /// 命中的、明确"不可删"的规则 id（任一条即可否决）
    pub veto: Option<String>,
    /// 是否有规则命中且认为可删
    pub allowed_any: bool,
}

/// 用「名称探针 + 路径探针」两个视角跑一遍规则表。
///
/// 为什么要两个探针：`RiskRule::matches()` 对**不含分隔符**的 pattern 只比对名字
/// （scanner 就是这么用的）。于是 `...\Temp\test` 这种"父目录叫 Temp、自己叫 test"
/// 的合法候选，一个规则都命中不了 —— 而"没命中 = 不许删"的保守口径会把它误杀
/// （实测打挂 cleaner 的取消用例）。
/// 把整条路径当作"名字"再跑一遍，等价于"让短 pattern 也能匹配路径"，
/// 而**不改动 `risk::matches` 的既有语义** —— scanner 的分类结果因此完全不变。
pub(crate) fn rule_verdict(normalized: &str) -> RuleVerdict {
    rule_verdict_with(normalized, &active_rules())
}

/// 与 `rule_verdict` 同义，但规则表由调用方传入。
///
/// 扫描期必须走这个版本：`active_rules()` 里有 `db::get_custom_rules()`，
/// 每个候选查一次库的话，26k 候选就是 26k 次 IO —— 扫描期只加载一次规则表。
pub(crate) fn rule_verdict_with(normalized: &str, rules: &[RiskRule]) -> RuleVerdict {
    let by_name = probe_for(normalized, None);
    let by_path = probe_for(normalized, Some(normalized));

    let mut veto: Option<String> = None;
    let mut allowed_any = false;
    for rule in rules {
        if !(hits_for_veto(rule, &by_name) || hits_for_veto(rule, &by_path)) {
            continue;
        }
        if rule.safe_to_delete {
            allowed_any = true;
        } else if veto.is_none() {
            veto = Some(rule.id.clone());
        }
    }
    RuleVerdict { veto, allowed_any }
}

/// 删除期的规则否决理由 —— 给 `rule_check` 用，让调用方看清被**哪条规则**拦下。
pub(crate) fn veto_reason(path: &str) -> Option<String> {
    let normalized = normalize_for_check(path);
    rule_verdict(&normalized).veto
}

/// 规则是否命中 —— 但**忽略 `file_category` 类别门控**。
///
/// `RiskRule::matches()` 对带 `file_category` 的规则有个前置门：类别不匹配就直接 false，
/// 根本不会去测 `patterns`。于是 `file-category-build` 只有在 `classify_path()` 也判成
/// build 时才会否决 —— 一个裸的 `...\Debug\` 目录不会被否决（实测分类是 dev_cache/unknown）。
///
/// 删除期要比"风险报告"更保守：只要**路径长得像构建产物/依赖目录**就不许删。
/// 所以这里绕开类别门，直接测 `name_match` 与 `patterns`。
/// 注意：这个宽松只作用于 `rule_verdict`（删除期），`risk::matches` 的既有语义未改，
/// scanner 的分类结果因此完全不变。
fn hits_for_veto(rule: &RiskRule, probe: &DirInfo) -> bool {
    if rule.matches(probe) {
        return true;
    }
    // `name_only` 的规则只认目录名：下面的"路径回退"是给短 pattern 补 path 匹配用的，
    // 对这类规则必须关掉，否则删除期会比扫描期更宽 —— 那正是我们花两轮消灭的分叉。
    if rule.name_only {
        return false;
    }
    let lower_path = probe.path.to_lowercase().replace('/', "\\");
    let lower_name = probe.name.to_lowercase().replace('/', "\\");

    let name_hits = |pattern: &str| -> bool {
        let pat = pattern.to_lowercase().replace('/', "\\");
        if pat.is_empty() {
            return false;
        }
        if pat.contains('\\') {
            lower_path.contains(&pat)
        } else {
            lower_name.contains(&pat) || lower_path.contains(&format!("{}{}{}", "\\", pat, "\\"))
        }
    };

    if let Some(ref name_pat) = rule.name_match {
        if name_hits(name_pat) {
            return true;
        }
    }
    rule.patterns.iter().any(|pattern| name_hits(pattern))
}

fn probe_for(normalized: &str, name_override: Option<&str>) -> DirInfo {
    let name = match name_override {
        Some(value) => value.to_string(),
        None => Path::new(normalized)
            .file_name()
            .map(|value| value.to_string_lossy().to_string())
            .unwrap_or_default(),
    };
    DirInfo {
        name,
        path: normalized.to_string(),
        size_bytes: 0,
        file_count: 0,
        dir_count: 0,
        risk_level: None,
        is_approximate: false,
    }
}

fn active_rules() -> Vec<RiskRule> {
    let mut rules = built_in_rules();
    if let Ok(custom) = crate::db::get_custom_rules() {
        rules.extend(custom);
    }
    // 死规则（patterns 空且既无 name_match 也无 file_category）会匹配一切，必须剔除
    rules.retain(|rule| {
        !(rule.patterns.is_empty() && rule.name_match.is_none() && rule.file_category.is_none())
    });
    rules
}

#[cfg(test)]
    mod tests {
    use super::*;

    #[test]
    fn install_tree_markers_are_conservative() {
        assert!(is_inside_install_tree(
            r"D:\U3D\6000.4.6f1\Editor\Data\PlaybackEngines\WebGLSupport\BuildTools\Emscripten\cache\a.o"
        ));
        // 真缓存不能被误判
        assert!(!is_inside_install_tree(
            r"D:\steam\steamapps\common\wallpaper_engine\ui\uicache\Cache_Data"
        ));
        assert!(!is_inside_install_tree(r"D:\Temp"));
    }

    #[test]
    fn lexical_normalization_closes_dotted_bypass_for_missing_paths() {
        // 故意用一个不存在的路径：canonicalize 必然失败，走词法分支
        // 用 MAIN_SEPARATOR 拼路径，避免源码里出现反斜杠字面量（不同编辑链路易被转义）
        let sep = std::path::MAIN_SEPARATOR;
        let input = ["C:", "Windows.", "Temp", "definitely_missing_probe.tmp"].join(&sep.to_string());
        let normalized = normalize_for_check(&input);
        let expect = format!("{sep}windows{sep}temp{sep}");
        assert!(
            normalized.to_lowercase().contains(&expect),
            "尾点必须被词法规范化掉，实际：{normalized}"
        );
        assert!(!is_path_safe_for_cleanup_like(&normalized));
    }

    /// 与 cleaner::is_path_safe_for_cleanup 等价的判定（仅用于断言可读性）
    fn is_path_safe_for_cleanup_like(path: &str) -> bool {
        super::super::is_path_safe_for_cleanup(path)
    }

    #[test]
    fn downloads_folder_must_not_be_deletable() {
        // Downloads 在白名单里（/downloads/），但 downloads-old 规则说不许删
        let (risk, safe) = derive_risk(r"C://Users//FJL03//Downloads", &RiskLevel::Low, true);
        assert!(!safe, "下载目录不能被调用方的 safe_to_delete:true 放行");
        assert_eq!(risk, RiskLevel::High);
        assert!(
            veto_reason(r"C://Users//FJL03//Downloads").is_some(),
            "必须能指出是被哪条规则否决"
        );
    }

    #[test]
    fn appdata_local_temp_must_be_deletable() {
        // 防回归：appdata-config 收窄前，这条会被误判成高危禁删
        let (_, safe) = derive_risk(
            r"C://Users//FJL03//AppData//Local//Temp//dpqa_probe.tmp",
            &RiskLevel::Low,
            true,
        );
        assert!(safe, "AppData/Local/Temp 下的临时文件必须可清理");
    }

    #[test]
    fn build_output_dirs_must_not_be_deletable() {
        // 构建产物 / 依赖目录：即使在白名单的 cache 路径下，也必须被规则否决
        let (_, build_safe) = derive_risk(r"D://work//cache//Debug", &RiskLevel::Low, true);
        assert!(!build_safe, "构建产物目录不能被删");
        let (_, venv_safe) = derive_risk(r"D://work//cache//.venv", &RiskLevel::Low, true);
        assert!(!venv_safe, "虚拟环境目录不能被删");
    }

    #[test]
    fn verbatim_prefix_is_stripped() {
        assert_eq!(strip_verbatim(r"\\?\C:\Windows\Temp"), r"C:\Windows\Temp");
        assert_eq!(strip_verbatim(r"C:\Windows\Temp"), r"C:\Windows\Temp");
    }

    #[test]
    fn normalizes_dotted_component() {
        // 需要真实存在的路径才能 canonicalize；用系统目录构造
        let dotted = r"C:\Windows.\Temp";
        if Path::new(dotted).exists() {
            let normalized = normalize_for_check(dotted);
            assert!(
                normalized.to_lowercase().contains(r"c:\windows\temp"),
                "规范化后应解析成真实路径，实际：{normalized}"
            );
        }
    }

    // ── #56：扫描期与删除期必须给出同一个结论 ──────────────────
    //
    // 下面 8 条是 #54 阶段 0 在 C 盘实测中发现"扫描期标可清理、删除期却 BLOCKED"
    // 的真实路径（已脱敏成固定字符串，不依赖本机是否还存在）。
    // 断言两件事：
    //   1) `derive_risk_lexical`（扫描期）与 `derive_risk`（删除期）结论完全一致
    //   2) 危险项必须是 safe=false；`NVIDIA\DXCache` 是合法缓存，必须仍可清理
    //      —— 防止"为了堵漏把真缓存一起误杀"
    #[test]
    fn scan_and_delete_verdicts_agree_on_previously_leaked_paths() {
        let rules = active_rules();
        let cases: [(&str, bool); 8] = [
            // 用户文档区（OneDrive）里的"看着像缓存"的目录 → 白名单外，禁删
            (
                r"C:\Users\FJL03\OneDrive\文档\Tencent Files\123456\FileRecv\ThumbTemp",
                false,
            ),
            (
                r"C:\Users\FJL03\OneDrive\文档\Rockstar Games\Launcher\component_crx_cache",
                false,
            ),
            // 浏览器整个 Profile / 已安装扩展：删了等于重置浏览器
            (r"C:\Users\FJL03\AppData\Local\Microsoft\Edge\User Data\Default", false),
            (
                r"C:\Users\FJL03\AppData\Local\Microsoft\Edge\User Data\Default\Extensions\dhoenijjpgpeimemopealfcbiecgceod\5.35.8_0",
                false,
            ),
            // 已安装软件的资源目录
            (r"C:\Users\FJL03\AppData\Roaming\UnityHub\Templates", false),
            (
                r"C:\Users\FJL03\AppData\Local\Quark\User Data\quark-agent\resources\packages\pip",
                false,
            ),
            // 真缓存：必须仍可清理（白名单 /dxcache/）
            (r"C:\Users\FJL03\AppData\Local\NVIDIA\DXCache", true),
            // Roaming 下的应用缓存：被 appdata-config 规则否决（见 #56 报告里的取舍讨论）
            (
                r"C:\Users\FJL03\AppData\Roaming\kimi-code-app\Local Storage\Cache\Cache_Data",
                false,
            ),
        ];

        for (path, expect_safe) in cases {
            let scan_verdict = derive_risk_lexical(path, &RiskLevel::Low, true, &rules);
            let delete_verdict = derive_risk(path, &RiskLevel::Low, true);
            assert_eq!(
                scan_verdict, delete_verdict,
                "扫描期与删除期判定漂移（这正是 #56 的成因）：{path}"
            );
            assert_eq!(
                scan_verdict.1, expect_safe,
                "safe_to_delete 期望 {expect_safe}，实际 {:?}：{path}",
                scan_verdict
            );
        }
    }

    #[test]
    fn lexical_helper_is_pure_string_and_agrees_with_full_check_on_ordinary_paths() {
        // 词法版只是为了省 IO，普通路径上必须和完整版给出一样的结论。
        let rules = active_rules();
        for path in [
            r"D:\Temp\cache\Chrome\Cache_Data",
            r"C:\Users\FJL03\AppData\Local\Temp\dpqa_probe.tmp",
            r"D:\work\cache\Debug",
        ] {
            assert_eq!(
                derive_risk_lexical(path, &RiskLevel::Low, true, &rules),
                derive_risk(path, &RiskLevel::Low, true),
                "词法版与完整版结论不一致：{path}"
            );
        }
    }

    // ── 白名单收紧（#57）：目录身份识别 ──────────────────────
    //
    // 背景：旧白名单是 9 条自由子串，`C:\Users\FJL03\api-worker\tmp`
    // （AI worker 的消息队列工作目录，10,349 个文件）因为目录名叫 tmp 被判可删，
    // 并且**真的被删掉过一次**（undo 完整恢复）。

    #[test]
    fn whitelist_rejects_name_based_temp_dirs() {
        // 必须拦住：只是"目录叫 tmp/temp/cache"，但不在临时根下、也不是缓存目录名
        let blocked = [
            r"C:\Users\FJL03\api-worker\tmp",       // 本次事故样本
            r"C:\Users\FJL03\api-worker\cache",
            r"C:\Users\FJL03\Documents\temp",
            r"C:\Users\FJL03\Documents\cache",
            r"C:\Users\FJL03\tmp",                  // 深度 1 的用户目录，不是盘根 X:\tmp
            r"C:\SomeApp\logs",
            r"C:\Users\FJL03\AppData\Local\Quark\User Data\quark-agent\resources\cache\pip\http-v2\b\a\2\2\8",
        ];
        for path in blocked {
            assert!(!is_path_allowed(path), "不该放行却被放行了：{path}");
        }
    }

    #[test]
    fn whitelist_allows_temp_roots_and_rebuildable_caches() {
        let local = std::env::var("LOCALAPPDATA").unwrap_or_else(|_| r"C:\Users\FJL03\AppData\Local".into());
        let temp = std::env::temp_dir().to_string_lossy().to_string();

        // ① 临时根（== 根本身 与 根之下）
        assert!(is_path_allowed(&temp), "临时根本身应放行：{temp}");
        assert!(is_path_allowed(&format!("{temp}\\anything\\deep")));
        assert!(is_path_allowed(&format!("{local}\\Temp")));
        assert!(is_path_allowed(&format!("{local}\\Temp\\anything\\deep")));
        // 盘根临时根（本机 D:\Temp）
        if Path::new(r"D:\Temp").is_dir() {
            assert!(is_path_allowed(r"D:\Temp"));
            assert!(is_path_allowed(r"D:\Temp\some\dir"));
        }

        // ② 可重建缓存目录名（末段）
        let caches = [
            r"C:\Users\FJL03\AppData\Local\NVIDIA\DXCache",
            r"C:\Users\FJL03\AppData\LocalLow\AMD\DxCache",
            r"C:\Users\FJL03\AppData\Local\Microsoft\Edge\User Data\Default\Cache\Cache_Data",
            r"C:\Users\FJL03\AppData\Local\Steam\htmlcache\Default\Cache\Cache_Data",
            r"C:\ProgramData\SogouInput\cache\urlcache",
            r"C:\Users\FJL03\AppData\Local\Ubisoft Game Launcher\cache\http2\Default\Cache\Cache_Data",
            r"C:\Users\FJL03\AppData\Local\Microsoft\Edge\User Data\component_crx_cache",
            // ③ 末段是 `cache` 且位于应用数据根之下
            r"C:\ProgramData\SogouInput\SGCefCache\SGMyInput\CefLocalStorage\Cache",
            r"C:\Users\FJL03\AppData\Local\Games\33a0a6296a20400d503c59ac0fd6341e\cache\Cache",
        ];
        for path in caches {
            assert!(is_path_allowed(path), "可重建缓存被误拦：{path}");
        }
    }

    #[test]
    fn whitelist_still_rejects_system_and_user_data() {
        // 这一条测**两道门合起来**的结果，不只看白名单。
        // 分层说明：`is_path_allowed` 只回答"这是不是清理目标的形态"
        // （临时根之下 / 可重建缓存目录），**系统保护是 `is_path_safe_for_cleanup` 的职责**。
        // 把系统保护再抄一份进白名单就是又造一套重复判定 —— #56 的漂移正是这么来的。
        // 所以这里断言的是 `derive_risk_lexical`（两道门串起来的最终结论）。
        let rules = active_rules();
        let system_paths = [
            r"C:\Windows\Temp",
            r"C:\Windows\System32",
            r"C:\Program Files\SomeApp\cache\Cache_Data",
            r"C:\Program Files (x86)\SomeApp\cache\Cache_Data",
            r"C:\$Recycle.Bin\S-1-5-21-1",
            r"C:\System Volume Information",
            r"C:\Windows\Installer",
        ];
        for path in system_paths {
            let verdict = derive_risk_lexical(path, &RiskLevel::Low, true, &rules);
            assert!(!verdict.1, "系统保护项被放行了：{path} → {verdict:?}");
        }

        // 用户数据区：在白名单这一层就要拒（不依赖后续规则表），
        // 因为"文档区里的东西"根本不是清理目标的形态。
        let user_data = [
            r"C:\Users\FJL03\OneDrive\文档\Rockstar Games\Launcher\component_crx_cache",
            r"C:\Users\FJL03\OneDrive\文档\Tencent Files\123\ThumbTemp",
            r"C:\Users\FJL03\Documents\project\cache_data",
        ];
        for path in user_data {
            assert!(!is_path_allowed(path), "用户数据区被白名单放行了：{path}");
            assert!(
                !derive_risk_lexical(path, &RiskLevel::Low, true, &rules).1,
                "用户数据区最终被判可删：{path}"
            );
        }
    }

    #[test]
    fn temp_roots_are_resolved_from_injected_environment() {
        // 纯函数版：注入假 TEMP / LOCALAPPDATA / 盘符，验证解析（不碰真实环境）
        let exists = |candidate: &str| {
            matches!(
                candidate,
                r"D:\Temp" | r"C:\Users\someone\AppData\Local\Temp"
            )
        };
        let roots = temp_roots_from(
            &[Some(r"E:\FakeTempRoot".to_string()), Some(r"E:\FakeTempRoot\\".to_string())],
            Some(r"C:\Users\someone\AppData\Local"),
            &['C', 'D'],
            &exists,
        );
        assert!(roots.contains(&r"e:\faketemproot".to_string()), "TEMP 环境变量没被采纳：{roots:?}");
        // 重复（含尾部反斜杠）必须去重
        assert_eq!(
            roots.iter().filter(|r| *r == &r"e:\faketemproot".to_string()).count(),
            1,
            "重复根没有去重：{roots:?}"
        );
        assert!(roots.contains(&r"c:\users\someone\appdata\local\temp".to_string()));
        assert!(roots.contains(&r"d:\temp".to_string()));
        // 不存在的盘根临时目录不能凭空造出来
        assert!(!roots.contains(&r"c:\temp".to_string()));
    }

    #[test]
    fn user_data_marker_guard_handles_one_drive_documents() {
        // 这一层的已知局限：只认字面量 `documents` / `文档` / `onedrive` 等
        assert!(is_inside_user_data("c:\\users\\x\\onedrive\\文档\\a\\b"));
        assert!(is_inside_user_data("c:\\users\\x\\documents\\a"));
        assert!(!is_inside_user_data("d:\\temp\\a"));
    }

    #[test]
    fn every_whitelisted_cache_name_is_also_claimed_by_a_rule() {
        // 一致性钉子：#57 的白名单和删除期的规则表是同一份知识的两个消费者。
        // 只往白名单加名字、忘了让规则认领 → `judge()` 的"没规则命中就不许删"
        // 会把这个名字整类判死（实测 13 个名字里 12 个是这种情况）。
        // 这里遍历常量本身，**不重新抄一份名字表**，所以"加名字忘加规则"
        // 和"加规则忘加名字"两种漏都会立刻红。
        for name in REBUILDABLE_CACHE_NAMES {
            let path = format!("C:////Users////FJL03////AppData////Local////{name}");
            assert!(
                is_path_allowed(&path),
                "{name} 必须在白名单里（否则表里写了也没用）"
            );
            let (risk, safe) = derive_risk(&path, &RiskLevel::Low, true);
            assert!(
                safe,
                "{name} 必须被某条规则认领（否则 judge 会因 allowed_any=false 判禁删），实际 {risk:?}"
            );
        }

        // 松散名 `cache`：只有位于应用数据根之下才放行，且同样必须被规则认领
        let app_cache = "C:////Users////FJL03////AppData////Local////SomeApp////cache";
        assert!(is_path_allowed(app_cache));
        assert!(derive_risk(app_cache, &RiskLevel::Low, true).1);
        // 反向：#57 的回归样本不能被"cache 进规则表"顺带放行
        assert!(!is_path_allowed("C:////Users////FJL03////api-worker////cache"));
        assert!(!derive_risk("C:////Users////FJL03////api-worker////cache", &RiskLevel::Low, true).1);
    }
}
