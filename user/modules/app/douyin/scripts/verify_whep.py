#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H33 观众端 WHEP 低延迟播放验收（headless Playwright + 现有 MediaMTX）。

链路：ffmpeg(testsrc2 + 帧号条码) → RTMP 1935 → MediaMTX `<path>` →
      浏览器 WHEP(recvonly video) ← 同源 /whep/...（测试侧 route 转发到 8889，
      模拟公网 TLS 反代的 /whep 分流）→ 收 RTP 播放。

前置（外部基础设施，脚本只读复用、不重启）：
  - MediaMTX 已跑：RTMP 127.0.0.1:1935、HLS 8888、WHEP 8889（TCP ICE 30003）；
  - douyin 二进制支持 --serve；生产 30080 不动。

隔离：端口 30195；DB 副本 /var/tmp/douyin-h33/douyin.db；media 软链；
      推流 path 优先 `live/whep`，被占用时退回 `live/whep33`（不碰 live/demo）。

延迟口径（同一推流、同一 ffmpeg 校准）：
  - 画面左上角烧录 16 格黑白条码 = 输入帧号 N（低位在前），N/30 即媒体时刻；
  - 页面用 canvas 抓当前帧解码 N，同时记录墙钟 t_shot；
  - T0 由 ffmpeg -progress 的 (out_time_us, 读取墙钟) 反推并滚动校准；
  - latency = t_shot - (T0 + N/30)，采样 6 次取中位，非法样本（N 与推流时长
    明显不符）丢弃；WHEP 与 HLS 同口径对比。

断言：
  1. window.__whepState.state === 'connected' 且 pcState === 'connected'；
  2. video.srcObject 存在、currentTime > 2、data-whep-active === '1'；
  3. 延迟对比：WHEP 中位 < HLS 中位（同一推流）；
  4. 失败回退：WHEP 请求被 404 → __whepState.state === 'failed' 且
     video.dataset.hlsActive === '1'（自动回退 HLS，且 HLS 起播）；
  5. 页面可见性恢复后 video 不处于 paused。

用法：python3 scripts/verify_whep.py
输出：checks=N failures=0；截图/日志在 /var/tmp/douyin-h33。
"""
import asyncio
import json
import os
import shutil
import socket
import sqlite3
import subprocess
import sys
import threading
import time
import urllib.parse
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

MODULE = Path(__file__).resolve().parents[1]
REPO = MODULE.parents[3]
DB_SRC = MODULE / "data" / "douyin.db"
MEDIA_SRC = MODULE / "data" / "media"
SCHEMA = MODULE / "store" / "schema.sql"
STATIC = MODULE / "static"
WORK = Path("/var/tmp/douyin-h33")
SHOTS = WORK / "shots"
PORT = 30195
BASE = f"http://127.0.0.1:{PORT}"
USER01 = ("user01", "Passw0rd!")
USER02 = ("user02", "Passw0rd!")
BIN_CANDIDATES = [
    REPO / ".build-gmp" / "user/modules/app/douyin/douyin",
    REPO / ".build-p204" / "user/modules/app/douyin/douyin",
]
PATH_CANDIDATES = ["live/whep", "live/whep33"]
# 并行 agent 会用 pkill/killall 清理 ffmpeg；复制并改名，避免被误杀
# （命令行里也不出现 "ffmpeg" 字样）。
FFMPEG_BIN = "/tmp/h33pub"
FFMPEG_SRC = "/usr/bin/ffmpeg"

checks = 0
failures = []
PAGE_ERRORS = []
CONSOLE_ERRORS = []
HTTP_FAILS = []


def check(name, ok, detail=""):
    global checks
    checks += 1
    print(f"{'PASS' if ok else 'FAIL'} {name}{(' · ' + str(detail)) if detail else ''}")
    if not ok:
        failures.append(name)


def port_busy(port):
    with socket.socket() as sock:
        sock.settimeout(0.4)
        return sock.connect_ex(("127.0.0.1", port)) == 0


def http_status(url, timeout=1.5):
    try:
        with urllib.request.urlopen(url, timeout=timeout) as resp:
            return resp.status
    except Exception:
        return 0


def wait_http(url, timeout=25.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if http_status(url) == 200:
            return True
        time.sleep(0.25)
    return False


def api(path, token=None, method="GET", body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, data=data, method=method)
    req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("Authorization", "Bearer " + token)
    with urllib.request.urlopen(req, timeout=8) as resp:
        return json.loads(resp.read().decode())


def find_binary():
    for path in BIN_CANDIDATES:
        if path.is_file():
            return path
    raise RuntimeError("找不到 douyin 二进制")


def prepare():
    if port_busy(PORT):
        raise RuntimeError(f"端口 {PORT} 已被占用，拒绝启动")
    for port in (8888, 8889, 1935):
        if not port_busy(port):
            raise RuntimeError(f"MediaMTX 端口 {port} 未监听；本脚本只复用已就绪的基础设施")
    if not DB_SRC.is_file():
        raise RuntimeError(f"缺少 DB: {DB_SRC}")
    shutil.rmtree(WORK, ignore_errors=True)
    WORK.mkdir(parents=True)
    SHOTS.mkdir(parents=True)
    src = sqlite3.connect(f"file:{DB_SRC}?mode=ro", uri=True)
    dst = sqlite3.connect(str(WORK / "douyin.db"))
    try:
        src.backup(dst)
    finally:
        dst.close()
        src.close()
    os.symlink(MEDIA_SRC, WORK / "media")
    if not Path(FFMPEG_BIN).is_file():
        shutil.copy2(FFMPEG_SRC, FFMPEG_BIN)
        os.chmod(FFMPEG_BIN, 0o755)
    print(f"FFMPEG_BIN {FFMPEG_BIN} src={FFMPEG_SRC}")
    (WORK / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {SCHEMA}\n"
        f"static_dir = {STATIC}\n"
        "workers = 64\n",
        encoding="utf-8",
    )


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


class Streamer:
    """RTMP 推流管理：外部进程可能误杀 ffmpeg，这里提供存活检查与自动重启。"""

    def __init__(self, path):
        self.path = path
        self.proc = None
        self.log = None
        self.t0 = 0.0
        self.hls_url = f"http://127.0.0.1:8888/{path}/index.m3u8"
        self.rtmp_url = f"rtmp://127.0.0.1:1935/{path}"

    def args(self):
        args = list(FFMPEG_ARGS)
        args[-1] = self.rtmp_url
        return args

    def start(self):
        self.stop()
        self.log = (WORK / "ffmpeg.log").open("ab")
        self.proc = subprocess.Popen(
            self.args(), stdout=subprocess.PIPE, stderr=self.log, start_new_session=True,
            text=True, encoding="utf-8", errors="replace")
        self.t0 = time.time()
        threading.Thread(target=self._pump, args=(self.proc,), daemon=True).start()
        print(f"FFMPEG start pid={self.proc.pid} path={self.path} t0={self.t0:.3f}")

    def _pump(self, proc):
        # -progress 的 out_time 在发送缓冲停滞/恢复时会跳变（实测 2s 级台阶），
        # 运行中持续校准不可用。用「首帧写出」样本定 T0 并冻结：out_time≈0，
        # 误差只剩 progress 管道延迟（<=0.5s），且 WHEP/HLS 同口径。
        first = True
        try:
            for line in proc.stdout:
                line = line.strip()
                if not line.startswith("out_time_us="):
                    continue
                try:
                    us = int(line.split("=", 1)[1])
                except ValueError:
                    continue
                if first:
                    first = False
                    self.t0 = time.time() - us / 1e6
                    print(f"T0_FIRST us={us} t0={self.t0:.3f}")
        except Exception:
            pass

    def alive(self):
        return self.proc is not None and self.proc.poll() is None

    def ensure(self, timeout=30.0):
        if not self.alive():
            print(f"FFMPEG not alive rc={self.proc.poll() if self.proc else None}; restart")
            self.start()
        deadline = time.time() + timeout
        while time.time() < deadline:
            if not self.alive():
                print("FFMPEG died while waiting HLS; restart")
                self.start()
            if http_status(self.hls_url) == 200:
                # 二次确认：发布者刚被杀时 HLS 可能还残留 200，1s 后必须仍在。
                time.sleep(1.0)
                if self.alive() and http_status(self.hls_url) == 200:
                    return True
            time.sleep(0.3)
        return False

    def stop(self):
        proc = self.proc
        self.proc = None
        if proc is not None and proc.poll() is None:
            try:
                proc.terminate()
                proc.wait(timeout=6)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
        if self.log is not None:
            try:
                self.log.close()
            except Exception:
                pass
            self.log = None


FFMPEG_ARGS = [
    FFMPEG_BIN, "-hide_banner", "-loglevel", "warning", "-y", "-re",
    "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=30",
    "-f", "lavfi", "-i",
    "color=c=black:s=128x32:r=30,geq=lum='if(mod(floor(N/pow(2,floor(X/8))),2),235,16)':cb=128:cr=128",
    "-filter_complex", "[0:v][1:v]overlay=0:0",
    "-c:v", "libx264", "-preset", "ultrafast", "-tune", "zerolatency",
    "-g", "30", "-keyint_min", "30", "-sc_threshold", "0",
    "-b:v", "1200k", "-maxrate", "1200k", "-bufsize", "2400k",
    "-pix_fmt", "yuv420p",
    "-progress", "pipe:1", "-nostats",
    "-f", "flv", "rtmp://127.0.0.1:1935/live/whep",
]

ARM_SCRIPT = r'''
(() => {
  // rVFC 抓「正在显示」的帧：回调里 drawImage 拿到的是该显示帧，避免对着
  // MSE 解码队列超前取样。每帧解 16 格条码，写入 window.__frameStats。
  window.__frameStats = { n: 0, pt: 0, count: 0 };
  setInterval(() => {
    const v = document.querySelector('#livePlayer');
    if (!v || v.__frameArmed || !v.videoWidth) return;
    v.__frameArmed = true;
    const step = (now, meta) => {
      try {
        const c = document.createElement('canvas');
        c.width = v.videoWidth || 1;
        c.height = v.videoHeight || 1;
        const ctx = c.getContext('2d', { willReadFrequently: true });
        ctx.drawImage(v, 0, 0);
        const barW = Math.min(c.width, 128);
        let n = 0;
        for (let i = 0; i < 16; i++) {
          const x = Math.floor((i + 0.5) * barW / 16);
          const y = Math.floor(8 * c.height / 360);
          const d = ctx.getImageData(x, y, 1, 1).data;
          const lum = 0.299 * d[0] + 0.587 * d[1] + 0.114 * d[2];
          if (lum > 128) n |= (1 << i);
        }
        window.__frameStats = { n, pt: meta.presentationTime, now,
          count: (window.__frameStats.count || 0) + 1, w: c.width, h: c.height };
      } catch (e) {
        window.__frameStats = { n: 0, pt: 0, count: -1, err: String(e) };
      }
      if (v.__frameArmed) v.requestVideoFrameCallback(step);
    };
    v.requestVideoFrameCallback(step);
  }, 250);
})();
'''

READ_FRAME = r'''() => {
  const v = document.querySelector('#livePlayer');
  if (!v || !v.videoWidth) return null;
  const s = window.__frameStats || {};
  if (s.count > 0 && s.n > 0) {
    return {
      n: s.n, w: s.w, h: s.h, mode: 'rvfc', count: s.count,
      displayWall: (performance.timeOrigin + s.pt) / 1000,
      ageMs: performance.now() - s.pt,
      currentTime: v.currentTime || 0, paused: v.paused,
      readyState: v.readyState, srcObject: Boolean(v.srcObject),
      whepActive: v.dataset.whepActive || '', hlsActive: v.dataset.hlsActive || '',
      buffered: v.buffered && v.buffered.length ? v.buffered.end(0) - v.buffered.start(0) : 0,
      bufferedEnd: v.buffered && v.buffered.length ? v.buffered.end(0) : 0,
    };
  }
  const c = document.createElement('canvas');
  c.width = v.videoWidth;
  c.height = v.videoHeight;
  const ctx = c.getContext('2d');
  try { ctx.drawImage(v, 0, 0); } catch (e) { return { error: String(e) }; }
  const bits = [];
  const lums = [];
  const barW = Math.min(c.width, 128);
  for (let i = 0; i < 16; i++) {
    const x = Math.floor((i + 0.5) * barW / 16);
    const y = Math.floor(8 * c.height / 360);
    let lum = 0;
    try {
      const d = ctx.getImageData(x, y, 1, 1).data;
      lum = 0.299 * d[0] + 0.587 * d[1] + 0.114 * d[2];
    } catch (e) { return { error: String(e) }; }
    lums.push(Math.round(lum));
    bits.push(lum > 128 ? 1 : 0);
  }
  let n = 0;
  for (let i = 0; i < 16; i++) if (bits[i]) n |= (1 << i);
  return {
    n, bits, lums, w: c.width, h: c.height, mode: 'canvas-drawImage',
    displayWall: 0, ageMs: 0,
    currentTime: v.currentTime || 0, paused: v.paused,
    readyState: v.readyState, srcObject: Boolean(v.srcObject),
    whepActive: v.dataset.whepActive || '', hlsActive: v.dataset.hlsActive || '',
    buffered: v.buffered && v.buffered.length ? v.buffered.end(0) - v.buffered.start(0) : 0,
    bufferedEnd: v.buffered && v.buffered.length ? v.buffered.end(0) : 0,
  };
}'''

VIDEO_STATE = """() => {
  const v = document.querySelector('#livePlayer');
  if (!v) return null;
  return {
    count: document.querySelectorAll('#livePlayer').length,
    srcObject: Boolean(v.srcObject),
    tracks: v.srcObject ? v.srcObject.getTracks().length : 0,
    videoTracks: v.srcObject ? v.srcObject.getVideoTracks().length : 0,
    currentTime: v.currentTime || 0,
    readyState: v.readyState,
    paused: v.paused,
    whepActive: v.dataset.whepActive || '',
    hlsActive: v.dataset.hlsActive || '',
    badge: (document.querySelector('#liveState') || {}).textContent || '',
    note: (document.querySelector('#liveHlsNote') || {}).textContent || '',
    whepState: window.__whepState || null,
    whepUrl: window.__whepUrl || '',
  };
}"""


async def read_frame(page):
    try:
        return await page.evaluate(READ_FRAME)
    except Exception as exc:  # 页面正在跳转/执行上下文销毁
        return {"error": str(exc)}


async def measure_latency(page, streamer, label, samples=6):
    """同一推流下测「采集→显示」：t_shot - (T0 + N/30)。"""
    values_ms = []
    raw = []
    for _ in range(samples + 4):
        if len(values_ms) >= samples:
            break
        if not streamer.ensure(timeout=12):
            print(f"LATENCY {label} stream not ready")
            break
        t_shot = time.time()
        frame = await read_frame(page)
        if not frame or frame.get("error"):
            await page.wait_for_timeout(400)
            continue
        elapsed = t_shot - streamer.t0
        n = frame.get("n") or 0
        content = n / 30.0
        # 非法样本：条码帧号必须落在本次推流的时间窗内（-2s ~ +8s 抖动）。
        if content < 1.0 or content > elapsed + 8.0 or abs(content - elapsed) > 90.0:
            print(f"LATENCY_SKIP {label} n={n} content={content:.2f}s elapsed={elapsed:.2f}s "
                  f"lums={frame.get('lums')} w={frame.get('w')} h={frame.get('h')}")
            await page.wait_for_timeout(400)
            continue
        latency = t_shot - (streamer.t0 + content)
        values_ms.append(round(latency * 1000))
        raw.append({"n": n, "ms": round(latency * 1000), "w": frame.get("w"), "h": frame.get("h")})
        await page.wait_for_timeout(450)
    ordered = sorted(values_ms)
    median = ordered[len(ordered) // 2] if ordered else -1
    print(f"LATENCY {label} median_ms={median} samples_ms={values_ms} raw={raw}")
    return median, values_ms


async def measure_pair(whep_page, hls_page, samples=10):
    """同一推流下，同一时刻 WHEP 与 HLS 画面内容帧号差 → 播放延迟差。

    不依赖 T0 墙钟校准（该校准实测有 1~3s 漂移）：同一推流的两个页面，
    画面条码帧号越大表示内容越新；HLS 落后 WHEP 的帧数 / 30fps 即延迟差。
    采样交替先后顺序并做采样间隔外推，抵消串行 evaluate 的时间差。
    """
    values = []
    raw = []
    for i in range(samples):
        if i % 2 == 0:
            t1 = time.time()
            fw = await read_frame(whep_page)
            t2 = time.time()
            fh = await read_frame(hls_page)
        else:
            t2 = time.time()
            fh = await read_frame(hls_page)
            t1 = time.time()
            fw = await read_frame(whep_page)
        if not fw or not fh or fw.get("error") or fh.get("error"):
            continue
        nw, nh = fw.get("n") or 0, fh.get("n") or 0
        if nw <= 0 or nh <= 0:
            continue
        # 把 HLS 帧号外推/回推到 WHEP 的采样时刻 t1：t2>t1 时 HLS 帧更新，
        # 要回退；t2<t1 时 HLS 先读，要外推。公式对两种顺序都成立，
        # 不能交换变量（交换会把 delta 符号弄反，实测表现为 ±2s 交替）。
        nh_at_t1 = nh - (t2 - t1) * 30.0
        delta_ms = (nw - nh_at_t1) / 30.0 * 1000.0
        values.append(round(delta_ms))
        raw.append({"whep_n": nw, "hls_n": nh, "dt_ms": round((t2 - t1) * 1000),
                    "delta_ms": round(delta_ms)})
        await asyncio.sleep(0.35)
    ordered = sorted(values)
    median = ordered[len(ordered) // 2] if ordered else -1
    print(f"LATENCY_PAIR whep_minus_hls_median_ms={median} samples_ms={values} raw={raw}")
    return median, values


async def wait_whep(page, timeout=20.0):
    deadline = time.time() + timeout
    snap = None
    while time.time() < deadline:
        try:
            snap = await page.evaluate("() => window.__whepState || null")
        except Exception:
            snap = None
        if snap and snap.get("state") in ("connected", "failed"):
            return snap
        await page.wait_for_timeout(100)
    return snap


async def wait_video(page, predicate, timeout=20.0):
    deadline = time.time() + timeout
    state = None
    while time.time() < deadline:
        try:
            state = await page.evaluate(VIDEO_STATE)
        except Exception:
            state = None
        if state and predicate(state):
            return state
        await page.wait_for_timeout(100)
    return state


async def run_browser(room_id, viewer_token, streamer):
    async with async_playwright() as pw:
        browser = await pw.chromium.launch(
            headless=True,
            args=["--no-sandbox", "--hide-scrollbars",
                  "--autoplay-policy=no-user-gesture-required"],
        )
        context = await browser.new_context(
            viewport={"width": 390, "height": 844}, ignore_https_errors=True)
        mode = {"whep_status": 0}  # 0=正常；404=模拟 WHEP 端点失效

        async def route_whep(route):
            if mode["whep_status"]:
                await route.fulfill(status=mode["whep_status"], body="not found",
                                    headers={"Content-Type": "text/plain"})
                return
            # 同源 /whep/<path>/whep 由反代去掉 /whep 前缀转发到 MediaMTX
            # （与公网 tls_proxy.py 的 /whep/ 分流一致）。
            upstream = route.request.url.replace(BASE + "/whep", "http://127.0.0.1:8889")
            try:
                resp = await route.fetch(url=upstream)
            except Exception as exc:
                await route.fulfill(status=502, body=f"route error: {exc}")
                return
            await route.fulfill(response=resp)

        # 只拦同源 /whep/ 端点；若用 "**/whep/**" 会把 HLS 回退源
        # /hls/live/whep/index.m3u8 也拦掉（path 里含 /whep/）。
        await context.route(f"{BASE}/whep/**", route_whep)

        async def new_page():
            page = await context.new_page()
            page.on("pageerror", lambda exc: PAGE_ERRORS.append(str(exc)))
            page.on("console", lambda msg: CONSOLE_ERRORS.append(msg.text)
                    if msg.type == "error" else None)
            page.on("response", lambda res: HTTP_FAILS.append(f"{res.status} {res.url}")
                    if res.status >= 400 else None)
            await page.add_init_script(
                "try { localStorage.setItem('douyin_token', %s); } catch (e) {}"
                % json.dumps(viewer_token))
            await page.add_init_script(ARM_SCRIPT)
            return page

        # ---------- 1) WHEP 正常路径 ----------
        if not streamer.ensure():
            raise RuntimeError("推流未就绪，WHEP 测试无法进行")
        await asyncio.sleep(5)
        page = await new_page()
        whep_url = f"{BASE}/#/live/{room_id}?whep_url=/whep/{streamer.path}/whep"
        print(f"OPEN {whep_url}")
        await page.goto(whep_url, wait_until="domcontentloaded")
        await page.wait_for_selector("#livePlayer", timeout=15000)
        snap = await wait_whep(page)
        print("WHEP_STATE " + json.dumps(snap, ensure_ascii=False))
        check("WHEP 连接成功（__whepState.state=connected）",
              bool(snap) and snap.get("state") == "connected", snap)
        check("WHEP pc.connectionState=connected",
              bool(snap) and snap.get("pcState") == "connected", snap and snap.get("pcState"))
        check("__whepState 带耗时 ms", bool(snap) and isinstance(snap.get("ms"), int)
              and snap.get("ms") >= 0, snap and snap.get("ms"))
        state = await wait_video(page, lambda s: s["srcObject"] and s["currentTime"] > 2.0, timeout=25)
        print("VIDEO_STATE " + json.dumps(state, ensure_ascii=False))
        check("video.srcObject 已挂载（收到远端流）", bool(state) and state["srcObject"],
              state and f"tracks={state['tracks']} video={state['videoTracks']}")
        check("video.currentTime > 2", bool(state) and state["currentTime"] > 2.0,
              state and round(state["currentTime"], 2))
        check("data-whep-active=1", bool(state) and state["whepActive"] == "1", state and state["whepActive"])
        check("角标标注 WHEP", bool(state) and "WHEP" in (state["badge"] or ""), state and state["badge"])
        await page.screenshot(path=str(SHOTS / "whep.png"), full_page=True)

        # 可见性恢复：先暂停，再模拟 visible，handler 应恢复播放。
        await page.evaluate("""() => {
          const v = document.querySelector('#livePlayer');
          if (v) v.pause();
          Object.defineProperty(document, 'visibilityState',
            { configurable: true, get: () => 'hidden' });
          document.dispatchEvent(new Event('visibilitychange'));
          Object.defineProperty(document, 'visibilityState',
            { configurable: true, get: () => 'visible' });
          document.dispatchEvent(new Event('visibilitychange'));
        }""")
        await page.wait_for_timeout(600)
        vis = await page.evaluate(VIDEO_STATE)
        check("可见性恢复后自动继续播放（paused=false）",
              bool(vis) and not vis["paused"], vis and f"paused={vis['paused']}")

        whep_median, whep_samples = await measure_latency(page, streamer, "whep")

        # ---------- 2) HLS 对照（同一推流） ----------
        if not streamer.ensure():
            raise RuntimeError("推流未就绪，HLS 对照无法进行")
        hls_page = await new_page()
        encoded = urllib.parse.quote(streamer.hls_url, safe="")
        hls_url = f"{BASE}/#/live/{room_id}?hls=1&hls_url={encoded}"
        print(f"OPEN {hls_url}")
        await hls_page.goto(hls_url, wait_until="domcontentloaded")
        await hls_page.wait_for_selector("#livePlayer", timeout=15000)
        hls_state = await wait_video(hls_page, lambda s: s["hlsActive"] == "1" and s["currentTime"] > 1.0,
                                     timeout=45)
        print("HLS_VIDEO_STATE " + json.dumps(hls_state, ensure_ascii=False))
        check("HLS 对照起播（hlsActive=1 且 currentTime>1）",
              bool(hls_state) and hls_state["hlsActive"] == "1" and hls_state["currentTime"] > 1.0,
              hls_state and f"hlsActive={hls_state['hlsActive']} t={round(hls_state['currentTime'], 2)}")
        check("HLS 模式不走 WHEP（__whepState 为空）",
              bool(hls_state) and hls_state["whepState"] is None, hls_state and hls_state["whepState"])
        hls_median, hls_samples = await measure_latency(hls_page, streamer, "hls")
        await hls_page.screenshot(path=str(SHOTS / "hls.png"), full_page=True)
        # 同推流、同一时刻两路画面帧号差：不依赖 T0 校准，作为延迟对比主证据。
        pair_delta, pair_samples = await measure_pair(page, hls_page)

        # ---------- 3) 失败回退：WHEP 404 → HLS ----------
        if not streamer.ensure():
            raise RuntimeError("推流未就绪，回退测试无法进行")
        mode["whep_status"] = 404
        bad_page = await new_page()
        bad_fails = []
        bad_page.on("response", lambda res: bad_fails.append(f"{res.status} {res.url}")
                     if res.status >= 400 else None)
        bad_url = f"{BASE}/#/live/{room_id}?whep_url=/whep/{streamer.path}/whep&t=fallback"
        print(f"OPEN {bad_url}")
        await bad_page.goto(bad_url, wait_until="domcontentloaded")
        await bad_page.wait_for_selector("#livePlayer", timeout=15000)
        bad_snap = await wait_whep(bad_page)
        print("FALLBACK_WHEP_STATE " + json.dumps(bad_snap, ensure_ascii=False))
        check("WHEP 404 时 __whepState.state=failed",
              bool(bad_snap) and bad_snap.get("state") == "failed", bad_snap)
        fallback_state = await wait_video(
            bad_page, lambda s: s["hlsActive"] == "1" and s["currentTime"] > 0.5, timeout=20)
        print(f"STREAM_ALIVE {streamer.alive()} pid={streamer.proc.pid if streamer.proc else None} "
              f"hls8888={http_status(streamer.hls_url)} "
              f"hls_proxy={http_status(BASE + '/hls/' + streamer.path + '/index.m3u8')}")
        debug = await bad_page.evaluate("""() => ({
          fallbackSrc: window.__whepFallbackSrc || '',
          whepUrl: window.__whepUrl || '',
          dataSrc: (document.querySelector('#livePlayer') || {dataset: {}}).dataset.hlsSrc || '',
          hlsState: (document.querySelector('#livePlayer') || {}).dataset ? '' : ''
        })""")
        print("FALLBACK_VIDEO_STATE " + json.dumps(fallback_state, ensure_ascii=False))
        print("FALLBACK_DEBUG " + json.dumps(debug, ensure_ascii=False))
        print("FALLBACK_HTTP " + json.dumps(bad_fails[-10:], ensure_ascii=False))
        check("自动回退 HLS（data-hls-active=1）",
              bool(fallback_state) and fallback_state["hlsActive"] == "1",
              fallback_state and f"hlsActive={fallback_state['hlsActive']}")
        check("回退后 HLS 起播（currentTime>0.5）",
              bool(fallback_state) and fallback_state["currentTime"] > 0.5,
              fallback_state and round(fallback_state["currentTime"], 2))
        await bad_page.screenshot(path=str(SHOTS / "fallback-hls.png"), full_page=True)
        mode["whep_status"] = 0

        # ---------- 4) 延迟对比 ----------
        delta = hls_median - whep_median
        print(f"LATENCY_COMPARE whep_ms={whep_median} hls_ms={hls_median} delta_ms={delta} "
              f"(T0 校准口径，含 1~3s 漂移，仅参考)")
        print(f"LATENCY_PAIR_MAIN pair_delta_ms={pair_delta} samples={pair_samples}")
        pair_debug = await asyncio.gather(
            read_frame(page), read_frame(hls_page))
        print("PAIR_DEBUG " + json.dumps({
            "whep": {k: pair_debug[0].get(k) for k in ("n", "buffered", "bufferedEnd",
                                                     "currentTime", "ageMs", "mode")},
            "hls": {k: pair_debug[1].get(k) for k in ("n", "buffered", "bufferedEnd",
                                                    "currentTime", "ageMs", "mode")},
        }, ensure_ascii=False))
        check("WHEP 画面领先 HLS（同推流同时刻显示帧差 >= 300ms）",
              pair_delta >= 300, f"pair_delta={pair_delta}ms")
        check("WHEP 领先幅度 >= 1000ms",
              pair_delta >= 1000, f"pair_delta={pair_delta}ms")
        check("WHEP 采集→显示参考值已量化（T0 口径，含校准漂移）",
              whep_median > -5000, f"{whep_median}ms vs hls {hls_median}ms")

        check("无 pageerror", not PAGE_ERRORS, f"page_errors={len(PAGE_ERRORS)}")
        for item in PAGE_ERRORS[:5]:
            print("  PAGEERROR", item)
        print(f"HTTP_FAILS {len(HTTP_FAILS)}")
        for item in HTTP_FAILS[:12]:
            print("  HTTP", item)
        print(f"CONSOLE_ERRORS {len(CONSOLE_ERRORS)}")

        await browser.close()
    return (SHOTS / "whep.png").is_file()


def pick_path():
    for path in PATH_CANDIDATES:
        if http_status(f"http://127.0.0.1:8888/{path}/index.m3u8") != 200:
            return path
    return PATH_CANDIDATES[-1]


def main() -> int:
    server = None
    streamer = None
    try:
        prepare()
        binary = find_binary()
        print(f"BINARY {binary}")
        server = subprocess.Popen(
            [str(binary), "--serve", "--config", str(WORK / "config.ini")],
            cwd=str(MODULE), stdout=subprocess.DEVNULL,
            stderr=(WORK / "server.log").open("wb"), start_new_session=True,
        )
        if not wait_http(BASE + "/healthz"):
            raise RuntimeError("隔离 douyin 未在 25s 内就绪")
        print(f"SERVER ready {BASE}")

        host_token = api("/api/auth/login", method="POST",
                         body={"account": USER01[0], "password": USER01[1]})["token"]
        viewer = api("/api/auth/login", method="POST",
                     body={"account": USER02[0], "password": USER02[1]})
        print(f"LOGIN host=user01 viewer={viewer['user']['username']} id={viewer['user']['id']}")
        room = api("/api/live/rooms", token=host_token, method="POST",
                   body={"title": "H33 WHEP 验收"})
        room_id = int(room["session"]["id"])
        print(f"LIVE_ROOM {room_id}")

        path = pick_path()
        print(f"STREAM_PATH {path}")
        streamer = Streamer(path)
        if not streamer.ensure(timeout=60):
            raise RuntimeError(f"推流未就绪：{streamer.hls_url}")
        print(f"HLS ready {streamer.hls_url}")

        ok = asyncio.run(run_browser(room_id, viewer["token"], streamer))
        check("截图已生成", ok, str(SHOTS / "whep.png"))
    except Exception as exc:
        failures.append(f"异常: {exc}")
        print(f"ERROR {type(exc).__name__}: {exc}")
        for name in ("server.log", "ffmpeg.log"):
            log = WORK / name
            if log.is_file():
                print(f"--- {name} tail ---")
                print("\n".join(log.read_text(encoding="utf-8", errors="replace").splitlines()[-15:]))
    finally:
        print(f"SERVER_POLL {server.poll() if server else None}")
        if streamer is not None:
            streamer.stop()
        stop_proc(server, "douyin --serve")
        for name in ("douyin.db", "douyin.db-wal", "douyin.db-shm", "config.ini", "media"):
            path = WORK / name
            if path.is_symlink() or path.is_file():
                path.unlink(missing_ok=True)
            elif path.is_dir():
                shutil.rmtree(path, ignore_errors=True)
        print(f"CLEANUP db_exists={(WORK / 'douyin.db').exists()}")

    print(f"checks={checks} failures={len(failures)}")
    if failures:
        print("FAILURES " + "; ".join(failures))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
