# -*- coding: utf-8 -*-
"""Windows 侧关键基准的绑核复跑器（MinGW + MSVC）。

背景：`important_docs/compiler_diff/MinGW_With_MSVC/05-PERF.md` 旧口径未绑核，
lease_p50 / fast cap64 / spsc_cap1024 的 CV 达 50–90%，被判「不可用」。
本脚本在 Windows 上复现 P0 口径：

  1. 子进程启动后、计时循环前用 psutil 设置 CPU 亲和性：单线程 bench 绑一个
     逻辑 CPU，fast_channel 1P1C 绑同一物理核的两个 SMT 线程；
  2. 每平台每个 bench 跑 5 个进程轮，开始前用整机 CPU 利用率门禁（默认
     25%）等待低负载，记录每轮利用率与退出码；
  3. 解析输出并汇总 median / CV / p50 / p99 到 summary.json + summary.md。

前置条件：
  - 已用当前 HEAD 同步出 `E:\\CodexWorkspace\\Go2Cpp-sync`，且
    `build-mingw13b/`、`build-msvc/Release/` 已构建 4 个 benchmark target；
  - D:\\mingw64-13\\mingw64\\bin\\g++.exe、VS2022 BuildTools 的 vcvars64.bat。

用法（在真树根目录）：
    python tests/bench/run_win_bench.py --build --rounds 5 \
        --benches "math relay fast"
    python tests/bench/run_win_bench.py --out tests/bench/results/win-check

注意：
  - `math_test` 退出码可能为 1（既有正确性门禁失败），基准数值仍会解析；
  - `fast_channel` 以 `reps=1` 运行：每进程 1 个样本，5 进程 = 5 样本；
  - `bench_math` 是 P0 新口径（1 轮预热 + 内部 5 轮），每进程 25 个样本；
  - `json` 基准依赖 simdjson，Windows 侧未构建，由 Linux/WSL 的
    `run_bench_suite.sh` 复跑。
"""
import argparse
import ctypes
import json
import os
import platform
import re
import statistics
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

import psutil

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

DEFAULT_SYNC = Path(os.environ.get("GO2CPP_SYNC_TREE", r"E:\CodexWorkspace\Go2Cpp-sync"))
DEFAULT_GPP = Path(os.environ.get("GO2CPP_MINGW_GPP", r"D:\mingw64-13\mingw64\bin\g++.exe"))
DEFAULT_VCVARS = Path(
    os.environ.get(
        "GO2CPP_VCVARS64",
        r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"
        r"\VC\Auxiliary\Build\vcvars64.bat",
    )
)
CPU_LIMIT = float(os.environ.get("WIN_BENCH_CPU_LIMIT", "25"))


def log(msg):
    print(f"[winbench] {msg}", flush=True)


def cpu_topology():
    """返回 [(mask, cpus)]：每个物理核的逻辑 CPU 列表；失败返回 []。"""
    try:
        kernel32 = ctypes.windll.kernel32
        length = ctypes.c_ulong(0)
        kernel32.GetLogicalProcessorInformationEx(0, None, ctypes.byref(length))
        if length.value == 0:
            return []
        buf = ctypes.create_string_buffer(length.value)
        if not kernel32.GetLogicalProcessorInformationEx(0, buf, ctypes.byref(length)):
            return []
        cores = []
        offset = 0
        while offset + 8 <= length.value:
            relationship = int.from_bytes(buf.raw[offset : offset + 4], "little")
            size = int.from_bytes(buf.raw[offset + 4 : offset + 8], "little")
            if size <= 0:
                break
            if relationship == 0:  # RelationProcessorCore
                mask = int.from_bytes(buf.raw[offset + 8 + 24 : offset + 8 + 32], "little")
                cpus = [i for i in range(64) if mask & (1 << i)]
                if cpus:
                    cores.append((mask, cpus))
            offset += size
        return cores
    except Exception as exc:  # noqa: BLE001 - 拓扑探测失败时退化为固定核
        log(f"topology probe failed: {exc}")
        return []


def pick_affinity():
    cores = cpu_topology()
    if cores:
        cores.sort(key=lambda item: item[1][0])
        # 单线程用最后一个物理核的第一个逻辑 CPU，避开 WSL/其它进程常用的低号核。
        single = [cores[-1][1][0]]
        pair = None
        for _mask, cpus in reversed(cores):
            if len(cpus) >= 2:
                pair = cpus[:2]
                break
        if pair is None:
            pair = single
        return single, pair, len(cores)
    return [8], [8, 9], 0


def cpu_util(interval=0.6):
    return psutil.cpu_percent(interval=interval)


def wait_low_load(limit=CPU_LIMIT, timeout=90):
    waited = 0
    while waited < timeout:
        util = cpu_util()
        if util <= limit:
            return util
        log(f"cpu util {util:.1f}% > {limit}%, waiting 2s")
        time.sleep(2)
        waited += 2
    return cpu_util()


def write_msvc_batch(bat_path, vcvars, include_dir, source, exe, obj_dir):
    """生成 .bat 而不是直接拼 cmd 引号：路径带空格时 cmd 的引号规则会互相冲突。"""
    bat_path.write_text(
        "@echo off\r\n"
        f'call "{vcvars}" >nul\r\n'
        "if errorlevel 1 exit /b 1\r\n"
        f'cl /nologo /utf-8 /std:c++17 /EHsc /O2 /Ob2 /DNDEBUG /I"{include_dir}" '
        f'"{source}" /Fe:"{exe}" /Fo:{obj_dir}\\\r\n'
        "exit /b %errorlevel%\r\n",
        encoding="ascii",
    )


def build_bench_math(sync, out_dir, gpp, vcvars):
    """编译 P0 版 bench_math（MinGW 需链接 exp_log.cpp；MSVC 头文件即可）。"""
    results = {}
    src = Path(__file__).resolve().parent / "bench_math.cpp"
    if not src.exists():
        log(f"bench_math source missing: {src}")
        return results
    mingw_exe = out_dir / "bench_math_mingw.exe"
    cmd = [
        str(gpp),
        "-std=c++17",
        "-O3",
        "-DNDEBUG",
        f"-I{sync / 'include'}",
        str(src),
        str(sync / "src" / "math" / "exp_log.cpp"),
        "-o",
        str(mingw_exe),
    ]
    log("build bench_math (mingw)")
    proc = subprocess.run(
        cmd, capture_output=True, text=True, encoding="utf-8", errors="replace"
    )
    if proc.returncode == 0 and mingw_exe.exists():
        results["mingw"] = mingw_exe
        log(f"  ok -> {mingw_exe}")
    else:
        log(f"  FAILED rc={proc.returncode}: {proc.stderr[-500:]}")

    msvc_exe = out_dir / "bench_math_msvc.exe"
    obj_dir = out_dir / "obj_msvc"
    obj_dir.mkdir(exist_ok=True)
    bat = out_dir / "build_math_msvc.bat"
    write_msvc_batch(bat, vcvars, sync / "include", src, msvc_exe, obj_dir)
    log("build bench_math (msvc)")
    proc = subprocess.run(
        ["cmd.exe", "/c", str(bat)],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if proc.returncode == 0 and msvc_exe.exists():
        results["msvc"] = msvc_exe
        log(f"  ok -> {msvc_exe}")
    else:
        log(f"  FAILED rc={proc.returncode}: {(proc.stdout + proc.stderr)[-800:]}")
    return results


def parse_metrics(bench, text):
    """把一份原始输出解析成 (metric, value) 列表。"""
    values = []
    if bench == "math_test":
        for match in re.finditer(
            r"\[math\]\[bench\]\s+(sqrt|exp|log)\s+\d+.*?([0-9.]+)\s*Mops/s", text
        ):
            values.append((f"bench_{match.group(1)}_mops", float(match.group(2))))
    elif bench == "math_p0":
        for match in re.finditer(
            r"\[bench_math\] round=\d+ case=(\w+) ns=([0-9.]+) mops=([0-9.]+)", text
        ):
            values.append((f"{match.group(1)}_mops", float(match.group(3))))
    elif bench == "relay":
        match = re.search(
            r"单线程 Register\+Lookup\+Unregister: \d+ 次迭代, ([0-9.]+) ns", text
        )
        if match:
            values.append(("hub_single_ns_per_iter", float(match.group(1))))
        match = re.search(r"Renew.*?([0-9.]+) ns/次", text)
        if match:
            values.append(("lease_renew_ns_per_op", float(match.group(1))))
        match = re.search(r"租约触发迟到: P50=([0-9.]+)", text)
        if match:
            values.append(("lease_lateness_p50_ms", float(match.group(1))))
    elif bench == "fast":
        for match in re.finditer(
            r"^\s+(\S+)\s+median\s+([0-9.]+)\s+min\s+([0-9.]+)\s+ns/op", text, re.M
        ):
            values.append((f"{match.group(1)}_ns_per_msg", float(match.group(2))))
    return values


def summarize(samples):
    ordered = sorted(samples)
    n = len(ordered)
    median = statistics.median(ordered)
    mean = statistics.fmean(ordered)
    stdev = statistics.pstdev(ordered) if n > 1 else 0.0
    rank = max(1, min(n, (99 * n + 99) // 100))
    return {
        "n": n,
        "median": round(median, 4),
        "mean": round(mean, 4),
        "cv_pct": round(stdev / mean * 100.0, 2) if mean > 0 else 0.0,
        "p50": round(median, 4),
        "p99": round(ordered[rank - 1], 4),
        "min": round(ordered[0], 4),
        "max": round(ordered[-1], 4),
    }


def run_one(exe, args, cpus, raw_path, sync, mingw_bin, timeout=300):
    raw_path.parent.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    if "build-mingw13b" in str(exe).lower():
        env["PATH"] = str(mingw_bin) + os.pathsep + env.get("PATH", "")
    util_before = cpu_util(0.4)
    started = time.time()
    with open(raw_path, "w", encoding="utf-8", errors="replace") as handle:
        proc = subprocess.Popen(
            [str(exe)] + args,
            stdout=handle,
            stderr=subprocess.STDOUT,
            env=env,
            cwd=str(sync),
        )
        try:
            psutil.Process(proc.pid).cpu_affinity(cpus)
        except Exception as exc:  # noqa: BLE001
            log(f"set affinity failed: {exc}")
        try:
            rc = proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            proc.kill()
            rc = -9
    elapsed = time.time() - started
    util_after = cpu_util(0.4)
    return rc, elapsed, util_before, util_after


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", action="store_true", help="先编译 P0 版 bench_math")
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--out", type=Path, default=None)
    parser.add_argument("--benches", default="math relay fast")
    parser.add_argument("--sync", type=Path, default=DEFAULT_SYNC)
    parser.add_argument("--gpp", type=Path, default=DEFAULT_GPP)
    parser.add_argument("--vcvars", type=Path, default=DEFAULT_VCVARS)
    args = parser.parse_args()

    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out_dir = args.out or (
        Path(__file__).resolve().parent / "results" / f"windows-{stamp}"
    )
    out_dir.mkdir(parents=True, exist_ok=True)
    raw_dir = out_dir / "raw"
    raw_dir.mkdir(exist_ok=True)

    mingw_dir = args.sync / "build-mingw13b"
    msvc_dir = args.sync / "build-msvc" / "Release"
    single, pair, core_count = pick_affinity()
    log(f"cpus={psutil.cpu_count(logical=True)} cores={core_count} single={single} pair={pair}")
    log(f"sync={args.sync} out={out_dir}")

    p0_bins = build_bench_math(args.sync, out_dir, args.gpp, args.vcvars) if args.build else {}

    benches = []
    selected = set(args.benches.split())
    if "math" in selected:
        benches.append(("mingw", "math_test", mingw_dir / "go2cpp_math_test.exe", [], single))
        benches.append(("msvc", "math_test", msvc_dir / "go2cpp_math_test.exe", [], single))
        if "mingw" in p0_bins:
            benches.append(("mingw", "math_p0", p0_bins["mingw"], [], single))
        if "msvc" in p0_bins:
            benches.append(("msvc", "math_p0", p0_bins["msvc"], [], single))
    if "relay" in selected:
        benches.append(("mingw", "relay", mingw_dir / "go2cpp_relay_bench.exe", [], single))
        benches.append(("msvc", "relay", msvc_dir / "go2cpp_relay_bench.exe", [], single))
    if "fast" in selected:
        benches.append(
            ("mingw", "fast", mingw_dir / "go2cpp_channel_data_plane_bench.exe", ["200000", "1"], pair)
        )
        benches.append(
            ("msvc", "fast", msvc_dir / "go2cpp_channel_data_plane_bench.exe", ["200000", "1"], pair)
        )

    metrics = {}
    failures = 0
    for platform_name, bench, exe, bench_args, cpus in benches:
        if not Path(exe).exists():
            log(f"MISSING {platform_name}/{bench}: {exe}")
            failures += 1
            continue
        log(f"=== {platform_name}/{bench} {Path(exe).name} {' '.join(bench_args)} on {cpus} ===")
        for round_index in range(1, args.rounds + 1):
            wait_low_load()
            raw_path = raw_dir / f"{platform_name}_{bench}_r{round_index}.txt"
            rc, elapsed, util_before, util_after = run_one(
                exe, bench_args, cpus, raw_path, args.sync, args.gpp.parent
            )
            text = raw_path.read_text(encoding="utf-8", errors="replace")
            parsed = parse_metrics(bench, text)
            for metric, value in parsed:
                metrics.setdefault((platform_name, metric), []).append(value)
            if not parsed:
                failures += 1
            log(
                f"  r{round_index} rc={rc} {elapsed:.1f}s util={util_before:.0f}->{util_after:.0f}% "
                f"metrics={len(parsed)}"
            )
            if rc != 0 and bench != "math_test":
                failures += 1
            time.sleep(0.5)

    rows = []
    for (platform_name, metric), samples in sorted(metrics.items()):
        rows.append({"platform": platform_name, "metric": metric, **summarize(samples)})

    environment = {
        "host": platform.node(),
        "os": platform.platform(),
        "cpus": psutil.cpu_count(logical=True),
        "physical_cores": core_count,
        "single_mask": single,
        "pair_mask": pair,
        "cpu_limit_pct": CPU_LIMIT,
        "rounds": args.rounds,
        "note": "affinity set via psutil after spawn, before timing loops; "
        "math_test rc=1 is a known correctness-gate failure, benchmark values still parsed",
    }
    summary = {"generated_at": stamp, "environment": environment, "metrics": rows}
    (out_dir / "summary.json").write_text(
        json.dumps(summary, ensure_ascii=False, indent=2), encoding="utf-8"
    )
    lines = [
        "# Windows 绑核复跑 summary",
        "",
        f"- 时间(UTC)：{stamp}",
        f"- 主机：{environment['host']} / {environment['os']}",
        f"- 逻辑 CPU：{environment['cpus']}，物理核：{environment['physical_cores']}",
        f"- 单线程绑核：{single}；fast_channel 绑核：{pair}；CPU 利用率门禁：{CPU_LIMIT}%",
        f"- 进程轮数：{args.rounds}",
        "",
        "| platform | metric | n | median | CV% | p50 | p99 |",
        "|---|---|---:|---:|---:|---:|---:|",
    ]
    for row in rows:
        lines.append(
            f"| {row['platform']} | {row['metric']} | {row['n']} | {row['median']} | "
            f"{row['cv_pct']} | {row['p50']} | {row['p99']} |"
        )
    lines += [
        "",
        "> math_test / relay 每进程 1 个样本；fast_channel 以 reps=1 运行，每进程 1 个样本。",
        "> p99 为最近秩 ceil(0.99*n)，n=5 时等于最大轮，仅作上界。",
        "",
    ]
    (out_dir / "summary.md").write_text("\n".join(lines), encoding="utf-8")
    print("\n".join(lines))
    log(f"summary: {out_dir / 'summary.json'}")
    if failures:
        log(f"WARNING: {failures} run(s) had no metrics or unexpected rc")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
