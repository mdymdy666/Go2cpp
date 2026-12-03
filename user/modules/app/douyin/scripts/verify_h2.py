#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H2：抖音直播「连接状态与文案」验收（Playwright headless）。

覆盖：
  A 主播（Chromium 假摄像头）→ WHIP 连接成功 → badge「LIVE · 摄像头推流中（WHIP）」、
    videoWidth>0；点「停止摄像头」→ badge 回「等待主播画面」且释放流。
  B 拦截 POST **/whip 让请求悬挂 → 10s 超时 → badge「摄像头连接失败」、
    toast 含「屏幕共享」、两个按钮恢复可点、MediaStream 已释放。
  C 观众进直播间（ffmpeg 推 RTMP 模拟主播）→ 自动加载
    /media/live/live/demo/index.m3u8 → 8s 内 currentTime>0.5。
  D 全流程无页面 JS 异常（pageerror）。
  E 文案检查：页面不出现「占位流已停用」；结束显示「直播已结束」。

隔离：
  - 端口 30170；/var/tmp/douyin-h2 副本（sqlite backup + static 副本）；
  - media overlay：videos/avatars/covers/live 软链仓库 data/media，replays 独立；
  - 复用常驻 MediaMTX 1935/8888/8889，不启动、不 kill、不 pkill -x；
  - 二进制改名 douyin-h2，按 pid + cmdline 精确停止；不占用 30080。

用法（cwd = user/modules/app/douyin）：
  python3 scripts/verify_h2.py
输出：checks=N failures=0；退出码 0（全过）/ 1（有失败）。
"""
import asyncio
import contextlib
import json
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
import urllib.error
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]      # user/modules/app/douyin
REPO = ROOT.parents[3]                          # Go2cpp
WORK = Path(os.environ.get("H2_WORK", "/var/tmp/douyin-h2"))
PORT = int(os.environ.get("H2_PORT", "30170"))
BASE = f"http://127.0.0.1:{PORT}"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_SRC = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "H2_BIN", str(REPO / ".build-p204/user/modules/app/douyin/douyin")))
PASSWORD = "Passw0rd!"
SHOT_DIR = WORK / "shots"
WHIP_URL_PATTERN = "**/whip"
HLS_SOURCE = "media/live/live/demo/index.m3u8"

checks = []
failures = []
page_errors = []
console_errors = []


def check(name, ok, detail=""):
    checks.append(name)
    if ok:
        print(f"CHECK {name} PASS {detail}".rstrip())
    else:
        failures.append(name)
        print(f"CHECK {name} FAIL {detail}".rstrip())
    return ok


def port_open(port, host="127.0.0.1", timeout=0.4):
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def api(method, path, token=None, body=None, timeout=10.0, xff="10.72.0.1"):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, method=method, data=data)
    req.add_header("Content-Type", "application/json")
    req.add_header("X-Forwarded-For", xff)
    if token:
        req.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8") or "{}")
    except urllib.error.HTTPError as exc:
        raw = exc.read().decode("utf-8", "replace")
        try:
            return exc.code, json.loads(raw or "{}")
        except json.JSONDecodeError:
            return exc.code, {"error": raw}


def login_api(account, xff):
    status, data = api("POST", "/api/auth/login",
                       body={"account": account, "password": PASSWORD}, xff=xff)
    if status != 200 or not data.get("token"):
        raise RuntimeError(f"登录 {account} 失败: {status} {data}")
    return data["token"]


def health():
    try:
        with urllib.request.urlopen(BASE + "/healthz", timeout=2) as resp:
            return resp.status == 200
    except Exception:
        return False


def media_mtx_hls_dir():
    """从常驻 MediaMTX 配置读 hlsDirectory（不存在时回退仓库 data/media/live）。"""
    cfg = Path("/tmp/mediamtx/mediamtx.yml")
    if cfg.exists():
        for line in cfg.read_text(encoding="utf-8", errors="replace").splitlines():
            key, sep, value = line.partition(":")
            if sep and key.strip() == "hlsDirectory" and value.strip():
                return Path(value.strip())
    return MEDIA_SRC / "live"


HLS_DIR = media_mtx_hls_dir() / "live" / "demo"


def stop_previous():
    pid_file = WORK / "server.pid"
    if not pid_file.exists():
        return
    try:
        pid = int(pid_file.read_text().strip())
    except ValueError:
        pid_file.unlink(missing_ok=True)
        return
    cmdline = Path(f"/proc/{pid}/cmdline")
    if cmdline.exists() and b"douyin-h2" in cmdline.read_bytes():
        with contextlib.suppress(ProcessLookupError):
            os.killpg(os.getpgid(pid), signal.SIGTERM)
        for _ in range(50):
            if not cmdline.exists():
                break
            time.sleep(0.1)
        if cmdline.exists():
            with contextlib.suppress(ProcessLookupError):
                os.killpg(os.getpgid(pid), signal.SIGKILL)
    pid_file.unlink(missing_ok=True)


def prepare():
    if not BIN_SRC.exists():
        raise RuntimeError(f"找不到二进制 {BIN_SRC}（可用 H2_BIN 覆盖）")
    if not DB_SRC.exists():
        raise RuntimeError(f"找不到 DB {DB_SRC}")
    WORK.mkdir(parents=True, exist_ok=True)
    for child in WORK.iterdir():
        if child.name == "shots":
            continue  # 保留历史截图
        if child.is_symlink() or child.is_file():
            child.unlink(missing_ok=True)
        else:
            shutil.rmtree(child, ignore_errors=True)
    SHOT_DIR.mkdir(parents=True, exist_ok=True)

    # SQLite backup API 读取含 WAL 的一致快照；直接 copy 主库会丢掉 -wal 里的新数据。
    src = sqlite3.connect(f"file:{DB_SRC}?mode=ro", uri=True)
    dst = sqlite3.connect(WORK / "douyin.db")
    try:
        src.backup(dst)
    finally:
        dst.close()
        src.close()

    # media overlay：大目录软链到仓库；replays 独立，避免结束直播时回放写脏真实数据。
    media = WORK / "media"
    media.mkdir()
    for name in ("videos", "avatars", "covers", "covers_small", "live"):
        target = MEDIA_SRC / name
        if target.exists():
            (media / name).symlink_to(target, target_is_directory=True)
    (media / "replays").mkdir()

    # static 副本：本脚本验收的是复制那一刻的 app.js，避免运行中被其他 agent 改动。
    shutil.copytree(STATIC_SRC, WORK / "static",
                    ignore=shutil.ignore_patterns("screenshots"))

    (WORK / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {SCHEMA}\n"
        f"static_dir = {WORK / 'static'}\n"
        "workers = 16\n",
        encoding="utf-8",
    )
    binary = WORK / "douyin-h2"
    shutil.copy2(BIN_SRC, binary)
    binary.chmod(0o755)
    return binary


def start_service():
    binary = prepare()
    log = (WORK / "server.log").open("wb")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(WORK / "config.ini")],
        cwd=str(ROOT), stdout=log, stderr=subprocess.STDOUT, start_new_session=True,
    )
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(100):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-h2 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.2)
    raise RuntimeError(f"douyin-h2 20s 内未就绪，见 {WORK / 'server.log'}")


def stop_service(proc):
    if proc is None:
        return
    with contextlib.suppress(ProcessLookupError):
        os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
    try:
        proc.wait(timeout=8)
    except subprocess.TimeoutExpired:
        with contextlib.suppress(ProcessLookupError):
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
    with contextlib.suppress(FileNotFoundError):
        (WORK / "server.pid").unlink()


def cleanup_copies():
    for name in ("douyin.db", "douyin.db-wal", "douyin.db-shm",
                 "douyin-h2", "config.ini", "media", "static"):
        path = WORK / name
        with contextlib.suppress(FileNotFoundError, OSError):
            if path.is_symlink() or path.is_file():
                path.unlink()
            elif path.is_dir():
                shutil.rmtree(path)


class HlsSync:
    """把 MediaMTX 8888 的 master/子 playlist 与 init 同步到静态目录。

    MediaMTX v1.15.5 的 hlsDirectory 只写分片，不写 index.m3u8 / 子 playlist；
    这里把 playlist 原子同步过去，分片继续由 MediaMTX 写 hlsDirectory。同时
    0.15s 一次的请求会让 HLS muxer 持续活跃（否则 hlsDirectory 可能不落盘）。
    """

    def __init__(self):
        self.stop_event = threading.Event()
        self.thread = None
        self.synced = 0
        self.error = ""

    def start(self):
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()

    def _atomic_write(self, path, text):
        path.parent.mkdir(parents=True, exist_ok=True)
        tmp = path.with_suffix(path.suffix + ".tmp")
        tmp.write_text(text, encoding="utf-8")
        os.replace(tmp, path)

    def _run(self):
        master_url = "http://127.0.0.1:8888/live/demo/index.m3u8"
        while not self.stop_event.is_set():
            try:
                _, master = self._get(master_url)
                subs = [ln.strip() for ln in master.splitlines()
                        if ln.strip() and not ln.startswith("#")]
                for sub in subs:
                    if not sub.endswith(".m3u8"):
                        continue
                    _, body = self._get(f"http://127.0.0.1:8888/live/demo/{sub}")
                    for init_name in re.findall(r'#EXT-X-MAP:URI="([^"]+)"', body):
                        try:
                            _, raw = self._get(
                                f"http://127.0.0.1:8888/live/demo/{init_name}", binary=True)
                            (HLS_DIR / init_name).write_bytes(raw)
                        except Exception:
                            pass
                    self._atomic_write(HLS_DIR / sub, body)
                self._atomic_write(HLS_DIR / "index.m3u8", master)
                self.synced += 1
            except Exception as exc:  # 流未就绪/已结束都属正常，下一轮重试
                self.error = str(exc)
            self.stop_event.wait(0.15)

    @staticmethod
    def _get(url, binary=False):
        req = urllib.request.Request(url)
        with urllib.request.urlopen(req, timeout=1.0) as resp:
            raw = resp.read()
            if binary:
                return resp.status, raw
            return resp.status, raw.decode("utf-8", "replace")

    def stop(self):
        self.stop_event.set()
        if self.thread:
            self.thread.join(timeout=2)


def attach(page):
    page.on("console", lambda msg: console_errors.append(f"[{msg.type}] {msg.text}")
            if msg.type == "error" else None)
    page.on("pageerror", lambda exc: page_errors.append(str(exc)))


async def do_login(page, account):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authForm", timeout=15000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function(
        "() => location.hash.indexOf('#/login') < 0", timeout=20000)


async def start_live(page, title):
    await page.goto(BASE + "/#/live", wait_until="domcontentloaded")
    await page.wait_for_selector("#liveTitle", timeout=15000)
    await page.fill("#liveTitle", title)
    await page.click("[data-action='live-start']")
    await page.wait_for_function(
        "() => /#\\/live\\/\\d+/.test(location.hash)", timeout=15000)
    room_id = int(re.search(r"#/live/(\d+)", page.url).group(1))
    await page.wait_for_selector("#liveCameraBtn", timeout=15000)
    return room_id


async def live_state(page):
    return await page.evaluate(
        """() => {
          const v = document.querySelector('#livePlayer');
          const ph = document.querySelector('#livePlaceholder');
          const txt = document.querySelector('#livePlaceholderText');
          const cam = document.querySelector('#liveCameraBtn');
          const scr = document.querySelector('#liveScreenBtn');
          const t = document.querySelector('#toast') || document.querySelector('.toast');
          return {
            video: v ? {
              srcObject: Boolean(v.srcObject), w: v.videoWidth, h: v.videoHeight,
              active: v.dataset.cameraActive || '', hlsActive: v.dataset.hlsActive || '',
              currentTime: v.currentTime, hlsSrc: v.dataset.hlsSrc || '',
              src: String(v.currentSrc || v.src || ''),
            } : null,
            placeholder: ph ? !ph.hidden : null,
            placeholderText: txt ? txt.textContent.trim() : '',
            badge: (document.querySelector('#liveState') || {}).textContent || '',
            camera: cam ? {text: cam.textContent.trim(), disabled: cam.disabled} : null,
            screen: scr ? {text: scr.textContent.trim(), disabled: scr.disabled} : null,
            toast: (t ? t.textContent : '').trim(),
            body: document.body.innerText,
          };
        }""")


def start_rtmp_push():
    videos = MEDIA_SRC / "videos/v001.mp4"
    if not videos.exists():
        raise RuntimeError(f"缺少演示视频 {videos}")
    log = (WORK / "ffmpeg-rtmp.log").open("wb")
    cmd = [
        "ffmpeg", "-hide_banner", "-loglevel", "error",
        "-stream_loop", "-1", "-re", "-i", str(videos),
        "-c:v", "libx264", "-preset", "ultrafast", "-g", "25",
        "-tune", "zerolatency", "-an", "-f", "flv",
        "rtmp://127.0.0.1:1935/live/demo",
    ]
    proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT,
                            start_new_session=True)
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"ffmpeg 退出 {proc.returncode}，见 {WORK / 'ffmpeg-rtmp.log'}")
        try:
            with urllib.request.urlopen(
                    "http://127.0.0.1:8888/live/demo/index.m3u8", timeout=1.0) as resp:
                if resp.status == 200:
                    return proc
        except Exception:
            pass
        time.sleep(0.2)
    raise RuntimeError("ffmpeg 推 RTMP 后 15s 内 8888 未就绪")


def stop_rtmp_push(proc):
    if proc is None:
        return
    with contextlib.suppress(ProcessLookupError):
        os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        with contextlib.suppress(ProcessLookupError):
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)


def wait_static_hls_ready(timeout=15.0):
    index = HLS_DIR / "index.m3u8"
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            master = index.read_text(encoding="utf-8")
            if "video1_stream.m3u8" in master:
                sub = (HLS_DIR / "video1_stream.m3u8").read_text(encoding="utf-8")
                if "#EXTINF" in sub and time.time() - index.stat().st_mtime < 3.0:
                    return True
        except Exception:
            pass
        time.sleep(0.2)
    return False


async def run():
    if port_open(PORT):
        stop_previous()
        if port_open(PORT):
            raise RuntimeError(f"端口 {PORT} 已被其他进程占用，拒绝启动（不 pkill）")
    for port, name in ((8889, "WHIP"), (1935, "RTMP"), (8888, "HLS")):
        if not port_open(port):
            raise RuntimeError(f"MediaMTX {name} 端口 {port} 未就绪；本脚本复用常驻实例")

    proc = start_service()
    sync = HlsSync()
    ffmpeg_proc = None
    hang_event = None
    host_ctx = viewer_ctx = None
    try:
        token = login_api("user01", "10.72.0.1")
        _, rooms = api("GET", "/api/live/rooms", token=token)
        for room in rooms.get("items", []):
            if room.get("status") == "live":
                api("POST", f"/api/live/{room['id']}/end", token=token, xff="10.72.0.1")

        async with async_playwright() as p:
            browser = await p.chromium.launch(
                headless=True,
                args=[
                    "--no-sandbox",
                    "--hide-scrollbars",
                    "--use-fake-device-for-media-stream",
                    "--use-fake-ui-for-media-stream",
                    "--autoplay-policy=no-user-gesture-required",
                ],
            )
            try:
                host_ctx = await browser.new_context(
                    viewport={"width": 390, "height": 844},
                    permissions=["camera", "microphone"],
                )
                host = await host_ctx.new_page()
                attach(host)
                await do_login(host, "user01")
                room_id = await start_live(host, "H2 连接状态验收")
                print(f"ROOM {room_id}")

                # ---------- A：假摄像头自动开播 → WHIP connected ----------
                await host.wait_for_function(
                    "() => { const s = document.querySelector('#liveState');"
                    " return s && s.textContent.includes('摄像头推流中（WHIP）'); }",
                    timeout=12000)
                await asyncio.sleep(0.3)
                a = await live_state(host)
                check("A_whip_live_badge",
                      "LIVE · 摄像头推流中（WHIP）" in a["badge"], f"badge={a['badge']!r}")
                check("A_video_width", (a["video"] or {}).get("w", 0) > 0,
                      f"videoWidth={(a['video'] or {}).get('w')}")
                check("A_camera_active", (a["video"] or {}).get("active") == "1",
                      f"active={(a['video'] or {}).get('active')!r}")
                check("A_button_is_stop", (a["camera"] or {}).get("text") == "停止摄像头",
                      f"camera={(a['camera'] or {})}")
                await host.screenshot(path=str(SHOT_DIR / "h2-host-live.png"))

                # 主播点「停止摄像头」→ 等待主播画面 + 释放流。
                await host.click("#liveCameraBtn")
                await host.wait_for_function(
                    "() => { const s = document.querySelector('#liveState');"
                    " const b = document.querySelector('#liveCameraBtn');"
                    " return s && s.textContent === '等待主播画面'"
                    " && b && b.textContent === '摄像头开播'; }", timeout=8000)
                s = await live_state(host)
                check("A_stop_badge_waiting", s["badge"] == "等待主播画面",
                      f"badge={s['badge']!r}")
                check("A_stop_stream_released", not (s["video"] or {}).get("srcObject"),
                      f"srcObject={(s['video'] or {}).get('srcObject')}")
                check("A_stop_placeholder_visible", s["placeholder"] is True,
                      f"placeholder={s['placeholder']}")

                # ---------- B：WHIP 悬挂 → 10s 超时失败 ----------
                hang_event = asyncio.Event()

                async def hang_whip(route):
                    await hang_event.wait()

                await host.route(WHIP_URL_PATTERN, hang_whip)
                started = time.monotonic()
                await host.click("#liveCameraBtn")
                await host.wait_for_function(
                    "() => { const s = document.querySelector('#liveState');"
                    " return s && s.textContent.includes('摄像头连接中'); }",
                    timeout=4000)
                b0 = await live_state(host)
                check("B_connecting_badge", b0["badge"] == "摄像头连接中…",
                      f"badge={b0['badge']!r}")
                check("B_buttons_disabled_while_connecting",
                      bool((b0["camera"] or {}).get("disabled"))
                      and bool((b0["screen"] or {}).get("disabled")),
                      f"camera={b0['camera']} screen={b0['screen']}")
                try:
                    await host.wait_for_function(
                        "() => { const s = document.querySelector('#liveState');"
                        " return s && s.textContent === '摄像头连接失败'; }",
                        timeout=13000)
                except Exception as exc:
                    print("B_FAILURE_TIMEOUT", exc)
                elapsed = time.monotonic() - started
                await asyncio.sleep(0.3)
                b = await live_state(host)
                check("B_failure_badge", b["badge"] == "摄像头连接失败",
                      f"badge={b['badge']!r} elapsed={elapsed:.2f}s")
                check("B_failure_toast_mentions_screen",
                      "摄像头连接失败" in b["toast"] and "屏幕共享" in b["toast"],
                      f"toast={b['toast']!r}")
                check("B_buttons_restored",
                      (b["camera"] or {}).get("text") == "摄像头开播"
                      and not (b["camera"] or {}).get("disabled")
                      and not (b["screen"] or {}).get("disabled"),
                      f"camera={b['camera']} screen={b['screen']}")
                check("B_stream_released", not (b["video"] or {}).get("srcObject"),
                      f"srcObject={(b['video'] or {}).get('srcObject')}")
                check("B_timeout_window_10s", 9.0 <= elapsed <= 12.5,
                      f"elapsed={elapsed:.2f}s")
                await host.screenshot(path=str(SHOT_DIR / "h2-host-failed.png"))
                hang_event.set()
                await host.unroute(WHIP_URL_PATTERN)
                hang_event = None

                # ---------- C：观众自动探测 HLS → 8s 内起播 ----------
                ffmpeg_proc = start_rtmp_push()
                sync.start()
                ready = wait_static_hls_ready()
                print(f"HLS_STATIC_READY {ready} synced={sync.synced} err={sync.error!r}")
                check("C_static_hls_ready", ready,
                      f"synced={sync.synced} err={sync.error!r}")

                viewer_ctx = await browser.new_context(viewport={"width": 390, "height": 844})
                viewer = await viewer_ctx.new_page()
                attach(viewer)
                watch_started = time.monotonic()
                await viewer.goto(BASE + f"/#/live/{room_id}", wait_until="domcontentloaded")
                try:
                    await viewer.wait_for_function(
                        "() => { const v = document.querySelector('#livePlayer');"
                        " return v && v.dataset.hlsActive === '1'"
                        " && v.currentTime > 0.5; }", timeout=8000)
                except Exception as exc:
                    print("C_AUTOPLAY_TIMEOUT", exc)
                watch_elapsed = time.monotonic() - watch_started
                c = await live_state(viewer)
                v = c["video"] or {}
                check("C_viewer_autoplay",
                      v.get("hlsActive") == "1" and (v.get("currentTime") or 0) > 0.5,
                      f"t={v.get('currentTime')} hls={v.get('hlsActive')!r} "
                      f"badge={c['badge']!r}")
                check("C_autoplay_within_8s", watch_elapsed <= 8.0,
                      f"elapsed={watch_elapsed:.2f}s")
                check("C_auto_hls_source", HLS_SOURCE in (v.get("hlsSrc") or ""),
                      f"hlsSrc={v.get('hlsSrc')!r}")
                check("C_viewer_live_badge", "LIVE" in c["badge"], f"badge={c['badge']!r}")
                check("C_no_internal_term", "占位流已停用" not in c["body"],
                      "viewer body 无「占位流已停用」")
                await viewer.screenshot(path=str(SHOT_DIR / "h2-viewer-playing.png"))

                # ---------- E：结束直播 → 观众端「直播已结束」 ----------
                await host.click("[data-action='live-end']")
                try:
                    await viewer.wait_for_function(
                        "() => document.body.innerText.includes('直播已结束')",
                        timeout=15000)
                except Exception as exc:
                    print("E_END_TIMEOUT", exc)
                await asyncio.sleep(0.5)
                e = await live_state(viewer)
                h = await live_state(host)
                check("E_ended_text", "直播已结束" in e["body"], "viewer body 含结束文案")
                check("E_ended_badge", e["badge"] == "直播已结束",
                      f"badge={e['badge']!r}")
                check("E_no_internal_term",
                      "占位流已停用" not in h["body"]
                      and "占位流已停用" not in e["body"],
                      "host/viewer body 均无「占位流已停用」")
                await viewer.screenshot(path=str(SHOT_DIR / "h2-viewer-ended.png"))

                # ---------- D：无页面 JS 异常 ----------
                check("D_no_page_errors", len(page_errors) == 0,
                      f"{len(page_errors)}: {page_errors[:3]}")
            finally:
                if viewer_ctx is not None:
                    with contextlib.suppress(Exception):
                        await viewer_ctx.close()
                if host_ctx is not None:
                    with contextlib.suppress(Exception):
                        await host_ctx.close()
                await browser.close()
    finally:
        if hang_event is not None:
            hang_event.set()
        sync.stop()
        stop_rtmp_push(ffmpeg_proc)
        print("STOP procs=1")
        stop_service(proc)
        cleanup_copies()


async def main():
    try:
        await run()
    finally:
        print(f"checks={len(checks)} failures={len(failures)}")
        for item in failures:
            print("FAILED", item)


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(130)
    sys.exit(1 if failures else 0)
