# -*- coding: utf-8 -*-
"""抖音稳定性采样 + 延迟基准（H51，只读，不修改产品代码）。

采样（默认每 10s 一次）：/proc/<pid>/status 的 VmRSS、Threads、/proc/<pid>/fd 数量、
GET /healthz 延迟；同时在每个采样间隔内跑固定次数的 /api/feed 与 /api/videos/:id，
统计 P50/P99/错误率。采样结束后按「RSS 增长 > 20% 或 fd 增长 > 50% = 泄漏」断言。

用法：
  # 5 分钟采样 + 各 200 次请求（生产 30080）
  python3 scripts/verify_stability.py --base http://127.0.0.1:30080 \
      --pid 69848 --duration 300 --interval 10 --bench-feed 200 --bench-videos 200 --assert

  # 找到监听端口的 pid（需要 ss）
  python3 scripts/verify_stability.py --base http://127.0.0.1:30080 --pid auto --duration 60

阈值（变异点）：RSS_GROWTH_LIMIT / FD_GROWTH_LIMIT 与 healthz 错误率上限。
"""
import argparse
import json
import os
import random
import re
import sqlite3
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

RSS_GROWTH_LIMIT = 0.20   # 20%
FD_GROWTH_LIMIT = 0.50    # 50%
HEALTH_ERR_LIMIT = 0.01   # 1%
CONSISTENCY_LIMIT = 0     # 允许的三端/DB 计数不一致条数（0 = 必须完全一致）


def now_ms() -> float:
    return time.perf_counter() * 1000.0


def http_get(url: str, timeout: float = 5.0):
    started = now_ms()
    req = urllib.request.Request(url, headers={"User-Agent": "h51-stability/1"})
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        body = resp.read()
        code = resp.status
    return code, body, now_ms() - started


def read_proc(pid: int):
    status = Path("/proc/%d/status" % pid).read_text(encoding="utf-8")
    rss_kb = int(re.search(r"^VmRSS:\s+(\d+)", status, re.M).group(1))
    threads = int(re.search(r"^Threads:\s+(\d+)", status, re.M).group(1))
    fds = len(os.listdir("/proc/%d/fd" % pid))
    return {"rss_mb": rss_kb / 1024.0, "threads": threads, "fds": fds}


def resolve_pid(base: str) -> int:
    port = int(re.search(r":(\d+)", base).group(1))
    out = subprocess.run(["ss", "-ltnp"], capture_output=True, text=True).stdout
    for line in out.splitlines():
        if ":%d " % port in line:
            m = re.search(r"pid=(\d+)", line)
            if m:
                return int(m.group(1))
    raise SystemExit("[h51] 无法从 ss 解析端口 %d 的 pid" % port)


def pct(values, q: float) -> float:
    if not values:
        return float("nan")
    ordered = sorted(values)
    idx = min(int(round(q * (len(ordered) - 1))), len(ordered) - 1)
    return ordered[idx]


def stats(values):
    if not values:
        return {"n": 0, "min": 0, "max": 0, "mean": 0, "p50": 0, "p99": 0}
    return {
        "n": len(values),
        "min": round(min(values), 3),
        "max": round(max(values), 3),
        "mean": round(sum(values) / len(values), 3),
        "p50": round(pct(values, 0.50), 3),
        "p99": round(pct(values, 0.99), 3),
    }


class Bench:
    def __init__(self, base: str, seed: int = 51):
        self.base = base.rstrip("/")
        self.feed_lat = []
        self.video_lat = []
        self.feed_err = 0
        self.video_err = 0
        self.ids = []
        self.rng = random.Random(seed)
        self.bench_feed = 0
        self.bench_videos = 0

    def pick_ids(self):
        if self.ids:
            return
        code, body, _ = http_get(self.base + "/api/feed?limit=20", timeout=10)
        if code == 200:
            data = json.loads(body)
            self.ids = [int(item["id"]) for item in data.get("items", [])]
        if not self.ids:
            self.ids = [170]

    def one_feed(self):
        try:
            code, _, ms = http_get(self.base + "/api/feed?limit=10", timeout=10)
            self.feed_lat.append(ms)
            if code != 200:
                self.feed_err += 1
        except Exception:
            self.feed_err += 1

    def one_video(self):
        self.pick_ids()
        vid = self.rng.choice(self.ids)
        try:
            code, _, ms = http_get(self.base + "/api/videos/%d" % vid, timeout=10)
            self.video_lat.append(ms)
            if code != 200:
                self.video_err += 1
        except Exception:
            self.video_err += 1

    def tick(self, feed_n: int, video_n: int):
        for _ in range(feed_n):
            if self.bench_feed <= 0:
                break
            self.bench_feed -= 1
            self.one_feed()
        for _ in range(video_n):
            if self.bench_videos <= 0:
                break
            self.bench_videos -= 1
            self.one_video()

    def summary(self):
        out = {}
        out["feed"] = stats(self.feed_lat)
        out["feed"]["errors"] = self.feed_err
        out["feed"]["error_rate"] = round(self.feed_err / max(len(self.feed_lat), 1), 4)
        out["videos"] = stats(self.video_lat)
        out["videos"]["errors"] = self.video_err
        out["videos"]["error_rate"] = round(self.video_err / max(len(self.video_lat), 1), 4)
        return out


def fetch_json(url: str):
    code, body, _ = http_get(url, timeout=15)
    return code, (json.loads(body) if body else None)


def run_consistency(base: str, db_path: str, sample_n: int = 10, seed: int = 51) -> int:
    """随机 N 个视频：/api/videos/:id 与 /api/feed、/api/users/:id/videos 的

    like_count/comment_count/play_count 是否一致；并对比 DB 冗余计数与明细表行数。
    另跑 integrity_check / foreign_key_check。
    """
    base = base.rstrip("/")
    fields = ("like_count", "comment_count", "play_count")
    print("[h51] consistency base=%s db=%s sample=%d" % (base, db_path, sample_n), flush=True)

    conn = sqlite3.connect("file:%s?mode=ro" % db_path, uri=True, timeout=10)
    integrity = conn.execute("PRAGMA integrity_check").fetchone()[0]
    fk = conn.execute("PRAGMA foreign_key_check").fetchall()
    rows = conn.execute(
        "SELECT id, author_id, like_count, comment_count, play_count FROM videos "
        "WHERE status='published' AND COALESCE(taken_down,0)=0").fetchall()
    conn.close()
    print("[h51] integrity=%s foreign_key_violations=%d published=%d" %
          (integrity, len(fk), len(rows)), flush=True)

    code, feed = fetch_json(base + "/api/feed?limit=300")
    feed_items = []
    if code == 200 and feed:
        feed_items = [it for it in feed.get("items", []) if it.get("id")]
    print("[h51] feed_status=%s feed_items=%d" % (code, len(feed_items)), flush=True)

    rng = random.Random(seed)
    pool = feed_items if len(feed_items) >= sample_n else [
        {"id": r[0], "author_id": r[1]} for r in rows]
    picked = rng.sample(pool, min(sample_n, len(pool)))

    user_cache = {}
    feed_map = {int(v["id"]): v for v in feed_items}
    mismatches = []
    db_mismatches = []
    checked = 0
    for item in picked:
        vid = int(item["id"]) if isinstance(item, dict) else int(item[0])
        code, api = fetch_json(base + "/api/videos/%d" % vid)
        if code != 200 or not api:
            print("[h51] video=%d FAIL api_status=%s" % (vid, code), flush=True)
            mismatches.append({"id": vid, "reason": "api_status_%s" % code})
            continue
        author_id = int(api.get("author_id") or
                        (item.get("author_id") if isinstance(item, dict) else item[1]) or 0)
        if author_id not in user_cache:
            ucode, ulist = fetch_json(base + "/api/users/%d/videos?limit=500" % author_id)
            user_cache[author_id] = {int(v["id"]): v for v in (ulist or {}).get("items", [])}
        user_map = user_cache[author_id]

        sources = {"api": api}
        if vid in feed_map:
            sources["feed"] = feed_map[vid]
        if vid in user_map:
            sources["user"] = user_map[vid]
        db_row = None
        for r in rows:
            if r[0] == vid:
                db_row = {"like_count": r[2], "comment_count": r[3], "play_count": r[4]}
                break
        if db_row:
            sources["db"] = db_row

        checked += 1
        views = {name: tuple(src.get(f) for f in fields) for name, src in sources.items()}
        distinct = set(views.values())
        status = "MATCH" if len(distinct) == 1 else "MISMATCH"
        print("[h51] id=%-4d %-8s %s" % (vid, status, " ".join(
            "%s=%s" % (name, views[name]) for name in ("api", "feed", "user", "db")
            if name in views)), flush=True)
        if len(distinct) != 1:
            mismatches.append({"id": vid, "views": views})

        # DB 冗余计数 vs 明细行数（真漂移指标）
        conn = sqlite3.connect("file:%s?mode=ro" % db_path, uri=True, timeout=10)
        actual_like = conn.execute(
            "SELECT COUNT(*) FROM likes WHERE video_id=?", (vid,)).fetchone()[0]
        actual_comment = conn.execute(
            "SELECT COUNT(*) FROM comments WHERE video_id=?", (vid,)).fetchone()[0]
        conn.close()
        if (api.get("like_count"), api.get("comment_count")) != (actual_like, actual_comment):
            db_mismatches.append({
                "id": vid, "api_like": api.get("like_count"), "rows_like": actual_like,
                "api_comment": api.get("comment_count"), "rows_comment": actual_comment})
            print("[h51] id=%d DB-DRIFT api_like=%s rows_like=%s api_comment=%s rows_comment=%s" %
                  (vid, api.get("like_count"), actual_like,
                   api.get("comment_count"), actual_comment), flush=True)

    print("[h51] consistency checked=%d api_mismatches=%d db_drift=%d integrity=%s fk=%d" %
          (checked, len(mismatches), len(db_mismatches), integrity, len(fk)), flush=True)
    bad = len(mismatches) + len(db_mismatches) + (0 if integrity == "ok" else 1) + len(fk)
    if bad > CONSISTENCY_LIMIT:
        print("[h51] FAIL consistency bad=%d (limit=%d)" % (bad, CONSISTENCY_LIMIT), flush=True)
        return 1
    print("[h51] PASS consistency", flush=True)
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", default="http://127.0.0.1:30080")
    ap.add_argument("--pid", default="auto")
    ap.add_argument("--duration", type=int, default=300)
    ap.add_argument("--interval", type=int, default=10)
    ap.add_argument("--bench-feed", type=int, default=200)
    ap.add_argument("--bench-videos", type=int, default=200)
    ap.add_argument("--assert-leak", action="store_true", dest="do_assert")
    ap.add_argument("--json-out", default="")
    ap.add_argument("--consistency", action="store_true", help="只跑三端/DB 数据一致性检查")
    ap.add_argument("--db", default="", help="SQLite 路径（默认模块 data/douyin.db）")
    ap.add_argument("--sample-n", type=int, default=10)
    ap.add_argument("--warmup", type=int, default=0,
                    help="跳过前 N 秒样本（剔除进程冷启动预热），默认 0")
    args = ap.parse_args()

    if args.consistency:
        db_path = args.db or str(
            Path(__file__).resolve().parents[1] / "data" / "douyin.db")
        return run_consistency(args.base, db_path, args.sample_n)

    base = args.base.rstrip("/")
    pid = resolve_pid(base) if args.pid == "auto" else int(args.pid)
    if args.warmup >= args.duration:
        print("[h51] warmup(%ds) 必须小于 duration(%ds)" % (args.warmup, args.duration))
        return 3
    print("[h51] base=%s pid=%d duration=%ss interval=%ss warmup=%ss" %
          (base, pid, args.duration, args.interval, args.warmup), flush=True)

    bench = Bench(base)
    bench.bench_feed = args.bench_feed
    bench.bench_videos = args.bench_videos

    samples = []
    all_samples = []
    health_lat = []
    health_fail = 0
    ticks = max(1, args.duration // max(args.interval, 1))
    per_tick_feed = (args.bench_feed + ticks - 1) // ticks
    per_tick_video = (args.bench_videos + ticks - 1) // ticks

    started = time.time()
    for tick in range(ticks):
        # 进程可能被外部重启：先确认存活，消失则立即报告（这是重要事实，不吞掉）。
        if not os.path.isdir("/proc/%d" % pid):
            print("[h51] FAIL 进程 %d 在采样期间消失（疑似被重启），已采集 %d 个样本" %
                  (pid, len(samples)), flush=True)
            return 2
        stats_now = read_proc(pid)
        try:
            code, _, ms = http_get(base + "/healthz", timeout=5)
            health_lat.append(ms)
            if code != 200:
                health_fail += 1
        except Exception:
            health_fail += 1
        all_samples.append({"t": round(time.time() - started, 1), **stats_now})
        if tick * args.interval >= args.warmup:
            samples.append(all_samples[-1])
        if tick < ticks - 1:
            bench.tick(per_tick_feed, per_tick_video)
            remain = (started + (tick + 1) * args.interval) - time.time()
            if remain > 0:
                time.sleep(remain)

    if not samples:
        print("[h51] WARN warmup 后无样本，回退到全程 %d 个样本" % len(all_samples), flush=True)
        samples = all_samples
    summary = {
        "base": base,
        "pid": pid,
        "duration_s": round(time.time() - started, 1),
        "samples": len(samples),
        "rss_mb": stats([s["rss_mb"] for s in samples]),
        "threads": stats([s["threads"] for s in samples]),
        "fds": stats([s["fds"] for s in samples]),
        "healthz": {"ok": len(health_lat) - health_fail, "fail": health_fail, **stats(health_lat)},
        "bench": bench.summary(),
        "first": samples[0],
        "last": samples[-1],
    }
    rss_growth = (samples[-1]["rss_mb"] - samples[0]["rss_mb"]) / max(samples[0]["rss_mb"], 1e-9)
    fd_growth = (samples[-1]["fds"] - samples[0]["fds"]) / max(samples[0]["fds"], 1)
    summary["rss_growth_pct"] = round(rss_growth * 100.0, 2)
    summary["fd_growth_pct"] = round(fd_growth * 100.0, 2)
    health_err_rate = health_fail / max(len(health_lat), 1)
    summary["healthz_error_rate"] = round(health_err_rate, 4)

    b = summary["bench"]
    print("[h51] rss_mb   min=%.1f max=%.1f mean=%.1f growth=%+.2f%%" % (
        summary["rss_mb"]["min"], summary["rss_mb"]["max"],
        summary["rss_mb"]["mean"], summary["rss_growth_pct"]), flush=True)
    print("[h51] threads  min=%d max=%d mean=%.1f" % (
        summary["threads"]["min"], summary["threads"]["max"],
        summary["threads"]["mean"]), flush=True)
    print("[h51] fds      min=%d max=%d mean=%.1f growth=%+.2f%%" % (
        summary["fds"]["min"], summary["fds"]["max"],
        summary["fds"]["mean"], summary["fd_growth_pct"]), flush=True)
    print("[h51] healthz  ok=%d fail=%d p50=%.2fms max=%.2fms" % (
        summary["healthz"]["ok"], summary["healthz"]["fail"],
        summary["healthz"]["p50"], summary["healthz"]["max"]), flush=True)
    print("[h51] feed     n=%d p50=%.2fms p99=%.2fms err=%d rate=%.2f%%" % (
        b["feed"]["n"], b["feed"]["p50"], b["feed"]["p99"],
        b["feed"]["errors"], b["feed"]["error_rate"] * 100), flush=True)
    print("[h51] videos   n=%d p50=%.2fms p99=%.2fms err=%d rate=%.2f%%" % (
        b["videos"]["n"], b["videos"]["p50"], b["videos"]["p99"],
        b["videos"]["errors"], b["videos"]["error_rate"] * 100), flush=True)

    leak = (rss_growth > RSS_GROWTH_LIMIT or fd_growth > FD_GROWTH_LIMIT
            or health_err_rate > HEALTH_ERR_LIMIT)
    summary["leak"] = bool(leak)
    if args.json_out:
        Path(args.json_out).write_text(json.dumps(summary, ensure_ascii=False, indent=2),
                                       encoding="utf-8")
    if args.do_assert and leak:
        print("[h51] FAIL 泄漏判定：rss_growth=%.2f%% (限 %.0f%%) fd_growth=%.2f%% (限 %.0f%%) "
              "health_err=%.2f%% (限 %.1f%%)" % (
                  rss_growth * 100, RSS_GROWTH_LIMIT * 100,
                  fd_growth * 100, FD_GROWTH_LIMIT * 100,
                  health_err_rate * 100, HEALTH_ERR_LIMIT * 100), flush=True)
        return 1
    print("[h51] %s" % ("PASS 无泄漏" if not leak else "WARN 泄漏阈值触发（未 --assert）"), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
