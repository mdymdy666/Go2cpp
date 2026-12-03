#!/usr/bin/env python3
"""GMP HTTP 连接层验收（Stage 1 PoC）。

用法：python3 scripts/verify_gmp.py
环境：WSL2 / Linux；需要 30080 的 bento 实例作为对照（不启动、不停止它）。
本脚本只负责：备份 DB → 起独立 30199 实例（--gmp）→ 跑 A/B/C/D/E → 汇总
`checks=N failures=0`。失败时保留 /var/tmp/douyin-gmp/ 下的日志方便复查。
"""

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
WORK = Path("/var/tmp/douyin-gmp")
GMP_PORT = 30199
BASE_PORT = 30080
DEBUG_PORT = 39199

checks = 0
failures = 0
statuses = []
requests = []


def check(name, ok, detail=""):
    global checks, failures
    checks += 1
    if ok:
        print(f"PASS {name} {detail}".rstrip())
    else:
        failures += 1
        print(f"FAIL {name} {detail}".rstrip())


def http_get(port, path, headers=None, timeout=10.0):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    try:
        conn.request("GET", path, headers=headers or {})
        resp = conn.getresponse()
        body = resp.read()
        statuses.append(resp.status)
        requests.append((path, resp.status))
        return resp.status, dict(resp.getheaders()), body
    finally:
        conn.close()


def threads_of(pid):
    try:
        for line in Path(f"/proc/{pid}/status").read_text().splitlines():
            if line.startswith("Threads:"):
                return int(line.split()[1])
    except OSError:
        return -1
    return -1


def base_pid():
    """30080 的监听进程 PID（只读查询，不停止它）。"""
    try:
        out = subprocess.run(
            ["ss", "-ltnp", f"sport = :{BASE_PORT}"],
            capture_output=True,
            text=True,
            timeout=5,
        ).stdout
    except (OSError, subprocess.SubprocessError):
        return -1
    match = re.search(r"pid=(\d+)", out)
    return int(match.group(1)) if match else -1


def port_in_use(port):
    probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        probe.settimeout(0.5)
        return probe.connect_ex(("127.0.0.1", port)) == 0
    finally:
        probe.close()


def wait_health(port, timeout=15.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            status, _, body = http_get(port, "/healthz", timeout=1.0)
            if status == 200 and b"ok" in body:
                return True
        except OSError:
            pass
        time.sleep(0.1)
    return False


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


def stop_previous():
    """只停本脚本自己启动的 PID（pidfile），绝不 pkill 别的进程。"""
    pidfile = WORK / "gmp.pid"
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


def write_config():
    config = WORK / "config.ini"
    config.write_text(
        "\n".join(
            [
                "host = 127.0.0.1",
                f"port = {GMP_PORT}",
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


def start_server(binary, config):
    env = dict(os.environ)
    env["GO2CPP_DEBUG_HTTP_PORT"] = str(DEBUG_PORT)
    env.pop("DOUYIN_GMP", None)
    log_path = WORK / "gmp.log"
    log = open(log_path, "wb")
    proc = subprocess.Popen(
        [str(binary), "--config", str(config), "--serve", "--gmp"],
        cwd=str(ROOT),
        env=env,
        stdout=log,
        stderr=subprocess.STDOUT,
    )
    (WORK / "gmp.pid").write_text(str(proc.pid))
    return proc, log, log_path


def load_test(port, count=100, path="/api/feed?limit=10"):
    """count 个线程同时发请求；返回 (all_200, p99_ms, statuses)。"""
    barrier = threading.Barrier(count)
    latencies = []
    codes = []
    lock = threading.Lock()

    def one():
        barrier.wait()
        started = time.perf_counter()
        try:
            status, _, _ = http_get(port, path, timeout=20.0)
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
    latencies.sort()
    index = min(len(latencies) - 1, max(0, math.ceil(0.99 * len(latencies)) - 1))
    return all(code == 200 for code in codes), latencies[index], codes


def read_response(sock):
    buffer = b""
    while b"\r\n\r\n" not in buffer:
        chunk = sock.recv(65536)
        if not chunk:
            raise RuntimeError("连接在读头时关闭")
        buffer += chunk
    head, _, rest = buffer.partition(b"\r\n\r\n")
    lines = head.split(b"\r\n")
    status = int(lines[0].split()[1])
    length = 0
    for line in lines[1:]:
        if line.lower().startswith(b"content-length:"):
            length = int(line.split(b":", 1)[1].strip())
    while len(rest) < length:
        chunk = sock.recv(65536)
        if not chunk:
            raise RuntimeError("连接在读 body 时关闭")
        rest += chunk
    return status, rest[:length]


def open_keepalive(port, count):
    socks = []
    request = (
        b"GET /api/feed?limit=1 HTTP/1.1\r\n"
        b"Host: 127.0.0.1\r\n"
        b"Connection: keep-alive\r\n\r\n"
    )
    for _ in range(count):
        sock = socket.create_connection(("127.0.0.1", port), timeout=10.0)
        sock.sendall(request)
        status, _ = read_response(sock)
        if status != 200:
            sock.close()
            raise RuntimeError(f"keep-alive 预热请求返回 {status}")
        socks.append(sock)
    return socks


def main():
    binary = find_binary()
    print(f"binary={binary}")
    stop_previous()
    prepare_db()
    config = write_config()
    try:
        status, _, _ = http_get(BASE_PORT, "/healthz", timeout=2.0)
    except OSError:
        print(f"FAIL 对照实例 {BASE_PORT} 不可用；本脚本不负责启动它")
        return 2
    if status != 200:
        print(f"FAIL 对照实例 {BASE_PORT} /healthz 返回 {status}")
        return 2
    base = base_pid()
    if port_in_use(GMP_PORT):
        print(f"FAIL {GMP_PORT} 已被非本脚本进程占用；拒绝继续（不杀未知进程）")
        return 2

    proc = None
    log = None
    held = []
    try:
        proc, log, log_path = start_server(binary, config)
        if not wait_health(GMP_PORT):
            print("FAIL GMP 实例未就绪，日志尾部：")
            print(log_path.read_text(errors="replace")[-4000:])
            return 1
        print(f"gmp_pid={proc.pid} base_pid={base}")

        # A：三个只读端点与 30080 的结构一致（状态码 + 关键字段）。
        g_status, _, g_body = http_get(GMP_PORT, "/healthz")
        b_status, _, b_body = http_get(BASE_PORT, "/healthz")
        check(
            "A1 /healthz",
            g_status == b_status == 200 and json.loads(g_body) == json.loads(b_body),
            f"gmp={g_status} base={b_status}",
        )

        g_status, _, g_body = http_get(GMP_PORT, "/api/feed?limit=10")
        b_status, _, b_body = http_get(BASE_PORT, "/api/feed?limit=10")
        g_feed = json.loads(g_body)
        b_feed = json.loads(b_body)
        check(
            "A2 /api/feed 状态+结构",
            g_status == b_status == 200
            and set(g_feed) == set(b_feed)
            and g_feed["count"] == len(g_feed["items"])
            and g_feed["total"] == b_feed["total"],
            f"gmp={g_status} keys={len(g_feed)} total={g_feed['total']}",
        )
        check(
            "A3 /api/feed 首条 id 一致",
            bool(g_feed["items"])
            and bool(b_feed["items"])
            and g_feed["items"][0]["id"] == b_feed["items"][0]["id"],
            f"gmp={g_feed['items'][0]['id'] if g_feed['items'] else '-'}",
        )

        g_status, _, g_body = http_get(GMP_PORT, "/api/live/rooms")
        b_status, _, b_body = http_get(BASE_PORT, "/api/live/rooms")
        g_live = json.loads(g_body)
        b_live = json.loads(b_body)
        check(
            "A4 /api/live/rooms 状态+结构",
            g_status == b_status == 200
            and set(g_live) == set(b_live)
            and g_live["count"] == len(g_live["items"]),
            f"gmp={g_status} count={g_live['count']}",
        )

        # A5/A6/A7：静态 sendfile + Range、404 JSON、SSE 501。
        status, _, body = http_get(
            GMP_PORT,
            "/static/screenshots/09-login.png",
            headers={"Range": "bytes=0-99"},
        )
        check(
            "A5 静态文件 Range/sendfile",
            status == 206 and len(body) == 100,
            f"status={status} bytes={len(body)}",
        )
        status, _, body = http_get(GMP_PORT, "/api/not-exist")
        check("A6 404 JSON", status == 404 and b"not_found" in body, f"status={status}")
        status, _, body = http_get(GMP_PORT, "/api/live/123/events")
        check(
            "A7 SSE 501 标注",
            status == 501 and b"not_implemented" in body,
            f"status={status}",
        )

        # A8：同一连接 keep-alive 两个请求都 200。
        conn = http.client.HTTPConnection("127.0.0.1", GMP_PORT, timeout=10.0)
        try:
            codes = []
            for _ in range(2):
                conn.request("GET", "/api/feed?limit=1")
                resp = conn.getresponse()
                resp.read()
                codes.append(resp.status)
        finally:
            conn.close()
        check("A8 keep-alive 两次请求", codes == [200, 200], f"codes={codes}")

        # B：100 并发，P99 不超过 30080 的 1.5 倍；同时采样线程数峰值。
        base_ok, base_p99, _ = load_test(BASE_PORT)
        peak = {"gmp": 0}
        sampler_stop = threading.Event()

        def sampler():
            while not sampler_stop.is_set():
                peak["gmp"] = max(peak["gmp"], threads_of(proc.pid))
                time.sleep(0.02)

        sampler_thread = threading.Thread(target=sampler)
        sampler_thread.start()
        gmp_ok, gmp_p99, gmp_codes = load_test(GMP_PORT)
        sampler_stop.set()
        sampler_thread.join()
        peak["gmp"] = max(peak["gmp"], threads_of(proc.pid))
        check(
            "B1 100 并发全部 200",
            base_ok and gmp_ok,
            f"gmp_non200={sum(1 for c in gmp_codes if c != 200)}",
        )
        check(
            "B2 P99 ≤ 30080×1.5",
            gmp_p99 <= base_p99 * 1.5,
            f"gmp={gmp_p99:.1f}ms base={base_p99:.1f}ms ratio={gmp_p99 / max(base_p99, 0.001):.2f}",
        )

        # C：100 并发期间线程数 ≤16，且 10→100 连接基本不增长。
        check("C1 并发峰值 Threads ≤ 16", peak["gmp"] <= 16, f"peak={peak['gmp']}")
        held = open_keepalive(GMP_PORT, 10)
        threads_10 = threads_of(proc.pid)
        held.extend(open_keepalive(GMP_PORT, 90))
        time.sleep(0.3)
        threads_100 = threads_of(proc.pid)
        base_threads = threads_of(base)
        check(
            "C2 线程数不随连接线性增长",
            threads_100 - threads_10 <= 2,
            f"threads_10={threads_10} threads_100={threads_100}",
        )
        check(
            "C3 GMP 100 并发线程数上限",
            # 30080 自 2026-12-03 18:23 起本身已是 GMP（P=4），bento 对照失去意义；
            # 改为绝对上限：100 条 keep-alive 连接时线程不超过 16（M 数 + 辅助）。
            threads_100 <= 16,
            f"gmp={threads_100} base={base_threads}",
        )

        # D：/debug/scheduler 证明基座真的在跑 G（100 条 keep-alive 连接 = 100 个 parked G）。
        d_status, _, d_body = http_get(DEBUG_PORT, "/debug/scheduler")
        debug = json.loads(d_body)
        scheduler = debug.get("scheduler") or {}
        tasks = scheduler.get("tasks") or []
        runqueue = scheduler.get("runqueue") or {}
        check(
            "D1 /debug/scheduler available",
            d_status == 200 and debug.get("available") is True,
            f"status={d_status} available={debug.get('available')}",
        )
        check(
            "D2 p_count/m_count/runqueue 数字",
            scheduler.get("processor_count", 0) > 0
            and scheduler.get("worker_count", 0) > 0
            and isinstance(runqueue.get("local_total"), int)
            and isinstance(runqueue.get("global"), int),
            f"p={scheduler.get('processor_count')} m={scheduler.get('worker_count')} runqueue={runqueue}",
        )
        waiting = sum(1 for task in tasks if task.get("state") == "kWaiting")
        check(
            "D3 调度器承载 ≥50 个 parked G",
            len(tasks) >= 50 and waiting >= 50,
            f"tasks={len(tasks)} waiting={waiting}",
        )
        metrics = scheduler.get("metrics") or {}
        check(
            "D4 park/wake 指标非零",
            metrics.get("task_runs", 0) >= 100
            and metrics.get("fiber_resume_ns", 0) > 0,
            f"task_runs={metrics.get('task_runs')} resume_ns={metrics.get('fiber_resume_ns')}",
        )

        # E：全程无 5xx、无传输层错误（status=0）。
        # 唯一允许的 5xx 是本脚本主动探测的 SSE 501（Stage 1 未实现）。
        bad = sorted(
            {
                code
                for path, code in requests
                if code >= 500 and not (path == "/api/live/123/events" and code == 501)
            }
        )
        broken = sum(1 for code in statuses if code == 0)
        check("E1 无 5xx（排除被测 SSE 501）", not bad, f"5xx={bad}")
        check("E2 无传输层错误", broken == 0, f"transport_errors={broken}")

        print("\n=== 原始证据 ===")
        print(
            "scheduler JSON:",
            json.dumps(
                {
                    "available": debug.get("available"),
                    "processor_count": scheduler.get("processor_count"),
                    "worker_count": scheduler.get("worker_count"),
                    "runqueue": runqueue,
                    "tasks": len(tasks),
                    "waiting": waiting,
                    "metrics": metrics,
                },
                ensure_ascii=False,
            ),
        )
        print(
            f"threads: gmp_peak={peak['gmp']} gmp_100={threads_100} base={base_threads}"
        )
        print(f"p99: gmp={gmp_p99:.1f}ms base={base_p99:.1f}ms")
        print(f"checks={checks} failures={failures}")
        return 0 if failures == 0 else 1
    finally:
        for sock in held:
            try:
                sock.close()
            except OSError:
                pass
        if proc is not None:
            try:
                proc.send_signal(signal.SIGTERM)
                proc.wait(timeout=15)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
            except ProcessLookupError:
                pass
            (WORK / "gmp.pid").unlink(missing_ok=True)
        if log is not None:
            log.close()


if __name__ == "__main__":
    sys.exit(main())
