# -*- coding: utf-8 -*-
"""U17：MediaMTX 低延迟链路（重编码小 GOP + LL-HLS）→ hls.js 播放 headless 验收。

链路：ffmpeg 重编码循环推 v001.mp4 → MediaMTX(RTMP 1935) → HLS(8888, lowLatency)
      前端 #/live/<id>?hls=1&hls_url=<encoded master playlist> → hls.js(MSE)

与 U16 的差异：
  1. 推流从 `-c copy`（源 GOP 8.3s）改为 libx264 重编码，`-g 30 -keyint_min 30
     -sc_threshold 0`（30fps → GOP 1s），`-tune zerolatency`；
  2. mediamtx.yml 改为 `hlsVariant: lowLatency` + `hlsSegmentDuration: 1s`
     + `hlsPartDuration: 200ms`；
  3. 打印首片时间 / 页面起播 / 端到端延迟（hls.js playingDate 法，见下）。

延迟口径（方法写死，避免「编数字」）：
  - first_master_ms：推流进程启动 → master `index.m3u8` 首次可读；
  - first_segment_ms：推流进程启动 → 子 playlist 首个 `#EXTINF` 且首片可 GET；
  - startup_ms：页面打开 → `currentTime > 0.5`（hls.js 已接管）；
  - latency_ms：页面 `currentTime > 0.5` 时刻读取 hls.js 实例的 `playingDate`
    （当前播放画面对应的推流墙上时间，来自 EXT-X-PROGRAM-DATE-TIME），
    `Date.now() - playingDate` 即端到端延迟估算；hls.js 未暴露实例或 PDT
    缺失时回退为 `first_segment_ms + startup_ms` 并在输出里标注 method=fallback。
  - 延迟 >= 10000ms 记 known_issue（打印，不算 failure）。

前置：/tmp/mediamtx/mediamtx（v1.15.5 linux_amd64）不存在时脚本经 Windows
Python 自动下载；mediamtx.yml 由脚本生成。收尾 kill ffmpeg/mediamtx、清
data/media/live，默认保留 /tmp/mediamtx（传 --clean-mediamtx 才删二进制）。
依赖：python3 + playwright chromium、支持 --serve 的 douyin 二进制（同 verify_hls.py）。

用法（模块根目录）：
  python3 scripts/verify_hls_mediamtx.py              # 正常网
  python3 scripts/verify_hls_mediamtx.py --throttle   # U22 弱网：CDP 1.5Mbps/512kbps/100ms
期望：checks>=15 failures=0，exit 0，打印 latency_ms，截图 .dsh_tmp/u17-shots/live-hls-lowlatency.png

U22 弱网复跑：--throttle 在页面打开前用 CDP `Network.emulateNetworkConditions`
（offline=false、latency=100ms、download=1.5Mbps=187500 B/s、upload=512kbps=64000 B/s）
挂到该 page；默认关闭。弱网组额外看 waiting/stalled、currentTime 6s 窗口前进量、
freezes（500ms 采样相邻 <0.1s 增长次数）与 readyState 最小值。
"""
import argparse
import json
import os
import re
import shutil
import socket
import sqlite3
import subprocess
import sys
import time
import urllib.parse
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

MODULE = Path(__file__).resolve().parents[1]
REPO = MODULE.parents[3]
MEDIA = MODULE / "data" / "media"
LIVE_DIR = MEDIA / "live"
VIDEO = MEDIA / "videos" / "v001.mp4"
DB_SRC = MODULE / "data" / "douyin.db"
STATIC = MODULE / "static"
SCHEMA = MODULE / "store" / "schema.sql"
TMP = Path("/var/tmp/douyin-u17")
SHOTS = REPO / ".dsh_tmp" / "u17-shots" / "live-hls-lowlatency.png"
KNOWN_ISSUE_MS = 10000

# U22：弱网复跑的网络条件（CDP 单位：bytes/s）。
# 1.5 Mbps = 1_500_000 / 8 = 187_500 B/s；512 kbps = 512_000 / 8 = 64_000 B/s。
THROTTLE_PROFILE = {
    "latency_ms": 100,
    "download_bps": 187_500,
    "upload_bps": 64_000,
}

BASE = "http://127.0.0.1:30098"
PORT = 30098
XFF = "203.0.113.14"

MM_DIR = Path("/tmp/mediamtx")
MM_BIN = MM_DIR / "mediamtx"
MM_CFG = MM_DIR / "mediamtx.yml"
RTMP_URL = "rtmp://127.0.0.1:1935/live/demo"
HLS_MASTER = "http://127.0.0.1:8888/live/demo/index.m3u8"

MM_YML = """\
logLevel: info
rtsp: no
rtmp: yes
rtmpAddress: 127.0.0.1:1935
hls: yes
hlsAddress: 127.0.0.1:8888
hlsAllowOrigins: ['*']
hlsVariant: lowLatency
hlsSegmentDuration: 1s
hlsPartDuration: 200ms
hlsAlwaysRemux: yes
webrtc: no
srt: no
paths:
  all_others:
"""

# 重编码推流：源 v001.mp4 是 30fps、GOP≈8.3s，`-c copy` 改不了 GOP；
# libx264 ultrafast + zerolatency + `-g 30` 把关键帧间隔压到 1s。
FFMPEG_ARGS = [
    "ffmpeg", "-hide_banner", "-loglevel", "info", "-y", "-re", "-stream_loop", "-1",
    "-i", None,  # 运行期填 VIDEO
    "-c:v", "libx264", "-preset", "ultrafast", "-tune", "zerolatency",
    "-g", "30", "-keyint_min", "30", "-sc_threshold", "0",
    "-b:v", "1500k", "-maxrate", "1500k", "-bufsize", "3000k",
    "-c:a", "aac", "-b:a", "128k",
    "-f", "flv", RTMP_URL,
]

# 测试侧注入：hls.js 由 app.js 动态注入并把构造函数赋给 window.Hls，
# 这里用 setter 截获赋值、包装构造函数，把实例收进 window.__hlsInstances，
# 从而读取 hls.js 的 playingDate（当前播放画面对应的推流墙上时间）。
# 不改前端源码；即使包装失败也回退原值，不影响播放。
HLS_INIT_SCRIPT = r"""
(() => {
  // U21：统计播放卡顿事件；waiting/stalled 不冒泡，用捕获阶段挂到 document。
  window.__mediaStalls = { waiting: 0, stalled: 0, events: [] };
  const bumpStall = (name) => (ev) => {
    const t = ev && ev.target;
    if (!t || t.id !== 'livePlayer') return;
    const s = window.__mediaStalls;
    s[name] += 1;
    if (s.events.length < 20) s.events.push({ name, at: Math.round(performance.now()) });
  };
  document.addEventListener('waiting', bumpStall('waiting'), true);
  document.addEventListener('stalled', bumpStall('stalled'), true);
  let real = null;
  const wrap = (Orig) => {
    function Wrapped(...args) {
      const inst = new Orig(...args);
      (window.__hlsInstances = window.__hlsInstances || []).push(inst);
      return inst;
    }
    Wrapped.prototype = Orig.prototype;
    for (const key of Object.getOwnPropertyNames(Orig)) {
      if (key === 'prototype' || key === 'length' || key === 'name') continue;
      try { Wrapped[key] = Orig[key]; } catch (e) { /* 只读静态属性跳过 */ }
    }
    return Wrapped;
  };
  Object.defineProperty(window, 'Hls', {
    configurable: true,
    get() { return real; },
    set(value) {
      try { real = typeof value === 'function' ? wrap(value) : value; }
      catch (e) { real = value; }
    },
  });
})();
"""

checks = 0
failures = []


def check(name, ok, detail=""):
    global checks
    checks += 1
    print(f"{'PASS' if ok else 'FAIL'} {name}{(' · ' + detail) if detail else ''}")
    if not ok:
        failures.append(name)


def find_binary():
    candidates = [
        REPO / ".build-p204" / "user/modules/app/douyin/douyin",
        REPO / ".build-douyin-full" / "user/modules/app/douyin/douyin",
        REPO / ".build-douyin" / "douyin",
    ]
    for path in candidates:
        if not path.is_file():
            continue
        try:
            out = subprocess.run([str(path), "--help"], capture_output=True, text=True,
                                 encoding="utf-8", errors="replace", timeout=10)
        except OSError:
            continue
        if "--serve" in (out.stdout + out.stderr):
            return path
    raise RuntimeError("找不到支持 --serve 的 douyin 二进制（试过 .build-p204/.build-douyin-full）")


def port_busy(port):
    with socket.socket() as sock:
        sock.settimeout(0.4)
        return sock.connect_ex(("127.0.0.1", port)) == 0


def wait_port(port, timeout=20.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if port_busy(port):
            return True
        time.sleep(0.2)
    return False


def wait_http(timeout=25.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with urllib.request.urlopen(BASE + "/healthz", timeout=1) as resp:
                if resp.status == 200:
                    return True
        except Exception:
            time.sleep(0.25)
    return False


def http_get(url, timeout=4.0):
    with urllib.request.urlopen(url, timeout=timeout) as resp:
        return resp.status, resp.read()


def wait_mediamtx_hls(t_stream, timeout=90.0):
    """等 master → 子 playlist（含 #EXTINF）→ 首个分片可 GET。

    返回的首片时间以「推流进程启动」为 0 点，供页面起播/端到端估算使用。
    lowLatency 变体下 `#EXT-X-PART` 先出现、完整片段要等 1s 才有 `#EXTINF`，
    这里的「首片」严格指完整片段可用（hls.js 非低延迟模式按片段播放）。
    """
    deadline = time.time() + timeout
    t_master = None
    t_extinf = None
    last = "未开始"
    while time.time() < deadline:
        try:
            status, master = http_get(HLS_MASTER)
            text = master.decode("utf-8", errors="replace")
            if status == 200 and "#EXTM3U" in text:
                if t_master is None:
                    t_master = time.time() - t_stream
                    print(f"FIRST_MASTER_SECONDS {t_master:.2f}")
                sub = [line.strip() for line in text.splitlines()
                       if line.strip() and not line.startswith("#")]
                if not sub:
                    last = "master 无子 playlist"
                    time.sleep(0.3)
                    continue
                sub_url = urllib.parse.urljoin(HLS_MASTER, sub[0])
                _, sub_text_raw = http_get(sub_url)
                sub_text = sub_text_raw.decode("utf-8", errors="replace")
                if "#EXTINF" not in sub_text:
                    last = "子 playlist 无 #EXTINF"
                    time.sleep(0.3)
                    continue
                if t_extinf is None:
                    t_extinf = time.time() - t_stream
                segs = [line.strip() for line in sub_text.splitlines()
                        if line.strip() and not line.startswith("#")]
                if not segs:
                    last = "子 playlist 无分片"
                    time.sleep(0.3)
                    continue
                seg_url = urllib.parse.urljoin(sub_url, segs[0])
                seg_status, seg_data = http_get(seg_url)
                return True, {
                    "master_seconds": round(t_master, 2),
                    "extinf_seconds": round(t_extinf, 2) if t_extinf else None,
                    "segment_seconds": round(time.time() - t_stream, 2),
                    "master_bytes": len(master),
                    "sub": urllib.parse.urlsplit(sub_url).path,
                    "segment": urllib.parse.urlsplit(seg_url).path,
                    "segment_status": seg_status,
                    "segment_bytes": len(seg_data),
                    "seg_first": segs[0],
                    "sub_text": sub_text,
                }
            last = f"master status={status}"
        except Exception as exc:  # 推流初期 404/连接拒绝都属正常
            last = f"{type(exc).__name__}: {exc}"
        time.sleep(0.3)
    return False, {"reason": last}


def stop_proc(proc, name):
    if proc is None or proc.poll() is not None:
        return
    print(f"STOP {name} pid={proc.pid}")
    try:
        proc.terminate()
        proc.wait(timeout=6)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=5)


MM_URL = "https://github.com/bluenviron/mediamtx/releases/download/v1.15.5/mediamtx_v1.15.5_linux_amd64.tar.gz"
WIN_TMP = Path("/mnt/e/CodexWorkspace/Go2Cpp/.dsh_tmp")

FETCH_SRC = """# -*- coding: utf-8 -*-
import tarfile, urllib.request
from pathlib import Path
URL = "https://github.com/bluenviron/mediamtx/releases/download/v1.15.5/mediamtx_v1.15.5_linux_amd64.tar.gz"
base = Path(r"E:\\CodexWorkspace\\Go2Cpp\\.dsh_tmp")
tar_path = base / "mediamtx_linux_amd64.tar.gz"
urllib.request.urlretrieve(URL, tar_path)
out = base / "mediamtx_pkg"
out.mkdir(parents=True, exist_ok=True)
with tarfile.open(tar_path) as tf:
    try:
        tf.extractall(out, filter="data")
    except TypeError:
        tf.extractall(out)
print("OK", (out / "mediamtx").is_file(), tar_path.stat().st_size)
"""


def ensure_mediamtx() -> bool:
    """MM_BIN 不存在时，经 Windows Python 下载 v1.15.5 并复制进 /tmp。"""
    if MM_BIN.is_file():
        return True
    WIN_TMP.mkdir(parents=True, exist_ok=True)
    fetch = WIN_TMP / "u16_fetch_mediamtx.py"
    fetch.write_text(FETCH_SRC, encoding="utf-8")
    win_path = str(fetch).replace("/mnt/e/", "E:/")
    print(f"FETCH mediamtx via Windows: {win_path}")
    proc = subprocess.run(["/mnt/d/Program Files/Python312/python.exe", win_path], cwd="/mnt/e", capture_output=True,
                          text=True, encoding="utf-8", errors="replace", timeout=300)
    tail = ((proc.stdout or "") + (proc.stderr or ""))[-400:]
    print(f"FETCH rc={proc.returncode} tail={tail}")
    src = WIN_TMP / "mediamtx_pkg" / "mediamtx"
    if not src.is_file():
        return False
    MM_DIR.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, MM_BIN)
    MM_BIN.chmod(0o755)
    return MM_BIN.is_file()

def prepare():
    for port in (PORT, 1935, 8888):
        if port_busy(port):
            raise RuntimeError(f"端口 {port} 已被占用，拒绝启动（避免误杀他人进程）")
    if not ensure_mediamtx():
        raise RuntimeError(
            f"缺少 {MM_BIN} 且自动下载失败；先按 docs/plans/douyin-live-http-2026-12-02.md 下载 v1.15.5 并解压到 {MM_DIR}")
    if not DB_SRC.is_file():
        raise RuntimeError(f"缺少 DB: {DB_SRC}")
    if not VIDEO.is_file():
        raise RuntimeError(f"缺少演示视频: {VIDEO}")
    shutil.rmtree(TMP, ignore_errors=True)
    TMP.mkdir(parents=True)
    src = sqlite3.connect(f"file:{DB_SRC}?mode=ro", uri=True)
    dst = sqlite3.connect(str(TMP / "douyin.db"))
    try:
        src.backup(dst)
    finally:
        dst.close()
        src.close()
    os.symlink(MEDIA, TMP / "media")
    (TMP / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {TMP}\n"
        f"schema_path = {SCHEMA}\n"
        f"static_dir = {STATIC}\n"
        "workers = 64\n",
        encoding="utf-8",
    )
    MM_CFG.write_text(MM_YML, encoding="utf-8")
    # 本地切片目录若残留（U13 脚本异常退出），先清掉，避免 hls_url 失败时误读旧切片。
    shutil.rmtree(LIVE_DIR, ignore_errors=True)


async def run_browser(mediamtx_state, throttle=False):
    console_errors = []
    page_errors = []
    http_errors = []
    mm_hits = {"master": 0, "segments": 0, "bytes": 0}
    shot_ok = False
    encoded = urllib.parse.quote(HLS_MASTER, safe="")
    async with async_playwright() as pw:
        browser = await pw.chromium.launch(headless=True, args=["--no-sandbox", "--hide-scrollbars"])
        context = await browser.new_context(
            viewport={"width": 390, "height": 844},
            device_scale_factor=1,
        )

        # XFF 只注入本服务（同源）请求：若全局设置 extra_http_headers，hls.js 拉
        # MediaMTX 的跨源 XHR 也会带上该头，触发 preflight，而 MediaMTX 的
        # Access-Control-Allow-Headers 不含 x-forwarded-for，会 CORS 失败。
        async def same_origin_xff(route):
            headers = dict(route.request.headers)
            headers["x-forwarded-for"] = XFF
            await route.continue_(headers=headers)

        await context.route(f"http://127.0.0.1:{PORT}/**", same_origin_xff)
        await context.add_init_script(HLS_INIT_SCRIPT)
        page = await context.new_page()
        # U22：弱网复跑——导航前给该 page 打 CDP 网络条件，HLS 拉流（8888）
        # 与页面 API 都走这张弱网；默认关闭，正常网路径与 U21 完全一致。
        if throttle:
            cdp = await context.new_cdp_session(page)
            await cdp.send("Network.enable")
            await cdp.send("Network.emulateNetworkConditions", {
                "offline": False,
                "latency": THROTTLE_PROFILE["latency_ms"],
                "downloadThroughput": THROTTLE_PROFILE["download_bps"],
                "uploadThroughput": THROTTLE_PROFILE["upload_bps"],
                "connectionType": "cellular3g",
            })
            print("THROTTLE_CDP enabled=true latency_ms=100 download=1.5Mbps(187500B/s) "
                  "upload=512kbps(64000B/s) connectionType=cellular3g")
            check("弱网模拟已启用（CDP Network.emulateNetworkConditions）", True,
                  "latency=100ms download=1.5Mbps upload=512kbps")
        else:
            print("THROTTLE_CDP enabled=false (正常网对照组)")
        page.on("console", lambda msg: console_errors.append(f"[{msg.type}] {msg.text}")
                if msg.type == "error" else None)
        page.on("pageerror", lambda exc: page_errors.append(str(exc)))
        page.on("response", lambda res: http_errors.append(f"{res.status} {res.url}")
                if res.status >= 400 else None)
        page.on("response", lambda res: mm_hits.__setitem__("master", mm_hits["master"] + 1)
                if "127.0.0.1:8888" in res.url and ".m3u8" in res.url else None)
        page.on("response", lambda res: mm_hits.__setitem__("segments", mm_hits["segments"] + 1)
                if "127.0.0.1:8888" in res.url and (".ts" in res.url or ".m4s" in res.url or ".mp4" in res.url) else None)

        stamp = str(int(time.time()))[-6:]
        email = f"u16hls{stamp}@example.com"
        nickname = f"U16HLS{stamp}"
        password = "U16HlsPass123!"

        await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
        await page.wait_for_selector("#authForm", timeout=15000)
        await page.click("[data-action='auth-mode'][data-mode='register']")
        await page.fill("#authAccount", email)
        await page.fill("#authNickname", nickname)
        await page.fill("#authPassword", password)
        await page.click("#authSubmit")
        await page.wait_for_selector(".feed-grid", timeout=20000)
        print(f"REGISTERED {email}")

        await page.goto(BASE + "/#/live", wait_until="domcontentloaded")
        await page.wait_for_selector("#liveTitle", timeout=15000)
        await page.fill("#liveTitle", f"U16 MediaMTX 演示 {stamp}")
        await page.click("[data-action='live-start']")
        await page.wait_for_url(re.compile(r"#/live/\d+"), timeout=15000)
        room_id = int(page.url.split("?")[0].rsplit("/", 1)[-1])
        print(f"LIVE_ROOM {room_id}")

        live_url = BASE + f"/#/live/{room_id}?hls=1&hls_url={encoded}"
        print(f"OPEN {live_url}")
        t_open = time.time()
        await page.goto(live_url, wait_until="domcontentloaded")
        await page.wait_for_selector("#livePlayer", timeout=15000)

        # 100ms 轮询而不是 wait_for_function：起播时刻同时抓 playingDate，
        # 让「currentTime>0.5」与「播放画面对应的墙上时间」尽量同一瞬间。
        snap = None
        deadline = time.time() + 60
        while time.time() < deadline:
            try:
                snap = await page.evaluate(
                    """() => {
                      const v = document.querySelector('#livePlayer');
                      const list = window.__hlsInstances || [];
                      const h = list.length ? list[list.length - 1] : null;
                      let pd = null;
                      try { pd = (h && h.playingDate) ? h.playingDate.getTime() : null; }
                      catch (e) { pd = null; }
                      return {
                        active: !!(v && v.dataset.hlsActive === '1'),
                        currentTime: v ? (v.currentTime || 0) : 0,
                        readyState: v ? v.readyState : 0,
                        playingDate: pd,
                        hlsLatency: (h && typeof h.latency === 'number') ? h.latency : null,
                        hlsCount: list.length,
                      };
                    }"""
                )
            except Exception:
                snap = None
            if snap and snap["active"] and snap["currentTime"] > 0.5 and snap["readyState"] >= 2:
                break
            await page.wait_for_timeout(100)
        startup = time.time() - t_open
        if not (snap and snap["active"] and snap["currentTime"] > 0.5):
            print(f"PLAYBACK_WAIT failed currentTime={snap and snap['currentTime']}")

        if snap and snap["playingDate"]:
            latency_ms = int(round(time.time() * 1000 - snap["playingDate"]))
            latency_method = "playingDate"
        else:
            base_ms = int(round(float(mediamtx_state.get("segment_seconds") or 0) * 1000))
            latency_ms = base_ms + int(round(startup * 1000))
            latency_method = "fallback(first_seg+startup)"
        known_issue = latency_ms >= KNOWN_ISSUE_MS
        print(f"STARTUP_MS {int(round(startup * 1000))}")
        print(f"LATENCY_MS {latency_ms} method={latency_method} "
              f"playingDate={snap and snap['playingDate']} hls_latency={snap and snap['hlsLatency']}")
        print(f"LATENCY_KNOWN_ISSUE {1 if known_issue else 0} threshold_ms={KNOWN_ISSUE_MS}")

        # 让播放稳定后再取状态与截图；HLS 直播切片持续滚动，此时不重建页面。
        await page.wait_for_timeout(2000)
        # U21：采样 currentTime 是否稳定前进（每 500ms 一次，共 4 次，首尾跨度 1.5s）。
        # U22：扩到 13 点（约 6s）并同时采 readyState，覆盖弱网下的停顿/掉档；
        # 前 4 点仍算 advance_1p5s，保持与 U21 基线的口径可比。
        progress = []
        ready_states = []
        for _ in range(13):
            try:
                sample = await page.evaluate(
                    "() => { const v = document.querySelector('#livePlayer');"
                    " return v ? {t: v.currentTime || 0, rs: v.readyState} : null; }")
            except Exception:
                sample = None
            progress.append(sample["t"] if sample else None)
            ready_states.append(sample["rs"] if sample else None)
            await page.wait_for_timeout(500)
        valid = [x for x in progress if isinstance(x, (int, float))]
        advance = round(valid[-1] - valid[0], 2) if len(valid) >= 2 else -1.0
        advance_1p5 = round(valid[3] - valid[0], 2) if len(valid) >= 4 else -1.0
        freezes = sum(1 for a, b in zip(valid, valid[1:]) if b - a < 0.1)
        min_rs = min([x for x in ready_states if isinstance(x, int)], default=0)
        print(f"CURRENTTIME_PROGRESS samples={progress} advance_1p5s={advance_1p5} "
              f"advance_5p5s={advance} freezes={freezes} "
              f"readyStates={ready_states} min_ready_state={min_rs}")
        state = await page.evaluate(
            """() => {
              const v = document.querySelector('#livePlayer');
              const entries = performance.getEntriesByType('resource').map((e) => e.name);
              const segs = entries.filter((u) => u.includes('127.0.0.1:8888')
                && (u.includes('.ts') || u.includes('.m4s') || u.includes('.mp4')));
              const list = window.__hlsInstances || [];
              const h = list.length ? list[list.length - 1] : null;
              let pd = null;
              try { pd = (h && h.playingDate) ? h.playingDate.getTime() : null; }
              catch (e) { pd = null; }
              return v ? {
                count: document.querySelectorAll('#livePlayer').length,
                src: v.src || '',
                currentSrc: v.currentSrc || '',
                currentTime: v.currentTime || 0,
                readyState: v.readyState,
                buffered: v.buffered.length ? v.buffered.end(0) : 0,
                hlsActive: v.dataset.hlsActive || '',
                hlsSrc: v.dataset.hlsSrc || '',
                hlsOrigin: v.dataset.hlsOrigin || '',
                hlsLoaded: typeof window.Hls === 'function',
                playingDate: pd,
                hlsLatency: (h && typeof h.latency === 'number') ? h.latency : null,
                hlsCount: list.length,
                hlsLowLatency: (h && h.config) ? h.config.lowLatencyMode : null,
                hlsSyncCount: (h && h.config) ? h.config.liveSyncDurationCount : null,
                hlsMaxRate: (h && h.config) ? h.config.maxLiveSyncPlaybackRate : null,
                hlsMode: v.dataset.hlsLatencyMode || '',
                badge: (document.querySelector('#liveState') || {}).textContent || '',
                note: (document.querySelector('#liveHlsNote') || {}).textContent || '',
                mmSegments: segs.length,
                mmParts: 0,
                stalls: window.__mediaStalls || { waiting: 0, stalled: 0, events: [] },
              } : null;
            }"""
        )
        print("VIDEO_STATE " + json.dumps(state, ensure_ascii=False))
        print("HLS_CONFIG " + json.dumps({
            "latencyMode": (state or {}).get("hlsMode"),
            "lowLatencyMode": (state or {}).get("hlsLowLatency"),
            "liveSyncDurationCount": (state or {}).get("hlsSyncCount"),
            "maxLiveSyncPlaybackRate": (state or {}).get("hlsMaxRate"),
        }, ensure_ascii=False))
        stalls = (state or {}).get("stalls") or {"waiting": 0, "stalled": 0}
        print(f"STALL_EVENTS waiting={stalls.get('waiting', 0)} stalled={stalls.get('stalled', 0)} "
              f"events={json.dumps(stalls.get('events', [])[:10], ensure_ascii=False)}")
        print(f"MEDIAMTX_RESPONSES master={mm_hits['master']} segments={mm_hits['segments']}")
        print(f"LATENCY_SAMPLE startup_ms={int(round(startup * 1000))} latency_ms={latency_ms} "
              f"method={latency_method} known_issue={1 if known_issue else 0}")

        check("video 元素存在且唯一", bool(state) and state["count"] == 1)
        check("hls_url 生效（data-hls-src 指向 MediaMTX master）",
              bool(state) and state["hlsActive"] == "1" and "127.0.0.1:8888/live/demo/index.m3u8" in state["hlsSrc"],
              f"hlsActive={state and state['hlsActive']} hlsSrc={state and state['hlsSrc']}")
        check("播放源标记为 mediamtx（非本地切片）",
              bool(state) and state["hlsOrigin"] == "mediamtx",
              f"hlsOrigin={state and state['hlsOrigin']}")
        check("currentTime > 0.5", bool(state) and state["currentTime"] > 0.5,
              f"currentTime={(state or {}).get('currentTime', 0):.2f}")
        check("readyState >= 2", bool(state) and state["readyState"] >= 2,
              f"readyState={(state or {}).get('readyState', 0)}")
        check("video.src 为 MSE blob（hls.js 接管证据）",
              bool(state) and state["src"].startswith("blob:"),
              (state and state["src"][:48]) or "")
        check("页面标注 MediaMTX 推流",
              bool(state) and "HLS 演示流（MediaMTX 推流）" in state["badge"],
              state and state["badge"])
        check("说明文字标注数据源 MediaMTX",
              bool(state) and "MediaMTX" in state["note"],
              (state and state["note"][:60]) or "")
        check("浏览器实际请求了 MediaMTX 切片",
              mm_hits["segments"] >= 1 and bool(state) and (state["mmSegments"] + state["mmParts"]) >= 1,
              f"response_segments={mm_hits['segments']} perf_ts={(state or {}).get('mmSegments', 0)} "
              f"perf_m4s={(state or {}).get('mmParts', 0)}")
        check("hls.js 已加载", bool(state) and state["hlsLoaded"])
        # U21：hls_url（MediaMTX LL-HLS）必须走低延迟模式；本地切片分支不在此脚本覆盖。
        check("LL 模式生效（lowLatencyMode=true, liveSyncDurationCount<=1）",
              bool(state) and state.get("hlsLowLatency") is True
              and (state.get("hlsSyncCount") or 99) <= 1,
              f"lowLatencyMode={(state or {}).get('hlsLowLatency')} "
              f"liveSyncDurationCount={(state or {}).get('hlsSyncCount')}")
        check("LL 追赶速率上限 1.5",
              bool(state) and state.get("hlsMaxRate") == 1.5,
              f"maxLiveSyncPlaybackRate={(state or {}).get('hlsMaxRate')}")
        check("播放期间 currentTime 稳定前进（1.5s 窗口 >=1.0s）", advance_1p5 >= 1.0,
              f"advance_1p5s={advance_1p5}s advance_5p5s={advance}s samples={progress}")
        check("播放期间 readyState 未掉到 <2", min_rs >= 2, f"min_ready_state={min_rs}")
        check("播放期间无明显停顿（6s 窗口 freezes<=1）", freezes <= 1,
              f"freezes={freezes} samples={progress}")
        check("稳态无 stalled 事件", stalls.get("stalled", 0) == 0,
              f"waiting={stalls.get('waiting', 0)} stalled={stalls.get('stalled', 0)} "
              f"events={json.dumps(stalls.get('events', [])[:5], ensure_ascii=False)}")
        check("端到端延迟已量化", latency_ms > 0, f"{latency_ms}ms method={latency_method}")
        check("无 pageerror", not page_errors, f"page_errors={len(page_errors)}")
        check("无 HTTP >=400", not http_errors, f"http_errors={len(http_errors)}")

        SHOTS.parent.mkdir(parents=True, exist_ok=True)
        await page.screenshot(path=str(SHOTS), full_page=True)
        shot_ok = True
        print(f"SHOT {SHOTS}")

        if console_errors:
            print(f"CONSOLE_ERRORS {len(console_errors)}")
            for item in console_errors[:5]:
                print("  ", item)
        if page_errors:
            print(f"PAGE_ERRORS {len(page_errors)}")
            for item in page_errors[:5]:
                print("  ", item)
        if http_errors:
            print(f"HTTP_ERRORS {len(http_errors)}")
            for item in http_errors[:5]:
                print("  ", item)

        await browser.close()
    return shot_ok


def cleanup_mediamtx(keep):
    if keep:
        print(f"KEEP {MM_DIR}")
        return
    resolved = MM_DIR.resolve()
    if resolved != Path("/tmp/mediamtx"):
        raise RuntimeError(f"拒绝删除非预期路径: {resolved}")
    shutil.rmtree(resolved, ignore_errors=True)
    print(f"CLEANUP mediamtx_exists={resolved.exists()} path={resolved}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--clean-mediamtx", action="store_true", help="收尾删除 /tmp/mediamtx（默认保留便于复跑）")
    parser.add_argument("--throttle", action="store_true",
                        help="U22 弱网复跑：CDP 模拟 100ms/1.5Mbps/512kbps（默认关闭）")
    args = parser.parse_args()

    mediamtx = None
    server = None
    ffmpeg = None
    shot_ok = False
    try:
        prepare()
        binary = find_binary()
        print(f"BINARY {binary}")

        mediamtx = subprocess.Popen(
            [str(MM_BIN), str(MM_CFG)], cwd=str(MM_DIR),
            stdout=subprocess.DEVNULL, stderr=(TMP / "mediamtx.log").open("wb"),
            start_new_session=True,
        )
        if not wait_port(8888):
            raise RuntimeError("MediaMTX 8888 未在 20s 内就绪")
        print("MEDIAMTX ready " + HLS_MASTER)

        server = subprocess.Popen(
            [str(binary), "--config", str(TMP / "config.ini"), "--serve"],
            cwd=str(MODULE), stdout=subprocess.DEVNULL,
            stderr=(TMP / "server.log").open("wb"), start_new_session=True,
        )
        if not wait_http():
            raise RuntimeError("30098 服务未在 25s 内就绪")
        print("SERVER ready " + BASE)

        ffmpeg_args = [str(VIDEO) if arg is None else arg for arg in FFMPEG_ARGS]
        ffmpeg = subprocess.Popen(
            ffmpeg_args,
            cwd=str(MODULE), stdout=subprocess.DEVNULL,
            stderr=(TMP / "ffmpeg.log").open("wb"), start_new_session=True,
        )
        t_stream = time.time()
        ok, mediamtx_state = wait_mediamtx_hls(t_stream)
        print(f"MEDIAMTX_FIRST_MASTER_SECONDS {mediamtx_state.get('master_seconds')}")
        print(f"MEDIAMTX_FIRST_EXTINF_SECONDS {mediamtx_state.get('extinf_seconds')} "
              f"(首次出现 #EXTINF；LL-HLS 启动阶段可能是 gap 占位)")
        print(f"MEDIAMTX_FIRST_SEGMENT_SECONDS {mediamtx_state.get('segment_seconds')} "
              f"seg_first={mediamtx_state.get('seg_first')}")
        # 固定「推流开始 → 页面打开」为 20s，保证 3 轮测量条件一致（模拟观众在
        # 主播已开播后进入，此时 LL-HLS 已滚出足够片段，延迟是稳态值而非首片等待）。
        settle = max(0.0, 20.0 - (time.time() - t_stream))
        if settle > 0:
            print(f"SETTLE_SECONDS {settle:.1f}")
            time.sleep(settle)
        # 推流稳定后记录重编码 CPU 代价（ps %cpu 是进程生命周期均值）。
        cpu = subprocess.run(["ps", "-p", str(ffmpeg.pid), "-o", "%cpu=", "--no-headers"],
                             capture_output=True, text=True, encoding="utf-8", errors="replace")
        print(f"FFMPEG_CPU_PERCENT {cpu.stdout.strip() or 'n/a'}")
        check("MediaMTX HLS master+子播放列表+首片可拉", ok,
              json.dumps({k: v for k, v in mediamtx_state.items() if k != "sub_text"}, ensure_ascii=False))
        if not ok:
            raise RuntimeError(f"MediaMTX HLS 未就绪: {mediamtx_state}")
        check("首片 HTTP 200 且非空",
              mediamtx_state.get("segment_status") == 200 and mediamtx_state.get("segment_bytes", 0) > 1024,
              f"bytes={mediamtx_state.get('segment_bytes')}")

        import asyncio
        shot_ok = asyncio.run(run_browser(mediamtx_state, throttle=args.throttle))
        check("截图已生成", shot_ok and SHOTS.is_file(), str(SHOTS))
    except Exception as exc:
        failures.append(f"异常: {exc}")
        print(f"ERROR {type(exc).__name__}: {exc}")
        for name in ("mediamtx.log", "server.log", "ffmpeg.log"):
            log = TMP / name
            if log.is_file():
                print(f"--- {name} tail ---")
                print("\n".join(log.read_text(encoding="utf-8", errors="replace").splitlines()[-15:]))
    finally:
        stop_proc(ffmpeg, "ffmpeg rtmp")
        stop_proc(server, "douyin --serve")
        stop_proc(mediamtx, "mediamtx")
        shutil.rmtree(LIVE_DIR, ignore_errors=True)
        print(f"CLEANUP live_exists={LIVE_DIR.exists()} path={LIVE_DIR}")
        try:
            cleanup_mediamtx(not args.clean_mediamtx)
        except Exception as exc:
            print(f"CLEANUP_ERROR {exc}")

    print(f"checks={checks} failures={len(failures)}")
    if failures:
        print("FAILURES " + "; ".join(failures))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
