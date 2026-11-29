#!/usr/bin/env python3
"""拉取 F14 在 folly v2024.01.15.00 的依赖闭包（Windows/macOS 侧执行，WSL 内 github 不可达）。

用法：
    python bench/container/fetch_folly_f14.py [输出目录]
默认输出到 /tmp/folly_f14_full（WSL）或 %TEMP%\\folly_f14_full（Windows）。
随后：
    FOLLY_ROOT=<输出目录> bash bench/container/run_f14_ab.sh

说明：
- F14 不是 header-only：除头文件外还需 `folly/container/detail/F14Table.cpp`
  （定义 kEmptyTagVector / F14LinkCheck::check）；`SafeAssert.cpp` 的文件层依赖过多，
  benchmark 用 `f14_safe_assert_shim.cpp` 提供等价 abort 垫片。
- `folly/folly-config.h` 是 CMake 生成物，源码树没有；bench 用 `-DFOLLY_NO_CONFIG`
  走 `portability/Config.h` 的平台默认分支，故不需要该文件。
"""
import re
import sys
import urllib.error
import urllib.request
from pathlib import Path

REF = "v2024.01.15.00"
RAW = "https://raw.githubusercontent.com/facebook/folly/{ref}/{path}"
SEEDS = [
    "folly/container/F14Map.h",
    "folly/container/detail/F14Table.cpp",
]


def fetch(path: str) -> bytes:
    req = urllib.request.Request(RAW.format(ref=REF, path=path), headers={"User-Agent": "Mozilla/5.0"})
    with urllib.request.urlopen(req, timeout=30) as resp:
        return resp.read()


def main() -> int:
    out = Path(sys.argv[1] if len(sys.argv) > 1 else "/tmp/folly_f14_full")
    seen: dict[str, bytes | None] = {}
    queue = list(SEEDS)
    while queue:
        path = queue.pop()
        if path in seen:
            continue
        try:
            data = fetch(path)
        except urllib.error.HTTPError as exc:
            print(f"MISS {path} {exc.code}")
            seen[path] = None
            continue
        seen[path] = data
        for inc in re.findall(r'^\s*#\s*include\s*[<"](folly/[^">]+)[">]', data.decode("utf-8", "replace"), re.M):
            if inc not in seen:
                queue.append(inc)
    ok = {k: v for k, v in seen.items() if v is not None}
    for path, data in ok.items():
        dst = out / path
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data)
    print(f"ref={REF} files={len(ok)} out={out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
