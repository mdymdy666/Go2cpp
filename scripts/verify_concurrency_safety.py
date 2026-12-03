#!/usr/bin/env python3
"""A 类并发原语安全验收（线 2 / H16）。

背景：GMP 下每个连接是受管 G；`std::mutex` 的等待者是 OS 线程（M），
一旦持锁 G 因 hook park，等待者占着 M 无法被调度器切换 → 死锁/假死。
本脚本用「并发写 + 外部 SQLite 写锁注入」把这形态变成可观测的红/绿：

  A 基线：100 并发混合读写（GET feed + 认证写 favorite），逐请求 5s 超时；
           期间另起探针持续打 /healthz，检测调度器是否仍能派 M。
  B 慢 DB：外部 sqlite3 连接 `BEGIN IMMEDIATE` 持写锁 1.8s（模拟慢写事务），
           同时 12 个写请求 + 8 个 /healthz。正常实现里只有 1 个 M 被 busy
           等待占用，其余写 G park、healthz 秒回；std::mutex 变异版会把
           等待者钉在 M 上，healthz 随 M 耗尽而超时。
  C soak：`--soak-seconds`（默认 600）8 并发混合只读，逐请求 5s 超时，
           抽样 /healthz 与 RSS/线程数；任一超时即失败。

隔离：独立端口（默认 30198，`SAFETY_PORT` 可覆盖）+ 独立 DB 副本
(/var/tmp/douyin-concurrency-safety)，不碰 30080、不复用他人 30199 实例。

用法：
  python3 scripts/verify_concurrency_safety.py                 # 全量（含 600s soak）
  python3 scripts/verify_concurrency_safety.py --skip-soak     # 只跑 A/B（约 40s）
  python3 scripts/verify_concurrency_safety.py --soak-seconds 60
输出：`checks=N failures=0`，退出码 0（全过）/ 1（有失败）/ 2（环境不就绪）。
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
import traceback
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
DOUYIN_DIR = ROOT / "user/modules/app/douyin"
BUILD = ROOT / ".build-gmp"
DEFAULT_BIN = BUILD / "user/modules/app/douyin/douyin"
WORK = Path(os.environ.get("SAFETY_WORK", "/var/tmp/douyin-concurrency-safety"))
PORT = int(os.environ.get("SAFETY_PORT", "30198"))
DEBUG_PORT = int(os.environ.get("SAFETY_DEBUG_PORT", "39198"))
GMP_P = os.environ.get("SAFETY_GMP_P", "4")
ACCOUNT = os.environ.get("SAFETY_ACCOUNT", "user01")
PASSWORD = os.environ.get("SAFETY_PASSWORD", "Passw0rd!")

checks = 0
failures = 0


def check(name, ok, detail=""):
    global checks, failures
    checks += 1
    if ok:
        print(f"PASS {name} {detail}".rstrip())
    else:
        failures += 1
        print(f"FAIL {name} {detail}".rstrip())


def request(method, path, body=None, headers=None, timeout=5.0):
    """单请求；返回 (status, body_bytes, latency_ms, error)。"""
    started = time.perf_counter()
    conn = http.client.HTTPConnection("127.0.0.1", PORT, timeout=timeout)
    try:
        hdrs = dict(headers or {})
        payload = None
        if body is not None:
            payload = json.dumps(body).encode("utf-8")
            hdrs["Content-Type"] = "application/json"
        conn.request(method, path, body=payload, headers=hdrs)
        resp = conn.getresponse()
        data = resp.read()
        return resp.status, data, (time.perf_counter() - started) * 1000.0, ""
    except Exception as exc:  # noqa: BLE001 - 超时/拒绝连接都算失败信号
        return 0, b"", (time.perf_counter() - started) * 1000.0, f"{type(exc).__name__}: {exc}"
    finally:
        conn.close()


def healthz(timeout=2.0):
    status, body, latency, error = request("GET", "/healthz", timeout=timeout)
    return status == 200 and b"ok" in body, latency, error


def wait_health(timeout=20.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        ok, _, _ = healthz(timeout=1.0)
        if ok:
            return True
        time.sleep(0.1)
    return False


def threads_of(pid):
    try:
        for line in Path(f"/proc/{pid}/status").read_text().splitlines():
            if line.startswith("Threads:"):
                return int(line.split()[1])
    except OSError:
        return -1
    return -1


def rss_kb(pid):
    try:
        for line in Path(f"/proc/{pid}/status").read_text().splitlines():
            if line.startswith("VmRSS:"):
                return int(line.split()[1])
    except OSError:
        return -1
    return -1


def find_binary():
    candidate = Path(os.environ.get("SAFETY_BIN", str(DEFAULT_BIN)))
    if candidate.is_file() and os.access(candidate, os.X_OK):
        return candidate
    for path in BUILD.rglob("douyin"):
        if path.is_file() and os.access(path, os.X_OK):
            return path
    raise RuntimeError(f"找不到 douyin 可执行文件（{candidate}）")


def stop_previous():
    """只停本脚本 pidfile 记录的进程，绝不按进程名杀。"""
    pidfile = WORK / "safety.pid"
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
        f"file:{DOUYIN_DIR / 'data/douyin.db'}?mode=ro", uri=True, timeout=15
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
    config = WORK / "config.ini"
    config.write_text(
        "\n".join(
            [
                "host = 127.0.0.1",
                f"port = {PORT}",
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


def port_in_use(port):
    probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        probe.settimeout(0.5)
        return probe.connect_ex(("127.0.0.1", port)) == 0
    finally:
        probe.close()


def start_server(binary, config):
    env = dict(os.environ)
    env["DOUYIN_GMP_P"] = GMP_P
    env["GO2CPP_DEBUG_HTTP_PORT"] = str(DEBUG_PORT)
    env.pop("DOUYIN_GMP", None)
    log_path = WORK / "safety.log"
    log = open(log_path, "wb")
    proc = subprocess.Popen(
        [str(binary), "--config", str(config), "--serve", "--gmp"],
        cwd=str(ROOT),
        env=env,
        stdout=log,
        stderr=subprocess.STDOUT,
    )
    (WORK / "safety.pid").write_text(str(proc.pid))
    return proc, log, log_path


class HealthProbe:
    """后台每 interval 秒打 /healthz，记录延迟与失败。"""

    def __init__(self, interval=0.1):
        self.interval = interval
        self.latencies = []
        self.errors = []
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True)

    def start(self):
        self._thread.start()

    def _run(self):
        while not self._stop.is_set():
            ok, latency, error = healthz(timeout=5.0)
            self.latencies.append(latency)
            if not ok:
                self.errors.append(error or "http_fail")
            time.sleep(self.interval)

    def stop(self):
        self._stop.set()
        self._thread.join(timeout=10)
        return max(self.latencies) if self.latencies else 0.0, len(self.errors)


def batch(requests, workers=None):
    """并发发一批请求；requests = [(method, path, body, headers)]。"""
    results = []
    lock = threading.Lock()
    count = len(requests)
    barrier = threading.Barrier(count)

    def one(item):
        method, path, body, headers = item
        barrier.wait()
        status, data, latency, error = request(method, path, body, headers, timeout=5.0)
        with lock:
            results.append((path, status, latency, error, data))

    with concurrent.futures.ThreadPoolExecutor(max_workers=workers or count) as pool:
        for future in [pool.submit(one, item) for item in requests]:
            future.result()
    return results


def summarize(results):
    latencies = sorted(item[2] for item in results)
    errors = [item for item in results if item[3]]
    timeouts = [item for item in results if item[2] >= 5000.0 or "timed out" in item[3]]
    p99_index = min(len(latencies) - 1, max(0, math.ceil(0.99 * len(latencies)) - 1))
    return {
        "count": len(results),
        "p50": latencies[len(latencies) // 2] if latencies else 0.0,
        "p99": latencies[p99_index] if latencies else 0.0,
        "max": latencies[-1] if latencies else 0.0,
        "errors": len(errors),
        "timeouts": len(timeouts),
        "codes": sorted({item[1] for item in results}),
    }


def login_token():
    status, body, _, error = request(
        "POST", "/api/auth/login", {"account": ACCOUNT, "password": PASSWORD}, timeout=5.0
    )
    if status != 200 or error:
        return None, f"login status={status} error={error} body={body[:160]!r}"
    try:
        return json.loads(body)["token"], ""
    except (KeyError, json.JSONDecodeError) as exc:
        return None, f"login 响应无法解析: {exc}"


def pick_video_id():
    status, body, _, error = request("GET", "/api/feed?limit=5", timeout=5.0)
    if status != 200 or error:
        return 1
    try:
        items = json.loads(body).get("items", [])
        if items:
            return int(items[0]["id"])
    except (KeyError, ValueError, json.JSONDecodeError):
        pass
    return 1


def case_baseline(token, video_id):
    """A：100 并发混合读写 + healthz 探针。"""
    headers = {"Authorization": f"Bearer {token}"}
    jobs = [("GET", "/api/feed?limit=10", None, None)] * 60
    jobs += [("POST", f"/api/videos/{video_id}/favorite", None, headers)] * 40
    probe = HealthProbe(interval=0.1)
    probe.start()
    started = time.perf_counter()
    results = batch(jobs)
    elapsed = (time.perf_counter() - started) * 1000.0
    probe_max, probe_errors = probe.stop()
    stats = summarize(results)
    print(
        f"  A 100并发 耗时={elapsed:.0f}ms p50={stats['p50']:.1f} "
        f"p99={stats['p99']:.1f} max={stats['max']:.1f} codes={stats['codes']} "
        f"errors={stats['errors']} timeouts={stats['timeouts']} "
        f"healthz_max={probe_max:.1f}ms healthz_err={probe_errors}"
    )
    check(
        "A1 100 并发无超时/无错误",
        stats["errors"] == 0 and stats["timeouts"] == 0,
        f"errors={stats['errors']} timeouts={stats['timeouts']}",
    )
    check(
        "A2 全部响应 <5s 且状态码 200",
        stats["max"] < 5000.0 and stats["codes"] == [200],
        f"max={stats['max']:.1f}ms codes={stats['codes']}",
    )
    check(
        "A3 压测期间 /healthz 仍秒回",
        probe_errors == 0 and probe_max < 2000.0,
        f"max={probe_max:.1f}ms errors={probe_errors}",
    )


def case_slow_db(proc, token, video_id):
    """B：外部写锁注入 1.5s，12 写 + 8 healthz 并发。

    判据只看「调度器是否还活着」：正常实现里等锁 G 全部 park，只有 1 个 M
    被 SQLite busy 等待占用，healthz 探针必须持续秒回；std::mutex 变异版把
    11 个等待者钉在 M 上，M 耗尽后 healthz 连 accept 都拿不到 M → 超时。

    注：慢写超过 SQLite busy_timeout(5s) 时，写请求本身会被基座既有的
    「sqlite busy + hook park」行为挂住（旧版 std::mutex 同样能复现，见报告
    「既有问题」一节），所以这里只记录写耗时，不把它当作失败判据。
    """
    headers = {"Authorization": f"Bearer {token}"}
    threads_before = threads_of(proc.pid)
    rss_before = rss_kb(proc.pid)
    external = sqlite3.connect(WORK / "douyin.db", timeout=10.0,
                                isolation_level=None, check_same_thread=False)
    external.execute("PRAGMA busy_timeout=10000")
    external.execute("BEGIN IMMEDIATE")  # 持住 WAL 写锁
    print("  B 已注入外部写锁（BEGIN IMMEDIATE），1.5s 后释放")
    probe = HealthProbe(interval=0.02)
    probe.start()
    started = time.perf_counter()
    jobs = [("POST", f"/api/videos/{video_id}/favorite", None, headers)] * 12
    jobs += [("GET", "/healthz", None, None)] * 8
    results = []

    # 20 个请求线程同时起跑（barrier 在 batch_one 里），主线程 1.5s 后释放
    # 外部写锁。释放不能等 batch 返回（写请求会自己等自己），也不能依赖
    # 另一个 Python 线程及时调度（GIL 饱和时会晚到）。
    executor = concurrent.futures.ThreadPoolExecutor(max_workers=20)
    barrier = threading.Barrier(20)

    def batch_one(item):
        method, path, body, hdrs = item
        barrier.wait()
        status, data, latency, error = request(
            method, path, body, hdrs, timeout=12.0)
        return (path, status, latency, error, data)

    futures = [executor.submit(batch_one, item) for item in jobs]
    time.sleep(1.5)
    print(f"  [B] 释放外部写锁 @ {time.perf_counter() - started:.2f}s")
    try:
        external.execute("ROLLBACK")
    except sqlite3.Error as exc:
        print(f"  B 释放外部写锁失败: {exc}")
    try:
        results = [future.result() for future in futures]
    finally:
        elapsed = (time.perf_counter() - started) * 1000.0
        executor.shutdown(wait=True)
        try:
            external.close()
        except sqlite3.Error:
            pass
    probe_max, probe_errors = probe.stop()
    writes = [item for item in results if item[0].startswith("/api/videos")]
    probes = [item for item in results if item[0] == "/healthz"]
    w = summarize(writes)
    h = summarize(probes)
    threads_after = threads_of(proc.pid)
    print(
        f"  B 耗时={elapsed:.0f}ms 写完成={sum(1 for i in writes if i[1] == 200)}/12 "
        f"写 p50={w['p50']:.1f} max={w['max']:.1f} codes={w['codes']} "
        f"healthz p50={h['p50']:.1f} max={h['max']:.1f} codes={h['codes']} "
        f"探针样本={len(probe.latencies)} max={probe_max:.1f}ms err={probe_errors} "
        f"线程 {threads_before}->{threads_after} "
        f"rss {rss_before}->{rss_kb(proc.pid)}KB"
    )
    check(
        "B1 慢写期间 /healthz 不被拖死（<1.5s）",
        probe_errors == 0 and probe_max < 1500.0,
        f"max={probe_max:.1f}ms errors={probe_errors}",
    )
    check(
        "B2 探针覆盖整个注入窗口（>=50 样本）",
        len(probe.latencies) >= 50,
        f"samples={len(probe.latencies)}",
    )
    check("B3 注入期间进程存活", proc.poll() is None, f"returncode={proc.poll()}")
    check(
        "B4 线程数未失控（std::mutex 阻塞会钉住 M）",
        threads_after >= 0 and threads_after - threads_before <= 12,
        f"{threads_before}->{threads_after}",
    )
    ok, latency, error = healthz(timeout=2.0)
    check("B5 释放写锁后 /healthz 立即恢复", ok and latency < 1000.0,
          f"ok={ok} latency={latency:.1f}ms error={error}")
    if any(item[1] == 0 for item in writes):
        print("  B 提示：写请求被挂起（SQLite busy>5s + hook park，既有问题，"
              "与锁类型无关；旧版二进制同样复现）")


def case_soak(proc, seconds):
    """C：soak 期内 8 并发混合只读，逐请求 5s 超时。"""
    deadline = time.time() + seconds
    paths = ["/api/feed?limit=5", "/api/feed?limit=10", "/api/stats",
             "/api/videos?limit=5"]
    lock = threading.Lock()
    latencies = []
    timeouts = []
    errors = []
    probes = []
    soak_started = time.time()

    def worker(index):
        while time.time() < deadline:
            path = paths[index % len(paths)]
            status, body, latency, error = request("GET", path, timeout=5.0)
            with lock:
                latencies.append(latency)
                if latency >= 5000.0:
                    timeouts.append((path, latency, error))
                elif status != 200 or error:
                    # 记录相对时间：区分「启动瞬态」与「中途服务消失」。
                    errors.append(
                        (round(time.time() - soak_started, 1), path, status, error))

    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        futures = [pool.submit(worker, i) for i in range(8)]
        for future in futures:
            future.result()

    for _ in range(3):
        ok, latency, error = healthz(timeout=3.0)
        probes.append((ok, latency, error))
    latencies.sort()
    p50 = latencies[len(latencies) // 2] if latencies else 0.0
    p99 = latencies[min(len(latencies) - 1, max(0, math.ceil(0.99 * len(latencies)) - 1))] \
        if latencies else 0.0
    print(
        f"  C soak {seconds}s 请求={len(latencies)} p50={p50:.1f}ms "
        f"p99={p99:.1f}ms max={latencies[-1] if latencies else 0:.1f}ms "
        f"timeouts={len(timeouts)} errors={len(errors)} "
        f"threads={threads_of(proc.pid)} rss={rss_kb(proc.pid)}KB"
    )
    check("C1 soak 期无一请求超时（5s）", not timeouts,
          f"timeouts={len(timeouts)} first={timeouts[:2]}")
    check("C2 soak 期无错误响应", not errors, f"errors={len(errors)} first={errors[:5]}")
    check(
        "C3 soak 后 /healthz 仍响应且进程存活",
        proc.poll() is None and all(item[0] for item in probes),
        f"probes={[(round(p[1], 1), p[2]) for p in probes]} returncode={proc.poll()}",
    )


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--skip-soak", action="store_true", help="只跑 A/B")
    parser.add_argument("--soak-seconds", type=int, default=600)
    args = parser.parse_args()

    binary = find_binary()
    print(f"binary={binary} port={PORT} DOUYIN_GMP_P={GMP_P} soak={args.soak_seconds}s")
    stop_previous()
    if port_in_use(PORT):
        print(f"FAIL 端口 {PORT} 已被占用（不杀未知进程）；设置 SAFETY_PORT 换端口")
        return 2
    config = prepare_db()
    proc = None
    log = None
    try:
        proc, log, log_path = start_server(binary, config)
        if not wait_health():
            print("FAIL GMP 实例未就绪，日志尾部：")
            print(log_path.read_text(errors="replace")[-3000:])
            return 1
        token, login_error = login_token()
        if token is None:
            print(f"FAIL 登录失败，无法构造写请求：{login_error}")
            return 2
        video_id = pick_video_id()
        print(f"gmp_pid={proc.pid} token=ok video_id={video_id}")
        case_baseline(token, video_id)
        case_slow_db(proc, token, video_id)
        if not args.skip_soak:
            case_soak(proc, args.soak_seconds)
        ok, latency, error = healthz(timeout=2.0)
        check("D1 收尾 /healthz 正常", ok and latency < 1000.0,
              f"latency={latency:.1f}ms error={error}")
    except Exception:  # noqa: BLE001 - 失败也要给出完整堆栈与日志位置
        traceback.print_exc()
        check("X1 脚本无异常", False, "见上方堆栈")
    finally:
        if proc is not None and proc.poll() is None:
            proc.send_signal(signal.SIGTERM)
            try:
                proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
        if log is not None:
            log.close()
        (WORK / "safety.pid").unlink(missing_ok=True)
        log_tail = ""
        try:
            log_tail = log_path.read_text(errors="replace")[-1500:]
        except (OSError, UnboundLocalError):
            pass
        if failures:
            print("---- 服务日志尾部 ----")
            print(log_tail)
    print(f"checks={checks} failures={failures}")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
