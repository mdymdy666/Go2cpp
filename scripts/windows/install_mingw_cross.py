#!/usr/bin/env python3
"""无 root 安装 MinGW-w64 交叉工具链（Windows 目标）。

为什么有这个脚本：本机没有 sudo（`sudo -n` 要求密码）也没有 Windows 编译器，
但 `apt-get download` 不需要 root——把 deb 下载到临时目录、用 `dpkg -x` 解包到
`~/mingw-root`，就能得到可用的 `x86_64-w64-mingw32-g++-posix`。
这是本项目唯一能「真正编译 `#if defined(_WIN32)` 分支」的路径（`-U__linux__` 不算）。

用法：
    python3 scripts/windows/install_mingw_cross.py            # 安装/重装
    python3 scripts/windows/install_mingw_cross.py --verify    # 只验证已有安装

产物：~/mingw-root（约 300 MB），编译时需 `--sysroot=$HOME/mingw-root`
（或用 `cmake/toolchains/mingw-w64.cmake`，它已带 sysroot）。
"""
import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

DL = Path("/tmp/mingw-dl")
ROOT = Path.home() / "mingw-root"
PKG = "g++-mingw-w64-x86-64"
COMPILER = ROOT / "usr/bin/x86_64-w64-mingw32-g++-posix"


def run(args, cwd=None, timeout=900):
    return subprocess.run(args, cwd=cwd, capture_output=True, text=True,
                          encoding="utf-8", errors="replace", timeout=timeout)


def depends():
    result = run(["apt-cache", "depends", "--recurse", "--no-recommends",
                  "--no-suggests", "--no-conflicts", "--no-breaks",
                  "--no-replaces", "--no-enhances", PKG])
    if result.returncode != 0:
        print("apt-cache depends 失败:", result.stderr[:300])
        return []
    names = set()
    for line in result.stdout.splitlines():
        match = re.match(r"^\s*\|?\s*(?:Depends|PreDepends):\s+(\S+)$", line)
        if match:
            names.add(match.group(1))
    names.add(PKG)
    return sorted(names)


def install():
    if not shutil.which("apt-get") or not shutil.which("dpkg"):
        print("FAIL: 需要 apt-get 与 dpkg")
        return 1
    DL.mkdir(parents=True, exist_ok=True)
    names = depends()
    if not names:
        return 1
    print(f"依赖 {len(names)} 个包，下载到 {DL}")
    missed = []
    for index, name in enumerate(names, 1):
        result = run(["apt-get", "download", name], cwd=str(DL), timeout=600)
        if result.returncode != 0:
            missed.append(name)
        print(f"[{index}/{len(names)}] {'OK' if result.returncode == 0 else 'MISS'} {name}")
    debs = sorted(DL.glob("*.deb"))
    if ROOT.exists():
        shutil.rmtree(ROOT)
    ROOT.mkdir(parents=True, exist_ok=True)
    for deb in debs:
        result = run(["dpkg", "-x", str(deb), str(ROOT)])
        if result.returncode != 0:
            print(f"解包失败 {deb.name}: {result.stderr[:200]}")
    if missed:
        print(f"未下载成功: {', '.join(missed)}")
    return verify()


def verify():
    if not COMPILER.exists():
        print(f"FAIL: 找不到 {COMPILER}")
        return 1
    version = run([str(COMPILER), "--version"])
    print("编译器:", version.stdout.splitlines()[0] if version.stdout else "?")
    probe = Path("/tmp/mingw-probe.cpp")
    probe.write_text(
        "#include <windows.h>\n#include <thread>\n#include <filesystem>\n#include <cstdio>\n"
        "int main() { std::thread t([]{}); t.join(); return 0; }\n", encoding="utf-8")
    out = Path("/tmp/mingw-probe.exe")
    result = run([str(COMPILER), f"--sysroot={ROOT}", "-std=c++17", "-Wall", "-Wextra",
                  "-Werror", "-o", str(out), str(probe)])
    if result.returncode != 0:
        print("FAIL 探针编译:", result.stderr[:800])
        return 1
    print(f"OK 探针 {out} ({out.stat().st_size} bytes)")
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--verify", action="store_true", help="只验证已有安装")
    args = parser.parse_args()
    return verify() if args.verify else install()


if __name__ == "__main__":
    sys.exit(main())
