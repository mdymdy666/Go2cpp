#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""抖音直播性能基线（H32）：A 端到端延迟 / B 首帧 / C 观众并发 / D 后端接口 / E 弹幕渲染。

设计原则
  - 只读产品代码；测量全部落在隔离实例（默认 30193 + /var/tmp/douyin-h32 的 DB 副本），
    推流 path 用 live/bench，不碰用户直播 live/demo；
  - 可一键复跑：30193 未启动时脚本自动拉起隔离实例（DB 副本 + 配置自动准备），
    结束后自动结束房间/停推流/清理 bench 切片；已在跑则复用；
  - 每项指标都输出原始样本（JSON）+ 终端表格，失败如实计入 failures，不吞。

五项的测量口径
  A 采集→显示：ffmpeg -re 推 640x360@30（画面烧录 %{localtime:%T}），
    t0 取 ffmpeg -progress 首个 out_time_us>0 反推的「PTS=0 墙钟」；
    单观众 page 读 video.currentTime（=流 PTS）与 hls.latency，逐秒采样：
      end_to_end = t_shot - t0 - currentTime   （即 H8 T4 的截图 PTS 法）
    t0 误差 ≤0.1s（-stats_period 0.1），报告按此口径。
  B 首帧：新 context goto 直播间 → video.currentTime>0 且 !paused 的耗时，3 次取中位。
  C 并发：N 个独立 context 同时 goto + 等 currentTime>2；并发窗口内每 200ms
    请求 /api/live/rooms 记 P99；同时每 500ms 探 30080/healthz（不影响生产），
    每 200ms 读隔离实例 /proc/<pid>/status Threads。H36 起默认三档 10/50/100，
    100 档用独立实例（30196 + 副本 DB + live/bench100）跑，断言「线程数不随
    观众数线性增长」。
  D 接口：/api/live/rooms、/api/live/:id、/api/live/:id/messages 各 50 次顺序请求，
    最近秩 P50/P99。
  E 弹幕：user02 在前端 UI 连发 100 条；匿名观众页 MutationObserver 统计
    #liveChat 节点数与 100 条渲染跨度（2s 轮询批量）。

H34 入站 A/B（--ingest {rtmp,whip,both}；--only-a 只跑 A）
  RTMP 走 ffmpeg 720p@30 -> 1935（默认 live/ab-rtmp）；WHIP 走 Playwright 页内
  canvas.captureStream(30) + RTCPeerConnection -> 8889 的 /live/ab-whip/whip；
  两组都抓 8888 index.m3u8 原文数 #EXT-X-GAP。默认 --ingest rtmp 保持 H32 兼容。

用法（仓库根目录）
  python3 scripts/bench_live.py
  python3 scripts/bench_live.py --concurrency 10,50,100 --api-rounds 50 --chat 100
  python3 scripts/bench_live.py --only-c --port 30196 --base http://127.0.0.1:30196 \
      --runtime-dir /var/tmp/douyin-h36 --path live/bench100   # 只跑 C（H36 100 档）
  python3 scripts/bench_live.py --no-start        # 复用已启动的 30193
  python3 scripts/bench_live.py --concurrency 10  # 快速冒烟
输出：终端五项表格 + checks=N failures=0 + /var/tmp/douyin-h32/bench-live-result.json
退出码：0 全过；1 有失败项。
"""

import argparse
import asyncio
import json
import math
import multiprocessing
import os
import queue
import shutil
import socket
import sqlite3
import statistics
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from datetime import datetime, timezone
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

REPO = Path(__file__).resolve().parents[1]
APP = REPO / "user/modules/app/douyin"
DEFAULT_BINARY = REPO / ".build-gmp/user/modules/app/douyin/douyin"
DEFAULT_RUNTIME = Path("/var/tmp/douyin-h32")
DEFAULT_BASE = "http://127.0.0.1:30193"
DEFAULT_PATH = "live/bench"
DEFAULT_RTMP_PATH = "live/ab-rtmp"
DEFAULT_WHIP_PATH = "live/ab-whip"
WHIP_BASE = "http://127.0.0.1:8889"
DEFAULT_VIDEO = "1280x720"
PROD_HEALTHZ = "http://127.0.0.1:30080/healthz"
PASSWORD = "Passw0rd!"
USER_HOST = "user01"
USER_CHAT = "user02"

# 前端 hls.js 实例捕获：hls.min.js 是 UMD，最终赋值 window.Hls；setter 里换成 Proxy，
# 记录每个 new Hls(...) 的实例，供读 latency。
HLS_HOOK_JS = r"""
(() => {
  let real = window.Hls;
  window.__hlsInstances = [];
  const wrap = (v) => {
    if (!v || !v.prototype || v.__h32wrapped) return v;
    const W = new Proxy(v, {
      construct(t, args, nt) {
        if (window.__h34HlsExtra) {
          args[0] = Object.assign({}, args[0] || {}, window.__h34HlsExtra);
        }
        const inst = Reflect.construct(t, args, nt);
        window.__hlsInstances.push(inst);
        window.__hlsLast = inst;
        return inst;
      },
    });
    try { W.__h32wrapped = true; } catch (e) {}
    return W;
  };
  real = wrap(real);
  try {
    Object.defineProperty(window, 'Hls', {
      configurable: true, enumerable: true,
      get() { return real; },
      set(v) { real = wrap(v); },
    });
  } catch (e) { window.__h32HookError = String(e); }
})();
"""

# A 的「截图 PTS 法」自动读数：推流画面顶部铺黑条 + 白色滑块，
# 滑块 x = mod(媒体时间, 30s) * (640/30)，周期 30s；页面 canvas 抓当前显示帧，
# 找白块中心 → 媒体时间小数（精度 1 px ≈ 0.047s）。
PTS_JS = r"""
() => {
  const v = document.querySelector('#livePlayer');
  const h = window.__hlsLast;
  const info = {ct: v ? v.currentTime : -1, lat: h ? h.latency : null,
                paused: v ? v.paused : null, ready: v ? v.readyState : -1,
                videoW: v ? v.videoWidth : 0, mediaMod: null, hookErr: window.__h32HookError || ''};
  if (!v || !v.videoWidth) return info;
  const W = v.videoWidth, H = v.videoHeight;
  const c = document.createElement('canvas');
  c.width = W; c.height = H;
  const ctx = c.getContext('2d', {willReadFrequently: true});
  ctx.drawImage(v, 0, 0, W, H);
  const y = Math.max(1, Math.round(H * 0.965));
  const data = ctx.getImageData(0, y, W, 1).data;
  let s = -1, e = -1;
  for (let x = 0; x < W; x++) {
    const i = x * 4;
    const white = data[i] > 180 && data[i+1] > 180 && data[i+2] > 180;
    if (white) { if (s < 0) s = x; e = x; }
  }
  // drawtext 的 x 就是媒体时间对应的位置（左边缘），不能取块中心，否则多算半块。
  if (s >= 0) info.mediaMod = (s + 0.5) / (W / 30.0);
  return info;
}
"""

WHIP_PUSH_JS = r"""
async (cfg) => {
  const W = cfg.width, H = cfg.height, FPS = cfg.fps;
  const canvas = document.createElement('canvas');
  canvas.width = W; canvas.height = H;
  const ctx = canvas.getContext('2d');
  const startPerf = performance.now();
  const epoch0 = Date.now() / 1000;
  const barH = Math.max(36, Math.round(H * 0.055));
  let frames = 0;
  const paint = () => {
    const mt = (performance.now() - startPerf) / 1000;
    const g = ctx.createLinearGradient(0, 0, W, H);
    g.addColorStop(0, '#1d2b3a'); g.addColorStop(1, '#4a2f22');
    ctx.fillStyle = g; ctx.fillRect(0, 0, W, H);
    ctx.fillStyle = 'rgba(255,255,255,0.22)';
    ctx.fillRect(((mt * 180) % (W + 240)) - 120, barH, 5, H - barH);
    ctx.fillStyle = '#fff';
    ctx.font = 'bold ' + Math.round(H * 0.12) + 'px monospace';
    ctx.fillText('H34 WHIP ' + mt.toFixed(2) + 's', 40, Math.round(H * 0.32));
    ctx.fillStyle = '#9fe8ff';
    ctx.font = 'bold ' + Math.round(H * 0.055) + 'px monospace';
    ctx.fillText(new Date().toISOString().slice(11, 23) + '  ' + W + 'x' + H + '@' + FPS,
                 40, Math.round(H * 0.32) + Math.round(H * 0.09));
    ctx.fillStyle = '#000'; ctx.fillRect(0, H - barH, W, barH);
    ctx.fillStyle = '#fff';
    ctx.fillRect(((mt % 30) / 30) * W, H - barH, 24, barH);
    frames += 1;
  };
  paint();
  const timer = setInterval(paint, 1000 / FPS);
  const stream = canvas.captureStream(FPS);
  const track = stream.getVideoTracks()[0];
  const pc = new RTCPeerConnection({iceServers: []});
  const trans = pc.addTransceiver(track, {
    direction: 'sendonly',
    sendEncodings: [{maxBitrate: 1500000, maxFramerate: 30}],
  });
  // MediaMTX 的 HLS 只封装 H264/H265/AV1/VP9；浏览器默认协商 VP8 会让 HLS muxer
  // 以「unsupported codec」直接销毁，故显式把 H264（+rtx）排到最前。
  const caps = RTCRtpSender.getCapabilities('video');
  const h264 = (caps.codecs || []).filter(
    (c) => /H264$/.test(c.mimeType) || /rtx$/.test(c.mimeType));
  if (h264.length) trans.setCodecPreferences(h264);
  const offer = await pc.createOffer();
  await pc.setLocalDescription(offer);
  await new Promise((resolve) => {
    if (pc.iceGatheringState === 'complete') return resolve();
    const t = setTimeout(resolve, 4000);
    pc.addEventListener('icegatheringstatechange', () => {
      if (pc.iceGatheringState === 'complete') { clearTimeout(t); resolve(); }
    });
  });
  let resp;
  try {
    resp = await fetch(cfg.whipUrl, {
      method: 'POST',
      headers: {'Content-Type': 'application/sdp'},
      body: pc.localDescription.sdp,
    });
  } catch (e) {
    clearInterval(timer);
    return {ok: false, err: 'fetch: ' + String(e)};
  }
  const answer = await resp.text();
  if (!resp.ok) {
    clearInterval(timer);
    return {ok: false, status: resp.status, body: answer.slice(0, 300)};
  }
  await pc.setRemoteDescription({type: 'answer', sdp: answer});
  const deadline = Date.now() + 10000;
  while (pc.connectionState !== 'connected' && Date.now() < deadline) {
    await new Promise((r) => setTimeout(r, 100));
  }
  window.__h34Whip = {
    pc, stream, timer, startPerf, epoch0, width: W, height: H,
    getFrames: () => frames, getState: () => pc.connectionState,
  };
  return {ok: true, status: resp.status, epoch0, pcState: pc.connectionState,
          iceState: pc.iceConnectionState, answerLen: answer.length,
          frames, canvas: [W, H]};
}
"""

CHAT_OBSERVER_JS = r"""
(() => {
  const chat = document.querySelector('#liveChat');
  if (!chat) return {ok: false};
  window.__chatEvents = [];
  window.__chatObserver = new MutationObserver((muts) => {
    for (const m of muts) {
      if (m.addedNodes && m.addedNodes.length) {
        window.__chatEvents.push({t: performance.now(), n: m.addedNodes.length});
      }
    }
  });
  window.__chatObserver.observe(chat, {childList: true});
  return {ok: true, initial: chat.children.length};
})();
"""


# ---------------------------------------------------------------- 基础设施

def now_iso() -> str:
    return datetime.now(timezone.utc).astimezone().isoformat(timespec="seconds")


def http_json(method: str, url: str, body=None, token=None, timeout=15.0):
    data = None if body is None else json.dumps(body).encode("utf-8")
    req = urllib.request.Request(url, data=data, method=method)
    req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("Authorization", "Bearer " + token)
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        raw = resp.read()
    return json.loads(raw) if raw else {}


def http_status(url: str, timeout=5.0) -> int:
    req = urllib.request.Request(url, method="GET")
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.status


def pct(values, p: float) -> float:
    """最近秩百分位：index = ceil(p*n)-1。"""
    if not values:
        return float("nan")
    ordered = sorted(values)
    idx = max(0, min(len(ordered) - 1, math.ceil(p / 100.0 * len(ordered)) - 1))
    return ordered[idx]


def parse_size(text: str):
    try:
        w, h = str(text).lower().split("x", 1)
        w, h = int(w), int(h)
        if w >= 320 and h >= 240:
            return w, h
    except Exception:  # noqa: BLE001
        pass
    raise SystemExit(f"非法 --video-size {text!r}（期望 WxH，如 1280x720）")


def fmt_ms(value) -> str:
    return "—" if value is None or (isinstance(value, float) and math.isnan(value)) else f"{value:.1f}"


def port_open(host: str, port: int) -> bool:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.settimeout(0.5)
        return s.connect_ex((host, port)) == 0


def find_server_pid(args, proc):
    """定位隔离实例 pid：本脚本启动时用 proc.pid；复用已有实例时按 --config 匹配
    /proc/<pid>/cmdline。返回 None 表示找不到（线程采样会记失败，不静默通过）。"""
    if proc is not None:
        return proc.pid
    target = os.path.abspath(str(args.config))
    for entry in Path("/proc").iterdir():
        if not entry.name.isdigit():
            continue
        try:
            raw = (entry / "cmdline").read_bytes()
        except OSError:
            continue
        parts = [p.decode("utf-8", "replace") for p in raw.split(b"\0") if p]
        if not parts or Path(parts[0]).name != "douyin":
            continue
        try:
            idx = parts.index("--config")
        except ValueError:
            continue
        if idx + 1 < len(parts) and os.path.abspath(parts[idx + 1]) == target:
            return int(entry.name)
    return None


def _rooms_probe_worker(url, interval, stop_event, out_queue):
    """独立进程探针（H37）：每 interval 秒 GET 一次 rooms，把延迟（ms）写入队列。

    bench 主进程的 api_poller 与 100 个 Playwright context 共享 asyncio 事件循环
    与 GIL，100 观众起播时会把客户端排队算进 rooms P99（实测同窗口 in-process
    333ms 而服务端处理 <7ms）。spawn 出的独立进程与压测客户端隔离，测到的才是
    服务端 SLA。
    """
    import http.client
    from urllib.parse import urlsplit
    parts = urlsplit(url)
    host, port = parts.hostname, parts.port or 80
    path = parts.path + ("?" + parts.query if parts.query else "")
    while not stop_event.is_set():
        t = time.time()
        try:
            conn = http.client.HTTPConnection(host, port, timeout=5)
            conn.request("GET", path)
            resp = conn.getresponse()
            resp.read()
            conn.close()
            out_queue.put((time.time() - t) * 1000.0)
        except Exception:  # noqa: BLE001
            out_queue.put(float("nan"))
        stop_event.wait(interval)


def read_threads(pid):
    """读 /proc/<pid>/status 的 Threads；用于断言线程数不随观众数线性增长。"""
    if not pid:
        return None
    try:
        with open(f"/proc/{pid}/status", encoding="utf-8") as fh:
            for line in fh:
                if line.startswith("Threads:"):
                    return int(line.split()[1])
    except (OSError, ValueError):
        return None
    return None


def wait_health(base: str, timeout: float) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            if http_status(base + "/healthz", timeout=2) == 200:
                return True
        except Exception:  # noqa: BLE001
            pass
        time.sleep(0.2)
    return False


def prepare_data(args) -> None:
    """DB 一致性副本（sqlite online backup，只读源）+ media 软链 + 隔离配置。"""
    data_dir = Path(args.data_dir)
    data_dir.mkdir(parents=True, exist_ok=True)
    db = data_dir / "douyin.db"
    if args.refresh_db or not db.exists():
        src_path = Path(args.prod_db)
        if not src_path.exists():
            raise SystemExit(f"生产 DB 不存在：{src_path}")
        if db.exists():
            db.unlink()
        src = sqlite3.connect(f"file:{src_path}?mode=ro", uri=True)
        dst = sqlite3.connect(str(db))
        with dst:
            src.backup(dst)
        src.close()
        dst.close()
        print(f"[setup] DB 副本 {db} ({db.stat().st_size} B) <- {src_path}")
    media = data_dir / "media"
    if not media.exists():
        media.symlink_to(APP / "data/media")
    config = Path(args.config)
    config.write_text(
        f"host = 127.0.0.1\nport = {args.port}\n"
        f"data_dir = {data_dir}\nschema_path = {APP / 'store/schema.sql'}\n"
        f"static_dir = {APP / 'static'}\nworkers = 64\n",
        encoding="utf-8",
    )


def ensure_server(args):
    """返回 (proc_or_None, reused)。proc 非空表示由本脚本启动，结束时负责停。"""
    base = args.base
    if wait_health(base, 1.0):
        print(f"[setup] 复用已启动的隔离实例 {base}")
        return None, True
    if port_open("127.0.0.1", args.port):
        raise SystemExit(f"端口 {args.port} 被占用但 /healthz 不健康，拒绝继续")
    if args.no_start:
        raise SystemExit(f"{base} 未启动且指定 --no-start")
    prepare_data(args)
    binary = Path(args.binary)
    if not binary.exists():
        raise SystemExit(f"二进制不存在：{binary}")
    log_path = Path(args.runtime_dir) / "server.log"
    log = open(log_path, "ab")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", args.config],
        cwd=str(Path(args.runtime_dir)), stdout=log, stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    print(f"[setup] 启动隔离实例 pid={proc.pid} -> {base}（日志 {log_path}）")
    if not wait_health(base, 20.0):
        proc.terminate()
        raise SystemExit("隔离实例 20s 内未就绪，见 server.log")
    time.sleep(0.5)
    return proc, False


class Bench:
    def __init__(self, args):
        self.args = args
        self.base = args.base
        self.ingest = "rtmp"
        self.room_ended = False
        self.server_pid = None
        self.path = args.path or DEFAULT_PATH
        self.hls_url = args.hls_url or f"/hls/{self.path}/index.m3u8"
        self.video_w, self.video_h = parse_size(args.video_size)
        self.room_id = 0
        self.token = ""
        self.t0 = None            # 媒体时间 0 的 monotonic 时刻
        self.t0_epoch = None      # 媒体时间 0 的 epoch 秒（time.time 域）
        self.ffmpeg = None
        self.progress_task = None
        self.whip_ctx = None
        self.whip_page = None
        self.whip_info = {}
        self.stream_kind = ""
        self.results = {"meta": {}, "A_latency": {}, "A_ab": {}, "B_first_frame": {},
                        "C_concurrency": [], "D_api": {}, "E_chat": {},
                        "checks": 0, "failures": 0, "failures_detail": []}
        self.prod_health_samples = []

    # -- 结果记录
    def check(self, ok: bool, detail: str = "") -> bool:
        self.results["checks"] += 1
        if not ok:
            self.results["failures"] += 1
            self.results["failures_detail"].append(detail or "unknown")
        return ok

    # -- 隔离实例 / 房间
    def login(self, account: str) -> str:
        data = http_json("POST", self.base + "/api/auth/login",
                         {"account": account, "password": PASSWORD})
        return data["token"]

    def cleanup_stale_rooms(self, token: str) -> None:
        rooms = http_json("GET", self.base + "/api/live/rooms?limit=50").get("items", [])
        for room in rooms:
            title = str(room.get("title") or "")
            if room.get("status") == "live" and title.startswith("H34 AB"):
                try:
                    http_json("POST", f"{self.base}/api/live/{room['id']}/end", {}, token)
                    print(f"[setup] 结束上次遗留房间 {room['id']}")
                except Exception as exc:  # noqa: BLE001
                    print(f"[warn] 遗留房间 {room['id']} 结束失败：{exc}")

    def create_room(self) -> int:
        token = self.login(USER_HOST)
        self.token = token
        self.cleanup_stale_rooms(token)
        data = http_json("POST", self.base + "/api/live/rooms",
                         {"title": f"H34 AB {self.ingest}"}, token)
        room_id = int(data["session"]["id"])
        print(f"[setup] 隔离直播间 id={room_id}（ingest={self.ingest}，path={self.path}）")
        return room_id

    def end_room(self) -> None:
        if not self.room_id or not self.token or self.room_ended:
            return
        self.room_ended = True
        try:
            http_json("POST", f"{self.base}/api/live/{self.room_id}/end", {}, self.token)
            print(f"[teardown] 已结束房间 {self.room_id}")
        except Exception as exc:  # noqa: BLE001
            print(f"[warn] 结束房间失败：{exc}")

    # -- 推流
    async def start_ffmpeg(self) -> None:
        args = self.args
        w, h = self.video_w, self.video_h
        rtmp = f"rtmp://127.0.0.1:1935/{self.path}"
        vf = (
            f"drawbox=x=0:y={h - 40}:w={w}:h=40:color=black@1:thickness=fill,"
            f"drawtext=text=█:fontsize=40:fontcolor=white:"
            f"x=mod(t*{w / 30.0:.5f}\\,{w}):y={h - 42},"
            f"drawtext=text='%{{localtime\\:%T}}':fontsize=48:fontcolor=white:"
            f"x=16:y=40:box=1:boxcolor=black@0.6"
        )
        cmd = [
            "ffmpeg", "-hide_banner", "-loglevel", "error", "-re",
            "-f", "lavfi", "-i", f"testsrc2=size={w}x{h}:rate=30",
            "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000",
            "-vf", vf,
            "-c:v", "libx264", "-preset", "veryfast", "-tune", "zerolatency",
            "-g", "30", "-b:v", "1500k", "-c:a", "aac", "-b:a", "64k",
            "-t", str(args.stream_seconds),
            "-progress", "pipe:1", "-stats_period", "0.1",
            "-f", "flv", rtmp,
        ]
        self.ffmpeg = await asyncio.create_subprocess_exec(
            *cmd, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL,
            limit=1 << 20)
        loop = asyncio.get_running_loop()

        async def read_progress():
            first = True
            while True:
                line = await self.ffmpeg.stdout.readline()
                if not line:
                    break
                text = line.decode("utf-8", "replace").strip()
                if self.t0 is not None:
                    continue
                value = None
                if text.startswith("out_time_us="):
                    value = int(text.split("=", 1)[1] or -1)
                elif text.startswith("out_time_ms="):
                    value = int(text.split("=", 1)[1] or -1)  # ffmpeg 该字段实际是微秒
                if value is not None and value > 0:
                    # out_time 是已输出媒体时长，反推 PTS=0 的墙钟，消除进程启动开销。
                    self.t0 = loop.time() - value / 1e6
                    self.t0_epoch = time.time() - (loop.time() - self.t0)
                    print(f"[stream] 首帧 PTS=0 @ {value/1e6:.2f}s（t0 已校准）")
                    first = False
            _ = first

        self.progress_task = asyncio.create_task(read_progress())
        # 等 MediaMTX 出 master playlist（直连 8888，测 MediaMTX 就绪；前端走 30080 /hls）
        direct = f"http://127.0.0.1:8888/{self.path}/index.m3u8"
        deadline = loop.time() + 25
        ready_at = None
        while loop.time() < deadline:
            try:
                if http_status(direct, timeout=2) == 200:
                    ready_at = loop.time()
                    break
            except Exception:  # noqa: BLE001
                pass
            await asyncio.sleep(0.15)
        if ready_at is None:
            raise RuntimeError("推流 25s 内 MediaMTX 未产出 HLS master")
        self.results["meta"]["hls_ready_ms"] = round((ready_at - (self.t0 or ready_at)) * 1000, 1)
        print(f"[stream] HLS master 就绪（推流后 {self.results['meta']['hls_ready_ms']:.0f}ms）")

    def stop_ffmpeg(self) -> None:
        if self.ffmpeg and self.ffmpeg.returncode is None:
            try:
                self.ffmpeg.kill()
            except ProcessLookupError:
                pass
        if self.progress_task:
            self.progress_task.cancel()

    # -- 入站分派 / WHIP
    async def start_stream(self, browser) -> None:
        if self.ingest == "rtmp":
            await self.start_ffmpeg()
        elif self.ingest == "whip":
            await self.start_whip(browser)
        else:
            raise RuntimeError(f"未知入站方式 {self.ingest}")

    async def stop_stream(self) -> None:
        if self.ingest == "rtmp":
            self.stop_ffmpeg()
        else:
            await self.stop_whip()

    async def start_whip(self, browser) -> None:
        loop = asyncio.get_running_loop()
        self.whip_ctx = await browser.new_context()
        page = await self.whip_ctx.new_page()
        self.whip_page = page
        page.on("pageerror", lambda exc: print(f"[whip] pageerror: {exc}"))
        await page.set_content(
            "<!doctype html><meta charset='utf-8'><title>H34 WHIP push</title><body></body>")
        whip_url = f"{WHIP_BASE}/{self.path}/whip"
        res = await page.evaluate(WHIP_PUSH_JS, {
            "whipUrl": whip_url, "width": self.video_w, "height": self.video_h, "fps": 30,
        })
        self.whip_info = res
        if not res.get("ok"):
            raise RuntimeError(f"WHIP 推流失败：{res}")
        self.stream_kind = "whip"
        # 页面 epoch0 = 媒体时间 0 的墙钟；换算成与 loop.time 同源的 monotonic 原点。
        self.t0_epoch = float(res["epoch0"])
        self.t0 = loop.time() - (time.time() - self.t0_epoch)
        print(f"[stream] WHIP {whip_url} -> {res['status']}，pc={res['pcState']}，"
              f"{self.video_w}x{self.video_h}@30，t0 已校准（epoch0={self.t0_epoch:.3f}）")
        direct = f"http://127.0.0.1:8888/{self.path}/index.m3u8"
        deadline = loop.time() + 25
        ready_at = None
        while loop.time() < deadline:
            try:
                if http_status(direct, timeout=2) == 200:
                    ready_at = loop.time()
                    break
            except Exception:  # noqa: BLE001
                pass
            await asyncio.sleep(0.15)
        if ready_at is None:
            raise RuntimeError("WHIP 25s 内 MediaMTX 未产出 HLS master")
        self.results["meta"]["hls_ready_ms"] = round((ready_at - self.t0) * 1000, 1)
        print(f"[stream] HLS master 就绪（推流后 {self.results['meta']['hls_ready_ms']:.0f}ms）")

    async def stop_whip(self) -> None:
        try:
            if self.whip_page:
                await self.whip_page.evaluate(
                    "() => { const w=window.__h34Whip; if (w) { clearInterval(w.timer);"
                    " w.pc.close(); w.stream.getTracks().forEach(t => t.stop()); } }")
        except Exception as exc:  # noqa: BLE001
            print(f"[warn] WHIP 页面停止失败：{exc}")
        if self.whip_ctx:
            await self.whip_ctx.close()
        self.whip_ctx = None
        self.whip_page = None

    async def whip_stats(self) -> dict:
        if not self.whip_page:
            return {}
        try:
            return await self.whip_page.evaluate("""async () => {
              const w = window.__h34Whip;
              if (!w) return {};
              const stats = await w.pc.getStats();
              const out = {state: w.pc.connectionState, frames: w.getFrames(),
                           width: w.width, height: w.height};
              stats.forEach(s => {
                if (s.type === 'outbound-rtp' && s.kind === 'video') {
                  out.bytesSent = s.bytesSent; out.framesEncoded = s.framesEncoded;
                  out.framesPerSecond = s.framesPerSecond;
                }
                if (s.type === 'codec' && s.mimeType) out.codec = s.mimeType;
                if (s.type === 'candidate-pair' && s.state === 'succeeded'
                    && s.nominated) out.rtt = s.currentRoundTripTime;
              });
              return out;
            }""")
        except Exception as exc:  # noqa: BLE001
            return {"err": str(exc)[:120]}

    def grab_playlist(self, tag: str) -> dict:
        out = {}
        for name, url in (
            ("master", f"http://127.0.0.1:8888/{self.path}/index.m3u8"),
            ("variant", f"http://127.0.0.1:8888/{self.path}/video1_stream.m3u8"),
        ):
            try:
                with urllib.request.urlopen(url, timeout=3) as resp:
                    text = resp.read().decode("utf-8", "replace")
            except Exception as exc:  # noqa: BLE001
                out[name] = {"url": url, "error": str(exc)[:160], "gap": None}
                continue
            seq = ""
            for line in text.splitlines():
                if line.startswith("#EXT-X-MEDIA-SEQUENCE:"):
                    seq = line.split(":", 1)[1].strip()
            out[name] = {"url": url, "text": text, "gap": text.count("#EXT-X-GAP"),
                         "media_sequence": seq, "segments": text.count("#EXTINF")}
        dest = Path(self.args.runtime_dir) / f"playlist-{self.ingest}-{tag}.m3u8"
        try:
            dest.write_text(json.dumps(out, ensure_ascii=False, indent=1), encoding="utf-8")
        except Exception:  # noqa: BLE001
            pass
        master = out.get("master", {})
        variant = out.get("variant", {})
        print(f"[playlist] {self.ingest}/{tag}: master gap={master.get('gap')} "
              f"seq={master.get('media_sequence')}；variant gap={variant.get('gap')} "
              f"seg={variant.get('segments')}")
        return out

    def cleanup_media(self) -> None:
        # 只删本脚本自己的 bench path 产物（MediaMTX hlsDirectory 下），
        # 不碰用户 live/demo 与其他 path。
        target = APP / "data/media/live" / self.path
        if target.exists() and str(target).endswith("/" + self.path):
            shutil.rmtree(target, ignore_errors=True)
            print(f"[teardown] 清理切片 {target}")

    # -- 页面
    async def new_context(self, browser, token: str = ""):
        ctx = await browser.new_context()
        if token:
            await ctx.add_init_script(
                f"try {{ sessionStorage.setItem('douyin_token', {json.dumps(token)});"
                f" localStorage.setItem('douyin_token', {json.dumps(token)}); }} catch (e) {{}}")
        if self.args.hls_sync_count:
            await ctx.add_init_script(
                "window.__h34HlsExtra = {liveSyncDurationCount: "
                + str(int(self.args.hls_sync_count)) + "};")
        await ctx.add_init_script(HLS_HOOK_JS)
        return ctx

    def room_url(self, hls: bool = True) -> str:
        url = f"{self.base}/#/live/{self.room_id}"
        if hls:
            url += f"?hls=1&hls_url={self.hls_url}"
        return url

    # -- A
    async def run_a(self, browser) -> None:
        args = self.args
        if self.t0 is None:
            raise RuntimeError("A 前置失败：推流 t0 未就绪")
        before = self.grab_playlist("before")
        ctx = await self.new_context(browser)
        page = await ctx.new_page()
        try:
            await page.goto(self.room_url(), wait_until="domcontentloaded", timeout=30000)
            try:
                await page.wait_for_function(
                    "() => { const v=document.querySelector('#livePlayer');"
                    " return v && v.currentTime > 1 && !v.paused; }", timeout=30000)
            except Exception:  # noqa: BLE001
                print("[A] 首次起播超时，reload 重试一次")
                await page.reload(wait_until="domcontentloaded")
                await page.wait_for_function(
                    "() => { const v=document.querySelector('#livePlayer');"
                    " return v && v.currentTime > 1 && !v.paused; }", timeout=30000)
            await asyncio.sleep(1.5)  # 等 hls.js 从 live edge 追稳，避开起播初值
            loop = asyncio.get_running_loop()
            samples, hls_samples, raw_samples = [], [], []
            for i in range(args.latency_samples):
                t0s = loop.time()
                info = await page.evaluate(PTS_JS)
                t_mid = (t0s + loop.time()) / 2
                media_t = None
                if info.get("mediaMod") is not None:
                    # 像素给媒体时间 mod 30s；用 currentTime（同轴，偏移约 3s）选整周。
                    k = round((info["ct"] - 3.0 - info["mediaMod"]) / 30.0)
                    media_t = info["mediaMod"] + 30.0 * k
                # 全程 monotonic（loop.time 与 t0 同源）：WSL2 墙钟会回跳，不能用 time.time。
                e2e = ((t_mid - self.t0 - media_t) * 1000
                       if media_t is not None and self.t0 else None)
                ok = (e2e is not None and info["ct"] > 0 and not info["paused"]
                      and 0 < e2e < 15000)
                self.check(ok, f"A[{self.ingest}]#{i} ct={info['ct']:.2f} "
                               f"media={media_t} e2e={e2e}")
                raw_samples.append({"ct": round(info["ct"], 3),
                                     "mediaMod": (round(info["mediaMod"], 3)
                                                  if info.get("mediaMod") is not None else None),
                                     "media_t": (round(media_t, 3) if media_t is not None else None),
                                     "e2e_ms": (round(e2e, 1) if e2e is not None else None),
                                     "latency_ms": (round(info["lat"] * 1000, 1)
                                                    if info["lat"] is not None else None)})
                if ok:
                    samples.append(round(e2e, 1))
                if info["lat"] is not None:
                    hls_samples.append(round(info["lat"] * 1000, 1))
                lat_ms = info["lat"] * 1000 if info["lat"] is not None else None
                print(f"[A:{self.ingest}] #{i} media={media_t if media_t is None else f'{media_t:6.2f}'}s "
                      f"e2e={(f'{e2e:7.1f}' if e2e is not None else '    n/a')}ms "
                      f"hls.latency={(f'{lat_ms:7.1f}' if lat_ms is not None else '    n/a')}ms")
                await asyncio.sleep(1.0)
            shot_epoch = time.time()
            shot_name = f"a_latency_{self.ingest}.png"
            await page.screenshot(path=str(Path(args.runtime_dir) / shot_name))
            after = self.grab_playlist("after")
            whip = await self.whip_stats() if self.ingest == "whip" else {}
            entry = {
                "ingest": self.ingest, "path": self.path,
                "video": f"{self.video_w}x{self.video_h}@30",
                "n": len(samples), "samples_ms": samples,
                "median_ms": round(statistics.median(samples), 1) if samples else None,
                "p50_ms": round(pct(samples, 50), 1) if samples else None,
                "p95_ms": round(pct(samples, 95), 1) if samples else None,
                "min_ms": min(samples) if samples else None,
                "max_ms": max(samples) if samples else None,
                "hls_latency_median_ms": (round(statistics.median(hls_samples), 1)
                                          if hls_samples else None),
                "method": "t_shot - t0 - media_t（画面底部进度条像素解码，"
                          "media mod 30s；currentTime 仅用于选整周）",
                "screenshot": str(Path(args.runtime_dir) / shot_name),
                "screenshot_epoch": round(shot_epoch, 3),
                "t0_epoch": self.t0_epoch,
                "hls_ready_ms": self.results["meta"].get("hls_ready_ms"),
                "whip": whip,
                "playlist_before": before, "playlist_after": after,
                "raw_samples": raw_samples,
            }
            self.results["A_ab"][self.ingest] = entry
            self.results["A_latency"] = entry
        finally:
            await ctx.close()

    # -- B
    async def run_b(self, browser) -> None:
        loop = asyncio.get_running_loop()
        times = []
        for i in range(3):
            ctx = await self.new_context(browser)
            page = await ctx.new_page()
            try:
                t = loop.time()
                await page.goto(self.room_url(), wait_until="domcontentloaded", timeout=30000)
                await page.wait_for_function(
                    "() => { const v=document.querySelector('#livePlayer');"
                    " return v && v.currentTime > 0 && !v.paused; }", timeout=30000)
                first = (loop.time() - t) * 1000
                times.append(round(first, 1))
                self.check(True, f"B#{i} {first:.0f}ms")
                print(f"[B] 首帧 #{i} {first:7.1f}ms")
            except Exception as exc:  # noqa: BLE001
                self.check(False, f"B#{i} {exc}")
                print(f"[B] 首帧 #{i} 失败：{exc}")
            finally:
                await ctx.close()
            await asyncio.sleep(0.5)
        self.results["B_first_frame"] = {
            "n": len(times), "samples_ms": times,
            "median_ms": round(statistics.median(times), 1) if times else None,
            "min_ms": min(times) if times else None,
            "max_ms": max(times) if times else None,
            "method": "goto(直播间) -> video.currentTime>0 && !paused",
        }

    # -- C
    async def run_c(self, browser, n: int) -> dict:
        """N 个隔离 context 同时进直播间，记录：
        - 起播成功率与首帧 P50/P99（goto -> video.currentTime>2 && !paused）；
        - 并发窗口内 /api/live/rooms 的 P50/P99（每 200ms 一次）；
        - 生产 30080 healthz 失败数（每 500ms 一次，只探不压）；
        - 隔离实例 /proc/<pid>/status Threads（每 200ms 采样；100 档必须证明
          线程数不随观众数线性增长，而不是只看起播成功率）。"""
        args = self.args
        loop = asyncio.get_running_loop()
        url = self.room_url()
        api_samples, health_fail, health_n = [], 0, 0
        native_api_samples = []
        native_stop = threading.Event()
        mp_ctx = multiprocessing.get_context("spawn")
        probe_stop = mp_ctx.Event()
        probe_queue = mp_ctx.Queue()
        probe = mp_ctx.Process(
            target=_rooms_probe_worker,
            args=(self.base + "/api/live/rooms?limit=20", args.poll_interval,
                  probe_stop, probe_queue),
            daemon=True)
        thread_samples, failures_detail = [], []
        stop = asyncio.Event()

        async def api_poller():
            while not stop.is_set():
                t = loop.time()
                try:
                    await asyncio.to_thread(http_status, self.base + "/api/live/rooms?limit=20", 5)
                    api_samples.append((loop.time() - t) * 1000)
                except Exception:  # noqa: BLE001
                    api_samples.append(float("nan"))
                try:
                    await asyncio.wait_for(stop.wait(), timeout=args.poll_interval)
                except asyncio.TimeoutError:
                    pass

        def native_api_poller():
            """H37 对照：独立线程同一窗口打 rooms，排除 asyncio 默认线程池
            （max_workers=16）在 100 观众窗口里的排队对 P99 的污染。"""
            while not native_stop.is_set():
                t = loop.time()
                try:
                    http_status(self.base + "/api/live/rooms?limit=20", 5)
                    native_api_samples.append((loop.time() - t) * 1000)
                except Exception:  # noqa: BLE001
                    native_api_samples.append(float("nan"))
                native_stop.wait(args.poll_interval)

        async def health_poller():
            nonlocal health_fail, health_n
            while not stop.is_set():
                try:
                    await asyncio.to_thread(http_status, PROD_HEALTHZ, 3)
                    health_n += 1
                except Exception:  # noqa: BLE001
                    health_fail += 1
                try:
                    await asyncio.wait_for(stop.wait(), timeout=0.5)
                except asyncio.TimeoutError:
                    pass

        async def thread_poller():
            while not stop.is_set():
                value = await asyncio.to_thread(read_threads, self.server_pid)
                if value is not None:
                    thread_samples.append(value)
                try:
                    await asyncio.wait_for(stop.wait(), timeout=0.2)
                except asyncio.TimeoutError:
                    pass

        async def viewer(i: int) -> dict:
            ctx = None
            try:
                ctx = await self.new_context(browser)
                page = await ctx.new_page()
                t = loop.time()
                try:
                    await page.goto(url, wait_until="domcontentloaded", timeout=60000)
                    await page.wait_for_function(
                        "() => { const v=document.querySelector('#livePlayer');"
                        " return v && v.currentTime > 2 && !v.paused; }",
                        timeout=args.concurrent_timeout * 1000)
                    ms = (loop.time() - t) * 1000
                    return {"ok": True, "ms": round(ms, 1)}
                except Exception as exc:  # noqa: BLE001
                    # 单个 viewer 失败不刷屏（100 档会淹没汇总），只留前 10 条明细；
                    # 成功率的汇总断言在 run_c 末尾。
                    if len(failures_detail) < 10:
                        failures_detail.append(f"#{i} {str(exc)[:120]}")
                    return {"ok": False, "ms": None, "err": str(exc)[:120]}
            except Exception as exc:  # noqa: BLE001
                if len(failures_detail) < 10:
                    failures_detail.append(f"#{i} context: {str(exc)[:110]}")
                return {"ok": False, "ms": None, "err": str(exc)[:120]}
            finally:
                if ctx is not None:
                    try:
                        await ctx.close()
                    except Exception:  # noqa: BLE001
                        pass

        print(f"[C] N={n} 并发进房开始（超时 {args.concurrent_timeout}s，"
              f"服务 pid={self.server_pid}）")
        thread_before = read_threads(self.server_pid)
        t_start = loop.time()
        pollers = [asyncio.create_task(api_poller()),
                   asyncio.create_task(health_poller()),
                   asyncio.create_task(thread_poller())]
        native_thread = threading.Thread(target=native_api_poller, daemon=True)
        native_thread.start()
        probe.start()
        try:
            outcomes = await asyncio.gather(*[viewer(i) for i in range(n)])
        finally:
            stop.set()
            native_stop.set()
            probe_stop.set()
            await asyncio.gather(*pollers, return_exceptions=True)
            native_thread.join(timeout=2)
            probe.join(timeout=5)
            if probe.is_alive():
                probe.terminate()
        elapsed = loop.time() - t_start
        thread_after = read_threads(self.server_pid)
        ok = [o["ms"] for o in outcomes if o["ok"]]
        ok_api = [v for v in api_samples if not math.isnan(v)]
        ok_native = [v for v in native_api_samples if not math.isnan(v)]
        proc_samples = []
        while True:
            try:
                proc_samples.append(probe_queue.get(timeout=0.1))
            except queue.Empty:
                break
        ok_proc = [v for v in proc_samples if isinstance(v, float) and not math.isnan(v)]
        result = {
            "n": n, "ok": len(ok), "fail": n - len(ok),
            "success_rate": round(len(ok) / n, 3),
            "elapsed_s": round(elapsed, 2),
            "first_frame_ms": {
                "p50": round(pct(ok, 50), 1), "p99": round(pct(ok, 99), 1),
                "p95": round(pct(ok, 95), 1),
                "min": min(ok) if ok else None, "max": max(ok) if ok else None,
            },
            "api_rooms_p50_ms": round(pct(ok_api, 50), 1) if ok_api else None,
            "api_rooms_p99_ms": round(pct(ok_api, 99), 1) if ok_api else None,
            "api_rooms_samples": len(ok_api),
            "native_api_rooms_p50_ms": round(pct(ok_native, 50), 1) if ok_native else None,
            "native_api_rooms_p99_ms": round(pct(ok_native, 99), 1) if ok_native else None,
            "native_api_rooms_samples": len(ok_native),
            "proc_api_rooms_p50_ms": round(pct(ok_proc, 50), 1) if ok_proc else None,
            "proc_api_rooms_p99_ms": round(pct(ok_proc, 99), 1) if ok_proc else None,
            "proc_api_rooms_samples": len(ok_proc),
            "prod_healthz_fail": health_fail, "prod_healthz_n": health_n,
            "threads": {
                "before": thread_before,
                "max": max(thread_samples) if thread_samples else thread_after,
                "after": thread_after,
                "min": min(thread_samples) if thread_samples else None,
                "samples": len(thread_samples),
            },
            "failures": failures_detail,
        }
        self.check(result["success_rate"] >= 0.95,
                   f"C{n} 起播成功 {len(ok)}/{n}（{result['success_rate']*100:.0f}% >= 95%）")
        # H37：验收口径用独立进程探针（服务端 SLA）；in-process 数字仅作对照。
        judged = result["proc_api_rooms_p99_ms"]
        self.check(judged is not None and judged <= args.c_p99_limit,
                   f"C{n} 并发期 /api/live/rooms P99={fmt_ms(judged)}ms "
                   f"(独立进程探针) <= {args.c_p99_limit}ms")
        self.check(health_fail == 0,
                   f"C{n} 生产 30080 healthz 失败 {health_fail}/{health_n}")
        self.check(bool(thread_samples),
                   f"C{n} Threads 采样 {len(thread_samples)} 次，"
                   f"before={thread_before} max={result['threads']['max']} "
                   f"after={thread_after}")
        print(f"[C] N={n} 成功 {len(ok)}/{n}，起播 P50={result['first_frame_ms']['p50']}ms "
              f"P99={result['first_frame_ms']['p99']}ms，并发期 /api/live/rooms "
              f"P50={result['api_rooms_p50_ms']}ms P99={result['api_rooms_p99_ms']}ms，"
              f"[独立探针 P50={fmt_ms(result['proc_api_rooms_p50_ms'])} "
              f"P99={fmt_ms(result['proc_api_rooms_p99_ms'])}]，"
              f"30080 healthz 失败 {health_fail}/{health_n}，"
              f"Threads {thread_before}->{result['threads']['max']}->{thread_after}")
        for item in failures_detail:
            print(f"[C] N={n} FAIL {item}")
        return result

    def assert_c_concurrency(self) -> None:
        """跨档断言：线程数增长必须远低于观众数增长（线性 = 每观众 1 线程）。"""
        items = self.results["C_concurrency"]
        if len(items) < 2:
            return
        base, top = items[0], items[-1]
        base_threads = (base.get("threads") or {}).get("max")
        top_threads = (top.get("threads") or {}).get("max")
        if base_threads is None or top_threads is None:
            self.check(False, "C 线程数采样缺失，无法断言「不随观众数线性增长」")
            return
        delta_n = top["n"] - base["n"]
        delta_t = top_threads - base_threads
        limit = max(8, int(delta_n * 0.25))
        self.check(delta_t <= limit,
                   f"C 线程数不随观众线性增长：N {base['n']}->{top['n']}，"
                   f"Threads {base_threads}->{top_threads}，增量 {delta_t} <= {limit}")

    # -- D
    def run_d(self) -> None:
        args = self.args
        endpoints = {
            "/api/live/rooms": self.base + "/api/live/rooms?limit=20",
            f"/api/live/{self.room_id}": f"{self.base}/api/live/{self.room_id}",
            f"/api/live/{self.room_id}/messages":
                f"{self.base}/api/live/{self.room_id}/messages?after_id=0&limit=50",
        }
        out = {}
        for name, url in endpoints.items():
            samples = []
            for i in range(args.api_rounds):
                t = time.monotonic()
                try:
                    http_json("GET", url, timeout=10)
                    ms = (time.monotonic() - t) * 1000
                    samples.append(ms)
                    self.check(True, f"D {name}#{i}")
                except Exception as exc:  # noqa: BLE001
                    self.check(False, f"D {name}#{i} {exc}")
            out[name] = {
                "n": len(samples),
                "p50_ms": round(pct(samples, 50), 2) if samples else None,
                "p99_ms": round(pct(samples, 99), 2) if samples else None,
                "min_ms": round(min(samples), 2) if samples else None,
                "max_ms": round(max(samples), 2) if samples else None,
            }
            print(f"[D] {name:28s} n={len(samples)} P50={out[name]['p50_ms']}ms "
                  f"P99={out[name]['p99_ms']}ms")
        self.results["D_api"] = out

    # -- E
    async def run_e(self, browser) -> None:
        args = self.args
        loop = asyncio.get_running_loop()
        total = args.chat
        token = self.login(USER_CHAT)
        sender_ctx = await self.new_context(browser, token)
        viewer_ctx = await self.new_context(browser)
        try:
            viewer = await viewer_ctx.new_page()
            await viewer.goto(self.room_url(), wait_until="domcontentloaded", timeout=30000)
            await viewer.wait_for_selector("#liveChat", timeout=30000)
            init = await viewer.evaluate(CHAT_OBSERVER_JS)
            print(f"[E] 观众页初始 #liveChat 节点={init.get('initial')} 观察者={init.get('ok')}")

            sender = await sender_ctx.new_page()
            await sender.goto(self.room_url(), wait_until="domcontentloaded", timeout=30000)
            await sender.wait_for_selector("#liveInput", timeout=30000)
            t_first = None
            sent = 0
            t_send_start = loop.time()
            for i in range(1, total + 1):
                content = f"H32-#{i:03d}"
                try:
                    await sender.fill("#liveInput", content)
                    await sender.press("#liveInput", "Enter")
                    await sender.wait_for_function(
                        "c => { const el=document.querySelector('#liveChat');"
                        " return el && el.innerText.includes(c); }",
                        arg=content, timeout=8000)
                    sent += 1
                    self.check(True, f"E send#{i}")
                    if t_first is None:
                        t_first = loop.time()
                except Exception as exc:  # noqa: BLE001
                    self.check(False, f"E send#{i} {str(exc)[:100]}")
                    print(f"[E] 第 {i} 条失败：{str(exc)[:120]}")
            t_send_end = loop.time()

            # 等匿名观众页收到第 100 条（2s 轮询批量）
            t_render_end = None
            try:
                await viewer.wait_for_function(
                    "c => { const el=document.querySelector('#liveChat');"
                    " return el && el.innerText.includes(c); }",
                    arg=f"H32-#{total:03d}", timeout=15000)
                t_render_end = loop.time()
            except Exception as exc:  # noqa: BLE001
                print(f"[E] 观众页未在 15s 内收齐：{str(exc)[:120]}")
            stats = await viewer.evaluate("""() => {
              const el = document.querySelector('#liveChat');
              const ev = window.__chatEvents || [];
              return {children: el ? el.children.length : -1,
                      batches: ev.length,
                      first_t: ev.length ? ev[0].t : null,
                      last_t: ev.length ? ev[ev.length-1].t : null,
                      added_total: ev.reduce((a, b) => a + b.n, 0)};
            }""")
            self.results["E_chat"] = {
                "sent": sent, "total": total,
                "sender_echo_ms": round((t_send_end - t_send_start) * 1000, 1),
                "sender_first_echo_ms": (round((t_first - t_send_start) * 1000, 1)
                                         if t_first else None),
                "viewer_children": stats.get("children"),
                "viewer_batches": stats.get("batches"),
                "viewer_added_total": stats.get("added_total"),
                "viewer_render_span_ms": (round((t_render_end - t_send_end) * 1000, 1)
                                          if t_render_end else None),
                "viewer_dom_span_ms": (round(stats["last_t"] - stats["first_t"], 1)
                                       if stats.get("first_t") is not None else None),
                "method": "UI 连发 100 条；匿名页 MutationObserver 统计节点/批次/跨度",
            }
            print(f"[E] 发送 {sent}/{total}，本地回显 {self.results['E_chat']['sender_echo_ms']}ms；"
                  f"观众 #liveChat 节点={stats.get('children')} 批次={stats.get('batches')} "
                  f"跨度={self.results['E_chat']['viewer_dom_span_ms']}ms")
        finally:
            await sender_ctx.close()
            await viewer_ctx.close()

    # -- 输出
    def print_summary(self) -> None:
        r = self.results
        a, b, e = r["A_latency"], r["B_first_frame"], r["E_chat"]
        print("\n" + "=" * 78)
        print("H32 直播性能基线 + H34 入站 A/B")
        print("=" * 78)
        ab = r.get("A_ab") or {}
        if ab:
            for ing, item in ab.items():
                variant = ((item.get("playlist_after") or {}).get("variant") or {})
                print(f"A[{ing:4s}] 采集→显示 中位 {fmt_ms(item.get('median_ms'))} ms  "
                      f"(P95 {fmt_ms(item.get('p95_ms'))} ms, hls.latency 中位 "
                      f"{fmt_ms(item.get('hls_latency_median_ms'))} ms, n={item.get('n')}, "
                      f"variant GAP={variant.get('gap')})")
            if "rtmp" in ab and "whip" in ab:
                delta = (ab["rtmp"].get("median_ms") or 0) - (ab["whip"].get("median_ms") or 0)
                print(f"A Δ(RTMP-WHIP)  {delta:+.1f} ms")
        else:
            print(f"A 采集→显示      中位 {fmt_ms(a.get('median_ms'))} ms  "
                  f"(P95 {fmt_ms(a.get('p95_ms'))} ms, hls.latency 中位 "
                  f"{fmt_ms(a.get('hls_latency_median_ms'))} ms, n={a.get('n')})")
        print(f"B 首帧时间       中位 {fmt_ms(b.get('median_ms'))} ms  "
              f"(min {fmt_ms(b.get('min_ms'))} / max {fmt_ms(b.get('max_ms'))} ms)")
        for c in r["C_concurrency"]:
            ff = c["first_frame_ms"]
            th = c.get("threads") or {}
            print(f"C 并发 N={c['n']:<3d}   成功 {c['ok']}/{c['n']} "
                  f"({c['success_rate']*100:.0f}%)，起播 P50 {fmt_ms(ff['p50'])} "
                  f"P99 {fmt_ms(ff.get('p99'))} ms，/api/live/rooms P99 "
                  f"{fmt_ms(c['api_rooms_p99_ms'])} ms，30080 healthz 失败 "
                  f"{c['prod_healthz_fail']}/{c['prod_healthz_n']}，Threads "
                  f"{th.get('before')}->{th.get('max')}->{th.get('after')}")
        d = r["D_api"]
        parts = [f"{k} P50 {fmt_ms(v['p50_ms'])}/P99 {fmt_ms(v['p99_ms'])} ms"
                 for k, v in d.items()]
        print("D 后端接口       " + "；".join(parts))
        print(f"E 弹幕渲染       发送 {e.get('sent')}/{e.get('total')} 条 "
              f"{fmt_ms(e.get('sender_echo_ms'))} ms；观众 #liveChat 节点 "
              f"{e.get('viewer_children')}，渲染跨度 {fmt_ms(e.get('viewer_dom_span_ms'))} ms "
              f"({e.get('viewer_batches')} 批)")
        print("-" * 78)
        print(f"checks={r['checks']} failures={r['failures']}")
        if r["failures_detail"]:
            for item in r["failures_detail"][:10]:
                print(f"  FAIL {item}")
        print("=" * 78)


# ---------------------------------------------------------------- 主流程

async def run(args) -> int:
    runtime = Path(args.runtime_dir)
    runtime.mkdir(parents=True, exist_ok=True)
    bench = Bench(args)
    started = time.monotonic()
    server_proc = None
    ingests = {"rtmp": ["rtmp"], "whip": ["whip"], "both": ["rtmp", "whip"]}[args.ingest]
    try:
        server_proc, reused = ensure_server(args)
        bench.server_pid = find_server_pid(args, server_proc)
        print(f"[setup] 服务进程 pid={bench.server_pid}（C 组线程采样）")
        head = subprocess.run(["git", "-C", str(REPO), "log", "-1", "--oneline"],
                              capture_output=True, text=True).stdout.strip()
        bench.results["meta"] = {
            "generated_at": now_iso(), "head": head, "base": args.base,
            "ingest": args.ingest, "paths": {}, "video": args.video_size,
            "host": USER_HOST, "reused_server": reused,
            "python": sys.version.split()[0], "playwright": "1.64.1",
            "prod_healthz": PROD_HEALTHZ,
        }
        async with async_playwright() as pw:
            browser = await pw.chromium.launch(headless=True, args=[
                "--no-sandbox", "--disable-dev-shm-usage",
                "--autoplay-policy=no-user-gesture-required",
                "--disable-background-timer-throttling",
                "--disable-renderer-backgrounding",
                "--disable-backgrounding-occluded-windows",
                "--mute-audio",
            ])
            try:
                for ing in ingests:
                    bench.ingest = ing
                    if args.path:
                        bench.path = args.path
                    elif args.ingest == "rtmp" and ing == "rtmp":
                        bench.path = DEFAULT_PATH
                    else:
                        bench.path = args.rtmp_path if ing == "rtmp" else args.whip_path
                    bench.hls_url = args.hls_url or f"/hls/{bench.path}/index.m3u8"
                    bench.room_id = 0
                    bench.room_ended = False
                    bench.t0 = None
                    bench.t0_epoch = None
                    bench.whip_info = {}
                    bench.results["meta"]["paths"][ing] = bench.path
                    print(f"\n===== A 组：{ing} 入站（path={bench.path}）=====")
                    bench.room_id = bench.create_room()
                    try:
                        await bench.start_stream(browser)
                        if not args.only_c:
                            await bench.run_a(browser)
                        if not args.only_a and ing == ingests[-1]:
                            if not args.only_c:
                                await bench.run_b(browser)
                            for n in args.concurrency:
                                bench.results["C_concurrency"].append(
                                    await bench.run_c(browser, n))
                            bench.assert_c_concurrency()
                            if not args.only_c:
                                bench.run_d()
                                await bench.run_e(browser)
                    finally:
                        await bench.stop_stream()
                        bench.end_room()
                        bench.cleanup_media()
            finally:
                await browser.close()
        bench.results["meta"]["duration_s"] = round(time.monotonic() - started, 1)
        out = Path(args.out_json)
        out.write_text(json.dumps(bench.results, ensure_ascii=False, indent=1),
                       encoding="utf-8")
        print(f"\n[out] 原始 JSON -> {out}")
        bench.print_summary()
        return 0 if bench.results["failures"] == 0 else 1
    finally:
        bench.stop_ffmpeg()
        bench.end_room()
        bench.cleanup_media()
        if server_proc is not None and not args.keep_server:
            server_proc.terminate()
            try:
                server_proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                server_proc.kill()
            print("[teardown] 已停止本脚本启动的隔离实例")


def main() -> int:
    parser = argparse.ArgumentParser(description="抖音直播性能基线（H32）+ 入站 A/B（H34）")
    parser.add_argument("--base", default=DEFAULT_BASE)
    parser.add_argument("--port", type=int, default=30193)
    parser.add_argument("--ingest", choices=["rtmp", "whip", "both"], default="rtmp",
                        help="入站方式；both 两组都跑 A（默认 rtmp 保持 H32 兼容）")
    parser.add_argument("--only-a", action="store_true", help="只跑 A（跳过 B/C/D/E）")
    parser.add_argument("--only-c", action="store_true",
                        help="只跑 C（保留建房+推流，跳过 A/B/D/E；H36 100 档用）")
    parser.add_argument("--path", default=None, help="覆盖所有组的推流 path")
    parser.add_argument("--rtmp-path", default=DEFAULT_RTMP_PATH)
    parser.add_argument("--whip-path", default=DEFAULT_WHIP_PATH)
    parser.add_argument("--hls-url", default=None)
    parser.add_argument("--video-size", default=DEFAULT_VIDEO, help="WxH，两组同用（默认 1280x720）")
    parser.add_argument("--hls-sync-count", type=int, default=0,
                        help="覆盖播放器 hls.js liveSyncDurationCount（0=不覆盖，对照 H8 用 1）")
    parser.add_argument("--binary", default=str(DEFAULT_BINARY))
    parser.add_argument("--runtime-dir", default=str(DEFAULT_RUNTIME))
    parser.add_argument("--data-dir", default=str(DEFAULT_RUNTIME / "data"))
    parser.add_argument("--config", default=str(DEFAULT_RUNTIME / "config.ini"))
    parser.add_argument("--prod-db", default=str(APP / "data/douyin.db"))
    parser.add_argument("--refresh-db", action="store_true")
    parser.add_argument("--no-start", action="store_true")
    parser.add_argument("--keep-server", action="store_true")
    parser.add_argument("--concurrency", default="10,50,100")
    parser.add_argument("--api-rounds", type=int, default=50)
    parser.add_argument("--chat", type=int, default=100)
    parser.add_argument("--latency-samples", type=int, default=8)
    parser.add_argument("--stream-seconds", type=int, default=600)
    parser.add_argument("--concurrent-timeout", type=int, default=20)
    parser.add_argument("--poll-interval", type=float, default=0.2)
    parser.add_argument("--c-p99-limit", type=float, default=500.0,
                        help="C 组并发期 /api/live/rooms P99 上限（ms）")
    parser.add_argument("--out-json", default=str(DEFAULT_RUNTIME / "bench-live-result.json"))
    args = parser.parse_args()
    args.concurrency = [int(x) for x in str(args.concurrency).split(",") if x.strip()]
    return asyncio.run(run(args))


if __name__ == "__main__":
    sys.exit(main())
