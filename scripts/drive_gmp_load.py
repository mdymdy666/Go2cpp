#!/usr/bin/env python3
"""GMP 演示并发驱动 —— 真实 HTTP 负载 + 真实调试探针。

只做两件事：
  1. 用线程池把真实请求打到 127.0.0.1:30200（/work、/park、/hold），
     统计「发出数 / 成功数 / 失败数」，供录制脚本与自检引用；
  2. 用 requests 读 127.0.0.1:30201/debug/*，把真实指标抽成扁平 dict。

约束：
  - 不启动、不重启、不 kill 任何服务；30200/30201 必须已在运行；
  - 不触碰 30080/39115/生产 DB；
  - 所有计数来自真实响应，错误只记前 8 条摘要，不伪造成功。

命令行用法（自检 smoke）：
  python3 scripts/drive_gmp_load.py --mode work --n 200000 --workers 100 --seconds 5
  python3 scripts/drive_gmp_load.py --mode park --ms 100 --workers 20 --seconds 3
  python3 scripts/drive_gmp_load.py --mode hold --ms 400 --contenders 3
  python3 scripts/drive_gmp_load.py --mode probe
"""

from __future__ import annotations

import argparse
import json
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from typing import Any

import requests

DEFAULT_BASE = "http://127.0.0.1:30200"
DEFAULT_DEBUG = "http://127.0.0.1:30201"


class LoadDriver:
    """持续并发打一个业务端点，线程安全地累计发出/成功/失败数。

    @param path     业务路径（含 query），例如 "/work?n=200000"。
    @param workers  并发线程数（每线程一个 requests.Session）。
    @param base     业务服务地址，默认 30200。
    @param timeout  单请求超时秒数。
    """

    def __init__(self, path: str, workers: int, base: str = DEFAULT_BASE,
                 timeout: float = 30.0) -> None:
        self.path = path
        self.workers = workers
        self.base = base
        self.timeout = timeout
        self._stop = threading.Event()
        self._lock = threading.Lock()
        self._pool: ThreadPoolExecutor | None = None
        self._futures: list[Any] = []
        self._sent = 0
        self._ok = 0
        self._fail = 0
        self._errors: list[str] = []
        self._started_at = 0.0

    def _loop(self) -> None:
        session = requests.Session()
        url = self.base + self.path
        while not self._stop.is_set():
            ok = False
            try:
                response = session.get(url, timeout=self.timeout)
                ok = 200 <= response.status_code < 300
            except Exception as exc:  # 网络错误也要计数，不能静默
                with self._lock:
                    if len(self._errors) < 8:
                        self._errors.append(repr(exc)[:160])
            with self._lock:
                self._sent += 1
                if ok:
                    self._ok += 1
                else:
                    self._fail += 1

    def start(self) -> "LoadDriver":
        """启动并发 worker（非阻塞）。"""
        self._stop.clear()
        self._started_at = time.monotonic()
        self._pool = ThreadPoolExecutor(max_workers=self.workers)
        for _ in range(self.workers):
            self._futures.append(self._pool.submit(self._loop))
        return self

    def stop(self, settle_s: float = 0.35) -> dict[str, Any]:
        """停止并发并返回快照；settle_s 用于让 in-flight 请求结算。"""
        self._stop.set()
        if self._pool is not None:
            self._pool.shutdown(wait=False)
        time.sleep(settle_s)
        return self.stats()

    def stats(self) -> dict[str, Any]:
        with self._lock:
            elapsed = max(1e-9, time.monotonic() - self._started_at)
            return {
                "path": self.path,
                "workers": self.workers,
                "sent": self._sent,
                "ok": self._ok,
                "fail": self._fail,
                "qps": round(self._ok / elapsed, 1),
                "errors": list(self._errors),
            }


def hold_once(base: str = DEFAULT_BASE, ms: int = 400, contenders: int = 3,
              timeout: float = 20.0) -> tuple[int, str]:
    """发一次 /hold（同步；调用方负责放进后台线程）。"""
    response = requests.get(f"{base}/hold?ms={ms}&contenders={contenders}",
                            timeout=timeout)
    return response.status_code, response.text


def probe_scheduler(debug: str = DEFAULT_DEBUG,
                    timeout: float = 10.0) -> dict[str, Any]:
    """读 /debug/scheduler，返回录制脚本关心的扁平字段。"""
    data = requests.get(debug + "/debug/scheduler", timeout=timeout).json()
    sched = data["scheduler"]
    tasks = sched.get("tasks") or []
    return {
        "running": sched.get("running"),
        "processor_count": sched.get("processor_count"),
        "worker_count": sched.get("worker_count"),
        "runnable_total": sched.get("runnable_total"),
        "runnable_global": sched.get("runnable_global"),
        "runqueue_local": (sched.get("runqueue") or {}).get("local_total"),
        "runqueue_global": (sched.get("runqueue") or {}).get("global"),
        "tasks": len(tasks),
        "event_seq": sched.get("seq_at_end"),
        "processor_states": [p.get("state") for p in sched.get("processors") or []],
        "processor_queued": [p.get("queued") for p in sched.get("processors") or []],
        "metrics": sched.get("metrics") or {},
        "consistent": sched.get("consistent"),
    }


def probe_events(debug: str = DEFAULT_DEBUG,
                 timeout: float = 10.0) -> dict[str, Any]:
    """读 /debug/events，抽出 totals 里的 GMP 关键计数。"""
    data = requests.get(debug + "/debug/events", timeout=timeout).json()
    ev = data["events"]
    totals = ev.get("totals") or {}
    keep = (
        "total_events", "park_total", "park_return_total", "wake_total",
        "enqueue_total", "steal_ok_total", "claim_ok_total", "claim_fail_total",
        "mutex_lock_total", "mutex_unlock_total", "g_created_total",
        "g_started_total", "g_completed_total",
    )
    out = {k: totals.get(k) for k in keep}
    out["seq_last"] = ev.get("seq_last")
    out["event_count"] = ev.get("event_count")
    return out


def probe_sync(debug: str = DEFAULT_DEBUG,
               timeout: float = 10.0) -> dict[str, Any]:
    """读 /debug/sync，返回 demo-hold 互斥锁的 held/waiters 快照。"""
    data = requests.get(debug + "/debug/sync", timeout=timeout).json()
    comp = (data.get("components") or {}).get("demo-hold") or {}
    return {
        "held": comp.get("held"),
        "locked": comp.get("locked"),
        "waiters": comp.get("waiters"),
        "fiber_waiters": comp.get("fiber_waiters"),
        "native_waiters": comp.get("native_waiters"),
        "owner_gid": comp.get("owner_gid"),
        "total_waiters": data.get("total_waiters"),
        "primitives": data.get("primitives"),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="GMP demo 并发驱动 / 调试探针")
    parser.add_argument("--mode", choices=["work", "park", "hold", "probe"],
                        required=True)
    parser.add_argument("--n", type=int, default=200000)
    parser.add_argument("--ms", type=int, default=100)
    parser.add_argument("--contenders", type=int, default=3)
    parser.add_argument("--workers", type=int, default=100)
    parser.add_argument("--seconds", type=float, default=5.0)
    parser.add_argument("--json-out", default="")
    args = parser.parse_args()

    if args.mode == "probe":
        out = {
            "scheduler": probe_scheduler(),
            "events": probe_events(),
            "sync": probe_sync(),
        }
        print(json.dumps(out, ensure_ascii=False, indent=2))
    elif args.mode == "hold":
        status, body = hold_once(ms=args.ms, contenders=args.contenders)
        print(json.dumps({"status": status, "body": body[:600]}, ensure_ascii=False))
    else:
        path = (f"/work?n={args.n}" if args.mode == "work"
                else f"/park?ms={args.ms}")
        driver = LoadDriver(path, args.workers).start()
        time.sleep(args.seconds)
        stats = driver.stop()
        print(json.dumps(stats, ensure_ascii=False, indent=2))
        if args.json_out:
            with open(args.json_out, "w", encoding="utf-8") as fh:
                json.dump(stats, fh, ensure_ascii=False, indent=2)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
