fn main() {
    tauri_build::build();

    println!("cargo:rustc-check-cfg=cfg(diskpulse_test_manifest)");
    println!("cargo:rerun-if-env-changed=DISKPULSE_TEST_MANIFEST");
    if std::env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("windows")
        && std::env::var("DISKPULSE_TEST_MANIFEST").as_deref() == Ok("1")
    {
        println!("cargo:rustc-cfg=diskpulse_test_manifest");
        let out = std::env::var("OUT_DIR").expect("OUT_DIR not set");
        println!("cargo:rustc-link-search=native={out}");
    }

    delay_load_comctl32();
}

/// 让 `comctl32.dll` 走**延迟加载**，解决测试宿主 `0xC0000139` 加载失败。
///
/// 根因：本 crate 通过 `windows` crate 用到了 `TaskDialogIndirect`，这个导出只存在于
/// ComCtl32 **v6**（SxS 程序集）；System32 的 `comctl32.dll` 是 v5.82，导出表里
/// **没有**它（`objdump -p` 实测为 0）。只有当二进制自带"声明依赖 v6"的应用清单时，
/// 加载器才会重定向到 v6 程序集。
///
/// `tauri_build::build()` 只给 **bin** 目标注入清单。`cargo test --lib` 生成的测试宿主
/// 没有清单 → 加载期解析 `comctl32!TaskDialogIndirect` 失败 → 进程还没进 `main`
/// 就以 `0xC0000139 STATUS_ENTRYPOINT_NOT_FOUND` 退出，188 个测试一个都跑不起来。
///
/// 为什么不用"给测试宿主也塞一份清单"：清单只能对所有目标生效
/// （`cargo:rustc-link-arg-tests` 在本包无效——单元测试源自 `[lib]` 目标，没有 `[[test]]`），
/// 而 bin 已经有 tauri 注入的清单，再加一份同样的 `<dependency>` 会被 mt.exe 判为
/// 重复依赖，实测把 `diskpulse_relay` 链接打挂（LNK1123）。
///
/// 延迟加载则两全：加载期完全不解析 comctl32 的符号（测试宿主能起来），
/// 真要弹任务对话框时，bin 的清单仍会把 comctl32 解析到 v6 程序集。
fn delay_load_comctl32() {
    if std::env::var("CARGO_CFG_TARGET_OS").as_deref() != Ok("windows") {
        return;
    }
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() != Ok("msvc") {
        return;
    }
    println!("cargo:rustc-link-arg=/DELAYLOAD:comctl32.dll");
    // /DELAYLOAD 需要 delayimp.lib 提供 __delayLoadHelper2
    println!("cargo:rustc-link-arg=/DEFAULTLIB:delayimp");
}
