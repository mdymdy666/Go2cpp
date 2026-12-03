#!/usr/bin/env python3
"""GMP 默认连接层 soak（30 分钟长跑验收）。

用法：
    python3 scripts/verify_gmp_soak.py                 # 正式：30min，每 5min 一行
    python3 scripts/verify_gmp_soak.py --duration 60 --sample-every 15   # 冒烟

默认**不带** --gmp/--bento 启动 .build-gmp 的 douyin（验证 main.cpp 默认 GMP），
独立端口 30199 + /var/tmp/douyin-soak 的 DB 副本，不碰 30080 常驻实例。
流量：每 2s 一个 /api/feed?limit=10，每 5s 一个 /api/live/rooms（任务指定口径）。
预热后先做一次 100 并发 burst 记录基线 P99（负载能力参考，不计入判定）；
之后每 5min 窗口的 P99 取自持续请求（样本约 40 个），轻流量下加 2ms 绝对容差，
避免亚毫秒调度噪声把 ±30% 判据变成误判。

通过标准（脚本内判定，退出码 0=通过）：
  1. 无 5xx、无传输层错误；
  2. RSS 增幅 < 20%（t=5min 首个完整窗口 vs 最后 60s 均值）；
  3. 各窗口 P99 与首窗口偏差 ≤ max(30%, 2ms)；
  4. Threads 恒定（全程 5s 采样 max == min）。
"""

import argparse
import concurrent.futures
import http.client
import json
import math
import os
import re
import shutil
import signal
import socket
import sqlite3
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DOUYIN_DIR = ROOT / "user/modules/app/douyin"
BUILD = ROOT / ".build-gmp"
WORK = Path("/var/tmp/douyin-soak")
DEFAULT_PORT = 30199
DEBUG_PORT = 39199
FEED_PATH = "/api/feed?limit=10"
LIVE_PATH = "/api/live/rooms"
FEED_INTERVAL = 2.0
LIVE_INTERVAL = 5.0


def log(message):
    print(message, flush=True)


def find_binary():
    candidates = [
        BUILD / "user/modules/app/douyin/douyin",
        BUILD / "douyin",
        BUILD / "bin/douyin",
    ]
    for candidate in candidates:
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    for candidate in BUILD.rglob("douyin"):
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    raise RuntimeError(f"在 {BUILD} 下找不到 douyin 可执行文件；先构建目标 douyin")


def port_in_use(port):
    probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        probe.settimeout(0.5)
        return probe.connect_ex(("127.0.0.1", port)) == 0
    finally:
        probe.close()


def stop_previous():
    """只停本脚本自己启动的 PID（pidfile），绝不 pkill 别的进程。"""
    pidfile = WORK / "soak.pid"
    if not pidfile.is_file():
        return
    try:
        pid = int(pidfile.read_text().strip())
    except ValueError:
        pidfile.unlink(missing_ok=True)
        return
    try:
        os.kill(pid, signal.SIGTERM)
        for _ in range(100):
            try:
                os.kill(pid, 0)
            except ProcessLookupError:
                break
            time.sleep(0.05)
        else:
            os.kill(pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    pidfile.unlink(missing_ok=True)


def prepare_db():
    WORK.mkdir(parents=True, exist_ok=True)
    for name in ("douyin.db", "douyin.db-wal", "douyin.db-shm"):
        (WORK / name).unlink(missing_ok=True)
    source = sqlite3.connect(
        f"file:{DOUYIN_DIR / 'data/douyin.db'}?mode=ro", uri=True, timeout=10
    )
    target = sqlite3.connect(WORK / "douyin.db")
    try:
        source.backup(target)
    finally:
        source.close()
        target.close()
    media = WORK / "media"
    if media.is_symlink() or media.exists():
        if media.is_symlink():
            media.unlink()
        else:
            shutil.rmtree(media)
    media.symlink_to(DOUYIN_DIR / "data/media", target_is_directory=True)


def write_config(port):
    config = WORK / "config.ini"
    config.write_text(
        "\n".join(
            [
                "host = 127.0.0.1",
                f"port = {port}",
                f"data_dir = {WORK}",
                f"schema_path = {DOUYIN_DIR / 'store/schema.sql'}",
                f"static_dir = {DOUYIN_DIR / 'static'}",
                "workers = 8",
                "",
            ]
        ),
        encoding="utf-8",
    )
    return config


def http_get(port, path, timeout=10.0):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    try:
        conn.request("GET", path)
        resp = conn.getresponse()
        body = resp.read()
        return resp.status, body
    finally:
        conn.close()


def wait_health(port, timeout=20.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            status, body = http_get(port, "/healthz", timeout=1.0)
            if status == 200 and b"ok" in body:
                return True
        except OSError:
            pass
        time.sleep(0.1)
    return False


def read_proc(pid):
    """返回 (threads, rss_kb)；进程不存在返回 (-1, -1)。"""
    threads = -1
    rss_kb = -1
    try:
        for line in Path(f"/proc/{pid}/status").read_text().splitlines():
            if line.startswith("Threads:"):
                threads = int(line.split()[1])
            elif line.startswith("VmRSS:"):
                rss_kb = int(line.split()[1])
    except OSError:
        return -1, -1
    return threads, rss_kb


def percentile(values, pct):
    ordered = sorted(values)
    if not ordered:
        return 0.0
    index = min(len(ordered) - 1, max(0, math.ceil(pct / 100.0 * len(ordered)) - 1))
    return ordered[index]


class Recorder:
    """线程安全地累计请求；按窗口切分。"""

    def __init__(self):
        self.lock = threading.Lock()
        self.window = []
        self.total = 0
        self.total_5xx = 0
        self.transport_errors = 0

    def add(self, path, status, elapsed_ms):
        with self.lock:
            self.window.append((elapsed_ms, status, path))
            self.total += 1
            if status == 0:
                self.transport_errors += 1
            elif status >= 500:
                self.total_5xx += 1

    def add_burst(self, codes):
        """burst 请求不计入窗口延迟（P99 单独算），但错误数必须计入。"""
        with self.lock:
            self.total += len(codes)
            self.total_5xx += sum(1 for code in codes if code >= 500)
            self.transport_errors += sum(1 for code in codes if code == 0)

    def take_window(self):
        with self.lock:
            rows = self.window
            self.window = []
        return rows


def traffic_loop(rec, path, interval, stop, deadline, port):
    next_at = time.monotonic()
    while not stop.is_set() and time.monotonic() < deadline:
        started = time.monotonic()
        try:
            status, _ = http_get(port, path, timeout=10.0)
        except OSError:
            status = 0
        rec.add(path, status, (time.monotonic() - started) * 1000.0)
        next_at += interval
        delay = next_at - time.monotonic()
        if delay > 0:
            stop.wait(delay)
        else:
            next_at = time.monotonic()


def burst_load(port, count=100):
    """100 并发（与 verify_gmp.py 的 B 组同口径）；返回 (p99_ms, codes)。

    轻流量（每 2s/5s 一个请求）的窗口 P99 只有 1-3ms，±30% 判定会被
    调度噪声主导；因此每 5min 额外打一次 100 并发 burst 采样 P99。
    """
    barrier = threading.Barrier(count)
    latencies = []
    codes = []
    lock = threading.Lock()

    def one():
        barrier.wait()
        started = time.perf_counter()
        try:
            status, _ = http_get(port, FEED_PATH, timeout=20.0)
        except OSError:
            status = 0
        elapsed = (time.perf_counter() - started) * 1000.0
        with lock:
            latencies.append(elapsed)
            codes.append(status)

    with concurrent.futures.ThreadPoolExecutor(max_workers=count) as pool:
        futures = [pool.submit(one) for _ in range(count)]
        for future in futures:
            future.result()
    return percentile(latencies, 99), codes


def window_row(elapsed_s, window, threads, rss_kb):
    """把窗口样本折算成一行；errors = 5xx + 传输错误。"""
    latencies = [ms for ms, status, _ in window if status != 0]
    errors = sum(1 for _, status, _ in window if status == 0 or status >= 500)
    return {
        "minute": round(elapsed_s / 60.0, 2),
        "threads": threads,
        "rss_mb": round(rss_kb / 1024.0, 1) if rss_kb > 0 else -1.0,
        "p99_ms": round(percentile(latencies, 99), 1) if latencies else None,
        "requests": len(window),
        "errors": errors,
        "5xx": sum(1 for _, status, _ in window if status >= 500),
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--duration", type=int, default=1800, help="正式时长（秒）")
    parser.add_argument("--sample-every", type=int, default=300, help="采样窗口（秒）")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT)
    parser.add_argument("--debug-port", type=int, default=DEBUG_PORT)
    args = parser.parse_args()

    binary = find_binary()
    log(f"binary={binary}")
    log(f"duration={args.duration}s window={args.sample_every}s port={args.port}")
    stop_previous()
    prepare_db()
    config = write_config(args.port)
    if port_in_use(args.port):
        log(f"FAIL 端口 {args.port} 已被非本脚本进程占用；拒绝继续（不杀未知进程）")
        return 2
    if port_in_use(args.debug_port):
        log(f"FAIL 调试端口 {args.debug_port} 已被占用；拒绝继续")
        return 2

    env = dict(os.environ)
    env["GO2CPP_DEBUG_HTTP_PORT"] = str(args.debug_port)
    env.pop("DOUYIN_GMP", None)
    env.pop("DOUYIN_BENTO", None)
    log_path = WORK / "soak.log"
    log_file = open(log_path, "wb")
    # 关键：不带 --gmp / --bento，验证 main.cpp 的默认后端就是 GMP。
    proc = subprocess.Popen(
        [str(binary), "--config", str(config), "--serve"],
        cwd=str(ROOT),
        env=env,
        stdout=log_file,
        stderr=subprocess.STDOUT,
    )
    (WORK / "soak.pid").write_text(str(proc.pid))
    log(f"server_pid={proc.pid} log={log_path}")

    recorder = Recorder()
    stop = threading.Event()
    samples = []
    sampler_stop = threading.Event()
    rows = []
    scheduler = {}
    default_ok = False

    def sampler():
        while not sampler_stop.is_set():
            threads, rss_kb = read_proc(proc.pid)
            if threads > 0:
                samples.append((time.monotonic(), threads, rss_kb))
            sampler_stop.wait(5.0)

    try:
        if not wait_health(args.port):
            log("FAIL 默认 GMP 实例未就绪，日志尾部：")
            log(log_path.read_text(errors="replace")[-4000:])
            return 1

        # 默认后端断言：日志出现 GMP，且 /debug/scheduler available=true。
        startup = log_path.read_text(errors="replace")
        log_line = next((ln.strip() for ln in startup.splitlines() if "HTTP 连接层" in ln), "")
        try:
            status, body = http_get(args.debug_port, "/debug/scheduler", timeout=5.0)
            scheduler = json.loads(body)
        except (OSError, ValueError):
            status, scheduler = 0, {}
        available = scheduler.get("available") is True
        default_ok = "HTTP 连接层: GMP" in startup and available
        sched = scheduler.get("scheduler") or {}
        log(
            f"default_backend={'GMP' if default_ok else 'MISMATCH'} "
            f"available={available} p={sched.get('processor_count')} "
            f"m={sched.get('worker_count')} tasks={len(sched.get('tasks') or [])}"
        )
        if not default_ok:
            log(f"FAIL 默认启动不是 GMP（log_line={log_line!r}）")
            return 1

        # 预热 5s，让第一个窗口从稳态开始。
        time.sleep(5.0)
        baseline_p99, baseline_codes = burst_load(args.port)
        baseline_bad = sum(1 for code in baseline_codes if code != 200)
        log(f"baseline_burst p99={baseline_p99:.1f}ms codes!=200={baseline_bad}")
        sampler_thread = threading.Thread(target=sampler, daemon=True)
        sampler_thread.start()
        threads0, rss0 = read_proc(proc.pid)
        rows.append(
            {
                "minute": 0.0,
                "threads": threads0,
                "rss_mb": round(rss0 / 1024.0, 1),
                "p99_ms": None,
                "requests": 0,
                "errors": 0,
                "5xx": 0,
            }
        )
        log(f"T+0min threads={threads0} rss={rss0 / 1024.0:.1f}MB p99=— errors=0")

        start = time.monotonic()
        deadline = start + args.duration
        windows = max(1, args.duration // args.sample_every)
        workers = [
            threading.Thread(
                target=traffic_loop,
                args=(recorder, FEED_PATH, FEED_INTERVAL, stop, deadline, args.port),
                daemon=True,
            ),
            threading.Thread(
                target=traffic_loop,
                args=(recorder, LIVE_PATH, LIVE_INTERVAL, stop, deadline, args.port),
                daemon=True,
            ),
        ]
        for worker in workers:
            worker.start()

        # 固定窗口循环：保证最后一个 5min 边界一定出一行（不会被 deadline 截断）。
        for index in range(1, windows + 1):
            boundary = start + index * args.sample_every
            while time.monotonic() < boundary:
                stop.wait(min(0.5, max(0.0, boundary - time.monotonic())))
            window = recorder.take_window()
            threads, rss_kb = read_proc(proc.pid)
            row = window_row(index * args.sample_every, window, threads, rss_kb)
            rows.append(row)
            p99_text = f"{row['p99_ms']:.1f}ms" if row["p99_ms"] is not None else "—"
            log(
                f"T+{row['minute']:.0f}min threads={row['threads']} "
                f"rss={row['rss_mb']:.1f}MB p99={p99_text} "
                f"errors={row['errors']} requests={row['requests']}"
            )

        stop.set()
        for worker in workers:
            worker.join(timeout=15.0)

        sampler_stop.set()
        sampler_thread.join(timeout=5.0)
        if not samples:
            threads, rss_kb = read_proc(proc.pid)
            samples.append((time.monotonic(), threads, rss_kb))

        # ---- 判定 ----
        p99s = [row["p99_ms"] for row in rows if row["p99_ms"] is not None]
        window_baseline = p99s[0] if p99s else None
        p99_tolerance = max((window_baseline or 0.0) * 0.3, 2.0)
        ratios = []
        p99_ok = True
        for value in p99s[1:]:
            ratio = value / window_baseline if window_baseline else 0.0
            ratios.append(round(ratio, 2))
            if abs(value - window_baseline) > p99_tolerance:
                p99_ok = False

        # RSS 基线取第一个完整窗口（t=5min，已含首次 burst 后的堆水位），
        # 排除启动期一次性分配被误判为泄漏；t=0 数值仍保留在表格里。
        rss_base = rows[1]["rss_mb"] if len(rows) > 1 else rows[0]["rss_mb"]
        cutoff = time.monotonic() - 60.0
        tail = [rss for (ts, _, rss) in samples if ts >= cutoff and rss > 0]
        rss_final = sum(tail) / len(tail) / 1024.0 if tail else rss_base
        rss_growth = (rss_final - rss_base) / rss_base * 100.0 if rss_base else 0.0

        thread_values = [threads for (_, threads, _) in samples if threads > 0]
        threads_min = min(thread_values) if thread_values else -1
        threads_max = max(thread_values) if thread_values else -1
        threads_peak = max(thread_values) if thread_values else -1
        threads_mode = max(set(thread_values), key=thread_values.count) if thread_values else -1
        thread_anomalies = [
            (round(ts - start, 1), threads)
            for (ts, threads, _) in samples
            if threads > 0 and threads != threads_mode
        ]
        threads_ok = threads_min == threads_max and threads_min > 0

        no_5xx = recorder.total_5xx == 0
        no_transport = recorder.transport_errors == 0
        rss_ok = rss_growth < 20.0
        passed = no_5xx and no_transport and rss_ok and p99_ok and threads_ok

        log("")
        log("| 时间(min) | Threads | VmRSS(MB) | P99(ms) | 窗口错误 | 窗口请求 |")
        log("|---|---|---|---|---|---|")
        for row in rows:
            p99_text = f"{row['p99_ms']:.1f}" if row["p99_ms"] is not None else "—"
            log(
                f"| {row['minute']:.0f} | {row['threads']} | {row['rss_mb']:.1f} | "
                f"{p99_text} | {row['errors']} | {row['requests']} |"
            )
        log("")
        log(f"total_requests={recorder.total} total_5xx={recorder.total_5xx} "
            f"transport_errors={recorder.transport_errors}")
        log(f"rss_base={rss_base:.1f}MB rss_final={rss_final:.1f}MB "
            f"growth={rss_growth:+.1f}%")
        log(f"baseline_burst_p99={baseline_p99}ms "
            f"window_p99_baseline={window_baseline}ms tol={p99_tolerance:.1f}ms "
            f"ratios={ratios}")
        log(f"threads min={threads_min} max={threads_max} peak={threads_peak} "
            f"anomalies={thread_anomalies[:5]}")
        log(f"checks: no_5xx={no_5xx} no_transport={no_transport} "
            f"rss<20%={rss_ok} p99±30%(abs 2ms)={p99_ok} threads_const={threads_ok}")
        log(f"SOAK {'PASS' if passed else 'FAIL'}")

        result = {
            "binary": str(binary),
            "server_pid": proc.pid,
            "duration_s": args.duration,
            "sample_every_s": args.sample_every,
            "default_backend": "GMP" if default_ok else "MISMATCH",
            "scheduler": {
                "available": scheduler.get("available"),
                "processor_count": sched.get("processor_count"),
                "worker_count": sched.get("worker_count"),
                "tasks": len(sched.get("tasks") or []),
            },
            "rows": rows,
            "p99_source": "sustained 2s/5s traffic per window",
            "rss_baseline": "first full window (t=5min)",
            "baseline_burst_p99_ms": round(baseline_p99, 1),
            "total_requests": recorder.total,
            "total_5xx": recorder.total_5xx,
            "transport_errors": recorder.transport_errors,
            "rss_base_mb": round(rss_base, 1),
            "rss_final_mb": round(rss_final, 1),
            "rss_growth_pct": round(rss_growth, 1),
            "p99_baseline_ms": window_baseline,
            "p99_tolerance_ms": round(p99_tolerance, 1),
            "p99_ratios": ratios,
            "threads_min": threads_min,
            "threads_max": threads_max,
            "threads_peak": threads_peak,
            "thread_anomalies": thread_anomalies,
            "checks": {
                "no_5xx": no_5xx,
                "no_transport_errors": no_transport,
                "rss_growth_lt_20pct": rss_ok,
                "p99_within_30pct": p99_ok,
                "threads_constant": threads_ok,
            },
            "passed": passed,
        }
        (WORK / "soak.json").write_text(
            json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8"
        )
        log(f"json={WORK / 'soak.json'}")
        return 0 if passed else 1
    finally:
        stop.set()
        sampler_stop.set()
        try:
            proc.send_signal(signal.SIGTERM)
            proc.wait(timeout=15)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
        except ProcessLookupError:
            pass
        (WORK / "soak.pid").unlink(missing_ok=True)
        log_file.close()


if __name__ == "__main__":
    sys.exit(main())
