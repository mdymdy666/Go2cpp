#!/usr/bin/env python3
"""H62 · Go2Cpp GMP 并发能力视频（1920x1080 / 25fps）录制脚本。

录制对象（真树 /UserData/CodexWorkSpace/Go2cpp，不是 E:\\CodexWorkspace\\Go2Cpp 旧副本）：
  A1  0-8s     /debug/scheduler 空载：reload x3（500ms 间隔）→ Pretty-print 停住
  A2  8-27s    100 并发 /work?n=200000（真实 HTTP）→ 切 100 并发 /work?n=5000000
               （P 本地队列真实积压）→ 慢滚 tasks 列表（每屏 1.5s）→ 20 并发 /park?ms=100
  A3  27-35s   /debug/events：park_total / wake_total / steal_ok_total 真实数字
  A4  35-43s   /debug/sync：空载 held=false → /hold?ms=400&contenders=3 →
               reload 抓 held=true / waiters=3 / fiber_waiters=3
  B   43-57s   file:///.../src/concurrency/scheduler.cpp 滚到并停留
               Scheduler::park L4617 / Scheduler::wake L4800 / runqput 等价路径 L4043 / steal L572

画质参数（H62 用户修正，实测依据）：
  - Playwright 的 record_video 不做缩放：viewport 与 record_video_size 不一致时，
    页面只画在左上角、右侧/下方灰底留白（实测 v2/v3 复现）。因此这里让
    viewport=record_video_size=1280x720（画面填满），device_scale_factor=3
    超采样，再用 ffmpeg lanczos 放大到 1920x1080——文字等效放大 1.5 倍且无灰边；
  - Playwright 源 webm 固定 25fps，转码必须 -r 25（禁止 -r 30 补帧）；
  - 两遍 ABR 4Mbps 实测只有 2.27Mbps（文本画面太简单），故追加 CBR 4Mbps
    兜底（实测 3.99Mbps），preset medium。

真实性约束：
  - 所有数字来自真实 HTTP 响应；**不使用 page.evaluate 改写任何页面内容**；
  - evaluate 只用于「读取滚动位置 / window.scrollTo 滚动」；
  - 点击页面左上角 (55,7) 是 Chromium 原生 JSON viewer 的 Pretty-print 复选框，
    只改变浏览器对同一份 JSON 的显示格式，不改数据；
  - 并发脚本真的把请求发出去，自检输出发出数/成功数/失败数。

用法：
  python3 scripts/record_demo_gmp_hd.py
  python3 scripts/record_demo_gmp_hd.py --from-webm /var/tmp/.../xxx.webm   # 复用已录 webm
"""

from __future__ import annotations

import argparse
import asyncio
import json
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path
from typing import Any

from playwright.async_api import Page, async_playwright

sys.path.insert(0, str(Path(__file__).resolve().parent))
from drive_gmp_load import (  # noqa: E402
    LoadDriver, hold_once, probe_events, probe_scheduler, probe_sync,
)

ROOT = Path("/UserData/CodexWorkSpace/Go2cpp")
OUT_MP4 = ROOT / "docs/demos/go2cpp-gmp-concurrency.mp4"
FRAME1 = ROOT / "docs/demos/go2cpp-gmp-concurrency-frame-1.png"
FRAME2 = ROOT / "docs/demos/go2cpp-gmp-concurrency-frame-2.png"
RAW_DIR = Path("/var/tmp/demo-recv-gmp/raw")
WORK_DIR = Path("/var/tmp/demo-recv-gmp")
METRICS = WORK_DIR / "metrics.json"

SCHED = "http://127.0.0.1:30201/debug/scheduler"
EVENTS = "http://127.0.0.1:30201/debug/events"
SYNC = "http://127.0.0.1:30201/debug/sync"
SOURCE = "file:///UserData/CodexWorkSpace/Go2cpp/src/concurrency/scheduler.cpp"
VIEWPORT = {"width": 1280, "height": 720}
RECORD_SIZE = {"width": 1280, "height": 720}
DEVICE_SCALE_FACTOR = 3
SOURCE_FPS = 25
SCALE_FILTER = "scale=1920:1080:flags=lanczos"
PRETTY_POS = (55, 7)
MIN_BITRATE_BPS = 3_000_000
TARGET_BITRATE = "4M"


class Recorder:
    """记录时间轴 mark（相对录制开始），供 md 时间轴与抽帧定位。"""

    def __init__(self) -> None:
        self.t0 = time.monotonic()
        self.marks: list[dict[str, Any]] = []

    def elapsed(self) -> float:
        return round(time.monotonic() - self.t0, 2)

    def mark(self, name: str) -> float:
        t = self.elapsed()
        self.marks.append({"step": name, "t": t})
        print(f"[{t:6.2f}s] {name}", flush=True)
        return t


async def click_pretty(page: Page, settle_ms: int = 320) -> None:
    """点击 Chromium 原生 JSON viewer 的 Pretty-print（只是显示格式，不改数据）。"""
    await page.mouse.click(*PRETTY_POS)
    await page.wait_for_timeout(settle_ms)


async def scroll_by(page: Page, dy: int, settle_ms: int = 220) -> None:
    """真实滚动（只改滚动位置，不动 DOM 内容）。"""
    await page.evaluate("(dy) => window.scrollBy(0, dy)", dy)
    await page.wait_for_timeout(settle_ms)


async def scroll_to_events_totals(page: Page) -> None:
    """把 events 页滚到 totals 字段（只读定位 + 滚动）。"""
    await page.evaluate("""() => {
        const pre = document.querySelector('pre') || document.body;
        const text = pre.innerText || '';
        const idx = text.indexOf('"totals"');
        if (idx < 0) return;
        const lines = text.slice(0, idx).split('\\n').length;
        const lh = parseFloat(getComputedStyle(pre).lineHeight) || 16;
        window.scrollTo(0, Math.max(0, (lines - 3) * lh));
    }""")
    await page.wait_for_timeout(260)


async def scroll_to_source(page: Page, needle: str) -> dict[str, Any]:
    """在 file:// 源码页里定位 needle 并滚动（只读 + scrollTo，不改内容）。"""
    result = await page.evaluate("""(needle) => {
        const pre = document.querySelector('pre') || document.body;
        const walker = document.createTreeWalker(pre, NodeFilter.SHOW_TEXT);
        let node = null;
        let idx = -1;
        while ((node = walker.nextNode())) {
            idx = node.data.indexOf(needle);
            if (idx >= 0) break;
        }
        if (idx < 0) return {found: false, scrollY: window.scrollY, top: -1};
        const range = document.createRange();
        range.setStart(node, idx);
        range.setEnd(node, idx + needle.length);
        const rect = range.getBoundingClientRect();
        const target = Math.max(0, window.scrollY + rect.top - 96);
        window.scrollTo(0, target);
        return {found: true, scrollY: Math.round(window.scrollY),
                top: Math.round(rect.top)};
    }""", needle)
    await page.wait_for_timeout(280)
    result["scrollY_after"] = await page.evaluate("Math.round(window.scrollY)")
    result["needle"] = needle
    return result


def sample_sync_window(duration_s: float, interval_s: float = 0.025) -> list[dict[str, Any]]:
    """在 hold 窗口内高频读 /debug/sync，记录真实 held/waiters 序列。"""
    out: list[dict[str, Any]] = []
    t0 = time.monotonic()
    while time.monotonic() - t0 < duration_s:
        try:
            out.append(probe_sync())
        except Exception:  # 采样失败不伪造，直接跳过
            pass
        time.sleep(interval_s)
    return out


async def record(rec: Recorder) -> dict[str, Any]:
    """执行完整录制流程，返回全部真实指标。"""
    metrics: dict[str, Any] = {"marks": rec.marks}
    RAW_DIR.mkdir(parents=True, exist_ok=True)
    for old in RAW_DIR.glob("*.webm"):
        old.unlink()

    async with async_playwright() as pw:
        browser = await pw.chromium.launch(headless=True)
        ctx = await browser.new_context(
            viewport=VIEWPORT,
            device_scale_factor=DEVICE_SCALE_FACTOR,
            record_video_dir=str(RAW_DIR),
            record_video_size=RECORD_SIZE,
        )
        page = await ctx.new_page()
        video = page.video

        # ---------- 空载基线（真实 HTTP 探针，非页面伪造） ----------
        idle_sched = probe_scheduler()
        idle_events = probe_events()
        idle_sync = probe_sync()
        metrics["idle"] = {"scheduler": idle_sched, "events": idle_events,
                           "sync": idle_sync}
        print("IDLE scheduler:", json.dumps(idle_sched, ensure_ascii=False), flush=True)

        # ---------- A1：空载 scheduler，reload x3 ----------
        rec.mark("A1 open /debug/scheduler (idle)")
        await page.goto(SCHED, wait_until="load", timeout=30000)
        await page.wait_for_timeout(600)
        for i in range(3):
            await page.reload(wait_until="load", timeout=30000)
            await page.wait_for_timeout(500)
            rec.mark(f"A1 reload #{i + 1} (idle)")
        await click_pretty(page, settle_ms=420)
        rec.mark("A1 hold: processor_count/worker_count/runqueue/event_seq")
        await page.wait_for_timeout(4300)

        # ---------- A2：100 并发 /work?n=200000，reload x6 ----------
        rec.mark("A2 start 100 concurrent /work?n=200000")
        load_a = LoadDriver("/work?n=200000", 100).start()
        samples_a: list[dict[str, Any]] = []
        for i in range(6):
            await page.reload(wait_until="load", timeout=30000)
            await page.wait_for_timeout(300)
            snap = probe_scheduler()
            snap["t"] = rec.elapsed()
            samples_a.append(snap)
            rec.mark(f"A2 scheduler reload #{i + 1} runnable={snap['runnable_total']} "
                     f"runqueue={snap['runqueue_local']} tasks={snap['tasks']}")
        stats_200 = load_a.stop()
        metrics["work_200k"] = {"stats": stats_200, "samples": samples_a}
        print("WORK200K", json.dumps(stats_200, ensure_ascii=False), flush=True)

        # ---------- A2b：100 并发 /work?n=5000000（P 本地队列真实积压） ----------
        rec.mark("A2 heavy 100 concurrent /work?n=5000000 (runqueue builds up)")
        load_b = LoadDriver("/work?n=5000000", 100).start()
        samples_b: list[dict[str, Any]] = []
        for i in range(2):
            await page.reload(wait_until="load", timeout=30000)
            await page.wait_for_timeout(320)
            snap = probe_scheduler()
            snap["t"] = rec.elapsed()
            samples_b.append(snap)
            rec.mark(f"A2 heavy reload #{i + 1} runnable={snap['runnable_total']} "
                     f"runqueue={snap['runqueue_local']}")
        # 抓一帧 pretty 的 runqueue 峰值画面，然后慢滚 processors/machines/tasks
        await page.reload(wait_until="load", timeout=30000)
        await page.wait_for_timeout(280)
        snap = probe_scheduler()
        snap["t"] = rec.elapsed()
        samples_b.append(snap)
        await click_pretty(page, settle_ms=260)
        rec.mark(f"A2 FRAME-1 runqueue={snap['runnable_total']} "
                 f"local={snap['runqueue_local']} tasks={snap['tasks']}")
        frame1_t = rec.elapsed()
        await page.wait_for_timeout(1500)
        for step in range(3):
            await scroll_by(page, 560, settle_ms=180)
            rec.mark(f"A2 scroll detail #{step + 1} (processors/machines/tasks)")
            await page.wait_for_timeout(1400)
        for i in range(2):
            await page.reload(wait_until="load", timeout=30000)
            await page.wait_for_timeout(320)
            snap = probe_scheduler()
            snap["t"] = rec.elapsed()
            samples_b.append(snap)
            rec.mark(f"A2 heavy reload #{i + 3} runnable={snap['runnable_total']} "
                     f"runqueue={snap['runqueue_local']}")
        stats_5m = load_b.stop()
        metrics["work_5m"] = {"stats": stats_5m, "samples": samples_b}
        print("WORK5M", json.dumps(stats_5m, ensure_ascii=False), flush=True)

        # ---------- A2c：20 并发 /park?ms=100 + events ----------
        events_before_park = probe_events()
        rec.mark("A2 start 20 concurrent /park?ms=100, switch to /debug/events")
        park = LoadDriver("/park?ms=100", 20).start()
        await page.goto(EVENTS, wait_until="load", timeout=30000)
        await page.wait_for_timeout(300)
        for i in range(2):
            await page.reload(wait_until="load", timeout=30000)
            await page.wait_for_timeout(420)
            rec.mark(f"A2 events reload #{i + 1}")
        park_stats = park.stop()
        events_after_park = probe_events()
        metrics["park"] = {"stats": park_stats, "events_before": events_before_park,
                           "events_after": events_after_park}
        print("PARK", json.dumps(park_stats, ensure_ascii=False), flush=True)
        # 停稳在 totals 上，让观众看清 park/wake/steal
        await page.reload(wait_until="load", timeout=30000)
        await page.wait_for_timeout(280)
        await click_pretty(page, settle_ms=360)
        await scroll_to_events_totals(page)
        rec.mark("A2 hold events totals (park_total/wake_total/steal_ok_total)")
        await page.wait_for_timeout(1200)

        # ---------- A3：events 计数对比 ----------
        rec.mark("A3 /debug/events totals (compare with idle)")
        a3_events = probe_events()
        metrics["a3_events"] = a3_events
        await page.wait_for_timeout(2600)
        await page.reload(wait_until="load", timeout=30000)
        await page.wait_for_timeout(300)
        await click_pretty(page, settle_ms=360)
        await scroll_to_events_totals(page)
        rec.mark("A3 events refresh (numbers keep growing)")
        await page.wait_for_timeout(2600)

        # ---------- A4：sync 空载 → hold 持锁 ----------
        rec.mark("A4 /debug/sync idle (held=false)")
        await page.goto(SYNC, wait_until="load", timeout=30000)
        await page.wait_for_timeout(400)
        await click_pretty(page, settle_ms=360)
        await page.wait_for_timeout(600)
        metrics["a4_idle_sync"] = probe_sync()

        rec.mark("A4 /hold?ms=400&contenders=3 (3 waiters park on mutex)")
        sync_samples: list[dict[str, Any]] = []

        def _hold_window() -> None:
            holder = threading.Thread(
                target=hold_once, kwargs={"ms": 400, "contenders": 3}, daemon=True)
            holder.start()
            sync_samples.extend(sample_sync_window(1.0))

        worker = threading.Thread(target=_hold_window, daemon=True)
        worker.start()
        await asyncio.sleep(0.05)
        await page.reload(wait_until="load", timeout=30000)
        rec.mark("A4 FRAME-2 reload during hold (held=true waiters=3)")
        frame2_t = rec.elapsed()
        await click_pretty(page, settle_ms=240)
        await asyncio.sleep(1.0)
        await page.reload(wait_until="load", timeout=30000)
        await page.wait_for_timeout(240)
        await click_pretty(page, settle_ms=220)
        await asyncio.sleep(2.4)
        worker.join(timeout=2.0)
        metrics["a4_hold_samples"] = sync_samples
        metrics["a4_after_sync"] = probe_sync()

        # ---------- B：源码行号 ----------
        rec.mark("B open scheduler.cpp (file://)")
        await page.goto(SOURCE, wait_until="load", timeout=30000)
        await page.wait_for_timeout(500)
        source_hits: list[dict[str, Any]] = []
        targets = [
            ("bool Scheduler::park(const std::shared_ptr<Task>& task)",
             "Scheduler::park L4617", 3.0),
            ("bool Scheduler::wake(const std::shared_ptr<Task>& task)",
             "Scheduler::wake L4800", 3.0),
            ("外部生产者直投 P 队列（Go runqput 的等价路径）",
             "runqput 等价路径 L4043", 3.0),
            ("std::size_t steal(std::shared_ptr<Task>* out, std::size_t max) noexcept",
             "Processor::steal L572", 2.6),
        ]
        for needle, label, hold_s in targets:
            hit = await scroll_to_source(page, needle)
            hit["label"] = label
            source_hits.append(hit)
            rec.mark(f"B {label} found={hit['found']} scrollY={hit['scrollY_after']}")
            await asyncio.sleep(hold_s)
        metrics["source"] = source_hits

        rec.mark("END")
        await page.wait_for_timeout(600)
        await page.close()
        webm = await video.path()
        await ctx.close()
        await browser.close()

    metrics["webm"] = str(webm)
    metrics["frame1_t"] = frame1_t
    metrics["frame2_t"] = frame2_t
    return metrics


def ffprobe_info(path: Path) -> dict[str, Any]:
    """读 mp4 的分辨率/码率/时长/帧率。"""
    proc = subprocess.run(
        ["ffprobe", "-v", "error", "-select_streams", "v:0",
         "-show_entries", "stream=width,height,bit_rate,avg_frame_rate,r_frame_rate,codec_name",
         "-show_entries", "format=duration,bit_rate,size",
         "-of", "json", str(path)],
        capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        return {"error": proc.stderr[-400:]}
    data = json.loads(proc.stdout or "{}")
    stream = (data.get("streams") or [{}])[0]
    fmt = data.get("format") or {}
    return {
        "width": stream.get("width"),
        "height": stream.get("height"),
        "codec": stream.get("codec_name"),
        "avg_frame_rate": stream.get("avg_frame_rate"),
        "r_frame_rate": stream.get("r_frame_rate"),
        "stream_bit_rate": int(stream.get("bit_rate") or 0),
        "duration": float(fmt.get("duration") or 0.0),
        "format_bit_rate": int(fmt.get("bit_rate") or 0),
        "size": int(fmt.get("size") or 0),
    }


def transcode(webm: Path) -> tuple[Path, list[dict[str, Any]]]:
    """两遍 ABR 4Mbps（preset medium / -r 25 / lanczos 放大 1.5x）；不足 3Mbps 走 CBR 兜底。

    Playwright 源 webm 固定 25fps，因此输出必须 -r 25；用 -r 30 会产生
    25→30 的重复/丢帧，播放卡顿。
    """
    attempts: list[dict[str, Any]] = []
    passlog = WORK_DIR / "x264-pass"
    two_pass = WORK_DIR / "abr4m.mp4"

    pass1 = ["ffmpeg", "-y", "-loglevel", "error", "-i", str(webm),
             "-vf", SCALE_FILTER,
             "-c:v", "libx264", "-preset", "medium",
             "-b:v", TARGET_BITRATE, "-maxrate", TARGET_BITRATE, "-bufsize", "8M",
             "-pix_fmt", "yuv420p", "-r", str(SOURCE_FPS),
             "-pass", "1", "-passlogfile", str(passlog), "-an", "-f", "mp4", "/dev/null"]
    pass2 = ["ffmpeg", "-y", "-loglevel", "error", "-i", str(webm),
             "-vf", SCALE_FILTER,
             "-c:v", "libx264", "-preset", "medium",
             "-b:v", TARGET_BITRATE, "-maxrate", TARGET_BITRATE, "-bufsize", "8M",
             "-pix_fmt", "yuv420p", "-r", str(SOURCE_FPS),
             "-pass", "2", "-passlogfile", str(passlog),
             "-movflags", "+faststart", str(two_pass)]
    print("ffmpeg pass1:", " ".join(pass1), flush=True)
    subprocess.run(pass1, check=True)
    print("ffmpeg pass2:", " ".join(pass2), flush=True)
    subprocess.run(pass2, check=True)
    info = ffprobe_info(two_pass)
    attempts.append({"profile": "twopass_abr4m_medium", **info})
    print("2PASS ABR4M ->", json.dumps(info, ensure_ascii=False), flush=True)

    best = two_pass
    if info.get("format_bit_rate", 0) < MIN_BITRATE_BPS:
        cbr_out = WORK_DIR / "cbr4m.mp4"
        cbr = ["ffmpeg", "-y", "-loglevel", "error", "-i", str(webm),
               "-vf", SCALE_FILTER,
               "-c:v", "libx264", "-preset", "medium",
               "-b:v", TARGET_BITRATE, "-minrate", TARGET_BITRATE,
               "-maxrate", TARGET_BITRATE, "-bufsize", "4M",
               "-x264-params", "nal-hrd=cbr:force-cfr=1",
               "-pix_fmt", "yuv420p", "-r", str(SOURCE_FPS),
               "-movflags", "+faststart", str(cbr_out)]
        print("ffmpeg CBR4M:", " ".join(cbr), flush=True)
        subprocess.run(cbr, check=True)
        info2 = ffprobe_info(cbr_out)
        attempts.append({"profile": "cbr4m_medium", **info2})
        print("CBR4M ->", json.dumps(info2, ensure_ascii=False), flush=True)
        if info2.get("format_bit_rate", 0) > info.get("format_bit_rate", 0):
            best = cbr_out

    shutil.copyfile(best, OUT_MP4)
    return OUT_MP4, attempts


def extract_frames(mp4: Path, metrics: dict[str, Any]) -> None:
    """按 A2 / A4 的 mark 时刻抽 2 帧。"""
    for path, key in ((FRAME1, "frame1_t"), (FRAME2, "frame2_t")):
        ts = max(1.0, float(metrics.get(key) or 10.0) - 0.4)
        subprocess.run(["ffmpeg", "-y", "-loglevel", "error",
                        "-ss", f"{ts:.2f}", "-i", str(mp4),
                        "-frames:v", "1", str(path)], check=True)
        print(f"frame {key}={ts:.2f}s -> {path} ({path.stat().st_size} bytes)", flush=True)


def build_checks(metrics: dict[str, Any], attempts: list[dict[str, Any]]) -> list[tuple[str, bool]]:
    """≥10 项硬性自检，全部由真实指标驱动。"""
    idle_sched = metrics["idle"]["scheduler"]
    idle_events = metrics["idle"]["events"]
    idle_sync = metrics["idle"]["sync"]
    samples_b = metrics["work_5m"]["samples"]
    work_200 = metrics["work_200k"]["stats"]
    work_5m = metrics["work_5m"]["stats"]
    park_stats = metrics["park"]["stats"]
    events_after_park = metrics["park"]["events_after"]
    a3 = metrics["a3_events"]
    hold_samples = [s for s in metrics.get("a4_hold_samples", []) if s.get("held")]
    source = metrics.get("source") or []
    final_info = attempts[-1] if attempts else {}
    max_run = max((s["runnable_total"] for s in samples_b), default=0)
    max_rq = max((s["runqueue_local"] for s in samples_b), default=0)
    max_tasks = max((s["tasks"] for s in samples_b), default=0)
    max_queued = max((max(s["processor_queued"] or [0]) for s in samples_b), default=0)

    checks = [
        ("scheduler processor_count=4", idle_sched.get("processor_count") == 4),
        ("scheduler worker_count=4", idle_sched.get("worker_count") == 4),
        ("idle runnable_total=0", idle_sched.get("runnable_total") == 0),
        ("idle runqueue local/global=0",
         idle_sched.get("runqueue_local") == 0 and idle_sched.get("runqueue_global") == 0),
        ("P/M/runqueue/tasks 字段齐全",
         all(k in idle_sched for k in ("processor_states", "processor_queued",
                                       "runqueue_local", "tasks", "event_seq"))),
        ("并发 100x/work?n=5000000 runnable_total>0", max_run > 0),
        ("并发 runqueue.local 峰值>0", max_rq > 0),
        ("并发单 P queued 峰值>0", max_queued > 0),
        ("并发 tasks(G 数)>=50", max_tasks >= 50),
        ("100 并发发出数>=1000", work_200.get("sent", 0) + work_5m.get("sent", 0) >= 1000),
        ("100 并发成功数==发出数(0 失败)",
         work_200.get("ok") == work_200.get("sent") and work_200.get("fail") == 0
         and work_5m.get("ok") == work_5m.get("sent") and work_5m.get("fail") == 0),
        ("park 20 并发成功数>=100",
         park_stats.get("ok", 0) >= 100 and park_stats.get("fail") == 0),
        ("events park_total 增长>1000",
         (events_after_park.get("park_total", 0) or 0)
         - (idle_events.get("park_total", 0) or 0) > 1000),
        ("events wake_total 增长>1000",
         (events_after_park.get("wake_total", 0) or 0)
         - (idle_events.get("wake_total", 0) or 0) > 1000),
        ("events steal_ok_total 增长>50",
         (a3.get("steal_ok_total", 0) or 0) - (idle_events.get("steal_ok_total", 0) or 0) > 50),
        ("sync 空载 held=false", idle_sync.get("held") is False),
        ("sync hold 抓到 held=true", bool(hold_samples)),
        ("sync hold waiters=3 且 fiber_waiters=3",
         any(s.get("waiters") == 3 and s.get("fiber_waiters") == 3 for s in hold_samples)),
        ("源码页 4 处定位全部 found", len(source) == 4 and all(h.get("found") for h in source)),
        ("源码页滚动生效(每处 scrollY>0)", all(h.get("scrollY_after", 0) > 0 for h in source)),
        ("mp4 1920x1080",
         final_info.get("width") == 1920 and final_info.get("height") == 1080),
        ("mp4 帧率 25/1", final_info.get("avg_frame_rate") == "25/1"),
        ("mp4 码率>=3Mbps", final_info.get("format_bit_rate", 0) >= MIN_BITRATE_BPS),
        ("mp4 时长 45-75s", 45.0 <= final_info.get("duration", 0.0) <= 75.0),
        ("抽帧图 1 非空(>20KiB)", FRAME1.exists() and FRAME1.stat().st_size > 20 * 1024),
        ("抽帧图 2 非空(>20KiB)", FRAME2.exists() and FRAME2.stat().st_size > 20 * 1024),
    ]
    return checks


async def main_async(args: argparse.Namespace) -> int:
    WORK_DIR.mkdir(parents=True, exist_ok=True)
    rec = Recorder()

    if args.from_webm:
        webm = Path(args.from_webm)
        if not webm.exists():
            print(f"webm not found: {webm}", file=sys.stderr)
            return 2
        metrics = json.loads(METRICS.read_text(encoding="utf-8")) if METRICS.exists() else {}
        metrics["webm"] = str(webm)
        metrics.setdefault("frame1_t", 18.0)
        metrics.setdefault("frame2_t", 32.0)
        print(f"reuse webm {webm}", flush=True)
    else:
        metrics = await record(rec)

    mp4, attempts = transcode(Path(metrics["webm"]))
    metrics["mp4"] = {"path": str(mp4), "attempts": attempts}
    extract_frames(mp4, metrics)

    checks = build_checks(metrics, attempts)
    failures = 0
    for name, ok in checks:
        print(f"{'PASS' if ok else 'FAIL'}  {name}", flush=True)
        failures += 0 if ok else 1
    print(f"checks={len(checks)} failures={failures}", flush=True)

    metrics["checks"] = [{"name": n, "ok": bool(o)} for n, o in checks]
    metrics["checks_total"] = len(checks)
    metrics["checks_failures"] = failures
    METRICS.write_text(json.dumps(metrics, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"metrics -> {METRICS}", flush=True)
    return 0 if failures == 0 else 1


def main() -> int:
    parser = argparse.ArgumentParser(description="录制 Go2Cpp GMP 并发能力视频")
    parser.add_argument("--from-webm", default="",
                        help="复用已录 webm，跳过录制只重转码/抽帧/自检")
    args = parser.parse_args()
    return asyncio.run(main_async(args))


if __name__ == "__main__":
    raise SystemExit(main())
