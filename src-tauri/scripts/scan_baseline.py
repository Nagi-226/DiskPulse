#!/usr/bin/env python
"""清理扫描基线快照：把"某一刻的磁盘状态"连同磁盘指纹一起存盘。

## 为什么需要它

2026-12-02 那次验收里，我拿"两天前扫出来的 cleanable_bytes = 8.45 GB"当验收红线，
结果 D:\\Temp 被清掉（5.3 GB → 34.9 MB），改完代码扫出来只有 2.23 GB，
于是"代码有没有效果"被磁盘内容变化彻底淹没 —— 结论一度反了。

**教训：跨天比绝对值 = 比磁盘，不是比代码。**

## 使用规则（重要）

1. 每次改动前跑一次本脚本，落一份基线到 `src-tauri/target/scan-baseline.json`；
2. 改完再跑一次，**先比 `disk_fingerprint`**：
   - 已用/可用空间差异 **> 5%** → 磁盘变了，**只能**用"同一次会话内 A/B"比
     （即：同一个 webd 会话里，先后跑两次 scan，中间只切代码分支/二进制）；
   - 差异 ≤ 5% → 才允许比 `cleanable_bytes` 等绝对值。
3. 快照写进 `target/`（已在 .gitignore），不污染仓库；但**必须留档**，
   否则下次又会有人拿脑子里的数字当基线。

## 用法

    python src-tauri/scripts/scan_baseline.py [--drive D] [--port 12399] [--out PATH]

需要先启动 webd：

    DISKPULSE_DESKTOP_SECRET=testsecret123 ./target/release/diskpulse-webd.exe 12399
"""

from __future__ import annotations

import argparse
import datetime as dt
import json
import shutil
import time
import urllib.request
from pathlib import Path

API_TEMPLATE = "http://127.0.0.1:{port}/desktop/cmd/"
HEADERS = {
    "Content-Type": "application/json",
    "X-DiskPulse-Session": "testsecret123",
}


def cmd(port: int, name: str, payload: dict, timeout: int = 1800) -> dict:
    request = urllib.request.Request(
        API_TEMPLATE.format(port=port) + name,
        data=json.dumps(payload).encode(),
        headers=HEADERS,
        method="POST",
    )
    return json.load(urllib.request.urlopen(request, timeout=timeout))


def nested_in_accept_list(items: list[dict]) -> int:
    """可清理项里，被另一条**可清理**候选包含的条数（应为 0）。"""

    def norm(value: str) -> str:
        return value.replace("\\", "/").lower().rstrip("/")

    accept = sorted(norm(item["path"]) for item in items if item["safe_to_delete"])
    return sum(
        1
        for index, path in enumerate(accept)
        if any(path.startswith(ancestor + "/") for ancestor in accept[:index])
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--drive", default="D")
    parser.add_argument("--port", type=int, default=12399)
    parser.add_argument(
        "--out",
        default=str(Path(__file__).resolve().parent.parent / "target" / "scan-baseline.json"),
    )
    args = parser.parse_args()

    started = time.time()
    response = cmd(args.port, "scan_cleanup_candidates", {"drive": args.drive})
    elapsed = time.time() - started
    payload = response["payload"]
    items = payload["items"]

    usage = shutil.disk_usage(f"{args.drive}:\\")
    gb = 1024**3
    snapshot = {
        "timestamp": dt.datetime.now().astimezone().isoformat(timespec="seconds"),
        "drive": args.drive,
        "total_candidates": payload["total_candidates"],
        "cleanable_bytes": payload["cleanable_bytes"],
        "accepted_top200": sum(1 for item in items if item["safe_to_delete"]),
        "nested_in_accept_list": nested_in_accept_list(items),
        "elapsed_seconds": round(elapsed, 1),
        "disk_fingerprint": {
            f"{args.drive.lower()}_free_gb": round(usage.free / gb, 1),
            f"{args.drive.lower()}_used_gb": round(usage.used / gb, 1),
        },
        # 便于同一次会话的 A/B 直接比较，而不只是看总量
        "totals": {
            "total_bytes": payload["total_bytes"],
            "truncated": payload["truncated"],
        },
    }

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(snapshot, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps(snapshot, ensure_ascii=False, indent=2))
    print(f"\n已写入 {out_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
