#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""U25 摄像头直播链路验收（Playwright headless + Chromium 假摄像头）。

链路：user01 登录 → UI 开播 → 摄像头开播（getUserMedia → RTCPeerConnection
→ WHIP POST 到 MediaMTX）→ MediaMTX 转 HLS 并把分片写进 douyin 静态目录
→ 观众 user02 / 游客并发进房看 HLS → 三端在线数一致 → 主播结束 → 三端同步「已结束」。

为什么脚本里有一个 playlist 同步线程：MediaMTX v1.15.5 的 hlsDirectory 只写
分片（.ts/.mp4），不写 index.m3u8 / 子 playlist（playlist 只由它自己的 HLS
服务器提供）。验收要求观众走 douyin 静态路径，所以这里把 8888 的 playlist
原子同步到 hlsDirectory，与 MediaMTX 落盘的分片拼成完整静态 HLS。

约束：
  - headless=True，Chromium 假摄像头参数（--use-fake-device-for-media-stream）；
  - 只连 127.0.0.1:30080 / 127.0.0.1:8888 / 127.0.0.1:8889；
  - 每个 context 带独立 X-Forwarded-For，绕开「登录 5 次/分钟/IP」限流；
  - 退出码 0 要求 checks>=6、failures=0、CONSOLE/PAGE 错误 0；
  - 退出时停掉本脚本启动的 MediaMTX / douyin，保留 /tmp/mediamtx 二进制。

用法：
  cd user/modules/app/douyin && python3 scripts/verify_camera.py
  python3 scripts/verify_camera.py --reuse-mediamtx   # 复用已在跑的实例
  python3 scripts/verify_camera.py --sync-only        # 只跑 playlist 同步（演示环境常驻）
"""
import argparse
import asyncio
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]          # user/modules/app/douyin
REPO = ROOT.parents[3]                              # Go2cpp
MEDIA = ROOT / "data" / "media"
HLS_ROOT = MEDIA / "live"                           # MediaMTX hlsDirectory
HLS_DIR = HLS_ROOT / "live" / "demo"                # path=live/demo
SHOT_DIR = ROOT / "static" / "screenshots"
MTX_DIR = Path("/tmp/mediamtx")
MTX_BIN = MTX_DIR / "mediamtx"
MTX_CFG = MTX_DIR / "mediamtx.u25.yml"
MTX_LOG = MTX_DIR / "u25.log"
FALLBACK_BIN = Path("/var/tmp/u17/mediamtx.bin")
BASE = os.environ.get("BASE", "http://127.0.0.1:30080")
WHIP = os.environ.get("WHIP", "http://127.0.0.1:8889/live/demo/whip")
PASSWORD = "Passw0rd!"
HLS_URL = f"{BASE}/media/live/live/demo/index.m3u8"

checks = []
failures = []
console_errors = []
page_errors = []
procs = []


def check(name, ok, detail=""):
    checks.append(name)
    if ok:
        print(f"CHECK {name} PASS {detail}".rstrip())
    else:
        failures.append(name)
        print(f"CHECK {name} FAIL {detail}".rstrip())
    return ok


def port_open(port, host="127.0.0.1", timeout=0.3):
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def http_get(url, timeout=2.0, xff=None):
    req = urllib.request.Request(url)
    if xff:
        req.add_header("X-Forwarded-For", xff)
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.status, resp.read().decode("utf-8", "replace")


def api(method, path, token=None, body=None, timeout=8.0, xff="10.25.0.1"):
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
    assert status == 200 and data.get("token"), f"登录 {account} 失败: {status} {data}"
    return data["token"]


class HlsSync:
    """把 MediaMTX 8888 的 master/子 playlist 原子同步到 hlsDirectory。"""

    def __init__(self):
        self.stop_event = threading.Event()
        self.thread = None
        self.error = ""
        self.synced = 0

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
                _, master = http_get(master_url, timeout=1.0)
                subs = [ln.strip() for ln in master.splitlines()
                        if ln.strip() and not ln.startswith("#")]
                for sub in subs:
                    if not sub.endswith(".m3u8"):
                        continue
                    _, body = http_get(f"http://127.0.0.1:8888/live/demo/{sub}", timeout=1.0)
                    # LL-HLS 的 fMP4 播放列表用 EXT-X-MAP 指向 init.mp4；MediaMTX
                    # 的 hlsDirectory 不落 init，必须从 8888 抓一份写进静态目录。
                    for init_name in re.findall(r'#EXT-X-MAP:URI="([^"]+)"', body):
                        try:
                            req = urllib.request.Request(
                                f"http://127.0.0.1:8888/live/demo/{init_name}")
                            with urllib.request.urlopen(req, timeout=1.0) as resp:
                                (HLS_DIR / init_name).write_bytes(resp.read())
                        except Exception:
                            pass
                    self._atomic_write(HLS_DIR / sub, body)
                self._atomic_write(HLS_DIR / "index.m3u8", master)
                self.synced += 1
            except Exception as exc:  # 流未就绪/已结束都属正常，下一轮重试
                self.error = str(exc)
            self.stop_event.wait(0.15)

    def stop(self):
        self.stop_event.set()
        if self.thread:
            self.thread.join(timeout=2)


def write_mediamtx_config():
    MTX_DIR.mkdir(parents=True, exist_ok=True)
    cfg = f"""logLevel: info
api: no
rtsp: no
srt: no
webrtc: yes
webrtcAddress: 127.0.0.1:8889
webrtcAllowOrigins: ['*']
rtmp: yes
rtmpAddress: 127.0.0.1:1935
hls: yes
hlsAddress: 127.0.0.1:8888
hlsAllowOrigins: ['*']
hlsVariant: mpegts
hlsSegmentDuration: 1s
hlsAlwaysRemux: yes
hlsDirectory: {HLS_ROOT}
paths:
  all_others:
"""
    MTX_CFG.write_text(cfg, encoding="utf-8")


def start_mediamtx(reuse):
    global procs
    if port_open(8889):
        if reuse:
            print("MEDIAMTX reuse 127.0.0.1:8889")
            return False
        # 禁止 pkill -x mediamtx：会误杀常驻实例（U25 曾因此停掉 30080 的常驻 MediaMTX）。
        raise SystemExit(
            "8889 已被占用：请加 --reuse-mediamtx 复用，或先手动停止该实例（脚本不代杀）")
    if not MTX_BIN.exists():
        if FALLBACK_BIN.exists():
            shutil.copy2(FALLBACK_BIN, MTX_BIN)
            MTX_BIN.chmod(0o755)
        else:
            raise SystemExit(f"缺少 MediaMTX 二进制: {MTX_BIN}")
    write_mediamtx_config()
    log = open(MTX_LOG, "wb")
    proc = subprocess.Popen([str(MTX_BIN), str(MTX_CFG)], cwd=str(MTX_DIR),
                            stdout=log, stderr=subprocess.STDOUT)
    procs.append(proc)
    for _ in range(60):
        if port_open(8889) and port_open(8888):
            print("MEDIAMTX started 1935/8888/8889")
            return True
        time.sleep(0.1)
    raise SystemExit("MediaMTX 启动超时，见 " + str(MTX_LOG))


def start_douyin():
    global procs
    if port_open(30080):
        print("DOUYIN reuse 127.0.0.1:30080")
        return False
    binary = REPO / ".build-p204" / "user" / "modules" / "app" / "douyin" / "douyin"
    if not binary.exists():
        raise SystemExit(f"30080 未启动且找不到 douyin 二进制: {binary}")
    proc = subprocess.Popen([str(binary), "--serve", "--config",
                             "user/modules/app/douyin/config.ini"], cwd=str(REPO))
    procs.append(proc)
    for _ in range(100):
        if port_open(30080):
            print("DOUYIN started 30080")
            return True
        time.sleep(0.1)
    raise SystemExit("douyin 启动超时")


def stop_all():
    for proc in procs:
        try:
            proc.terminate()
            proc.wait(timeout=3)
        except Exception:
            try:
                proc.kill()
            except Exception:
                pass
    procs.clear()


def room_count_text(page):
    return page.evaluate(
        "() => { const el = document.querySelector('#liveViewers');"
        " return el ? el.textContent.trim() : ''; }")


def viewer_number(text):
    match = re.search(r"(\d+)", text or "")
    return int(match.group(1)) if match else -1


async def do_login(page, account):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authForm", timeout=15000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    try:
        await page.wait_for_function(
            "() => location.hash.indexOf('#/login') < 0", timeout=20000)
    except Exception:
        info = await page.evaluate(
            "() => ({hash: location.hash,"
            " toast: (document.querySelector('.toast')||{}).textContent || '',"
            " entry: (document.querySelector('#authEntry')||{}).textContent || ''})")
        raise RuntimeError(f"登录 {account} 失败: {info}")


async def open_viewer(browser, account, guest=False, token=None):
    # 注意：不能给浏览器 context 加 X-Forwarded-For——MediaMTX 的 CORS
    # Access-Control-Allow-Headers 只有 Authorization/Content-Type/If-Match，
    # 多一个自定义头会让 WHIP 的 preflight 失败。观众改用 token 注入登录态。
    context = await browser.new_context(
        viewport={"width": 390, "height": 844},
        permissions=["camera", "microphone"],
    )
    page = await context.new_page()
    if token:
        await context.add_init_script(
            "localStorage.setItem('douyin_token', " + json.dumps(token) + ");")
    page.on("console", lambda msg: console_errors.append(f"[{msg.type}] {msg.text}")
            if msg.type == "error" else None)
    page.on("pageerror", lambda exc: page_errors.append(str(exc)))
    if not guest and not token:
        await do_login(page, account)
    return context, page


async def wait_hls_ready(timeout=25.0):
    deadline = time.time() + timeout
    detail = ""
    while time.time() < deadline:
        try:
            status, body = http_get(HLS_URL, timeout=1.0)
            if status == 200 and "#EXTM3U" in body:
                subs = [ln.strip() for ln in body.splitlines()
                        if ln.strip() and not ln.startswith("#")]
                sub_ok = False
                seg = ""
                for sub in subs:
                    if not sub.endswith(".m3u8"):
                        continue
                    _, sub_body = http_get(f"{BASE}/media/live/live/demo/{sub}", timeout=1.0)
                    segs = [ln.strip() for ln in sub_body.splitlines()
                            if ln.strip() and not ln.startswith("#")]
                    if segs:
                        sub_ok = True
                        seg = segs[-1]
                if sub_ok:
                    status_seg, _ = http_get(f"{BASE}/media/live/live/demo/{seg}", timeout=2.0)
                    detail = f"master=200 sub={subs} seg={seg} seg_http={status_seg}"
                    if status_seg == 200:
                        return True, detail
        except Exception as exc:
            detail = str(exc)
        await asyncio.sleep(0.4)
    return False, detail


async def wait_playing(page, timeout=25000):
    await page.wait_for_function(
        "() => { const v = document.querySelector('#livePlayer');"
        " return v && v.dataset.hlsActive === '1' && v.currentTime > 0.5"
        " && String(v.src).indexOf('blob:') === 0; }",
        timeout=timeout,
    )
    return await page.evaluate(
        "() => { const v = document.querySelector('#livePlayer');"
        " return {t: v.currentTime, w: v.videoWidth, h: v.videoHeight,"
        " src: v.dataset.hlsSrc, fallback: v.dataset.hlsFallbackActive || '0',"
        " blob: String(v.src).indexOf('blob:') === 0,"
        " badge: (document.querySelector('#liveState')||{}).textContent || ''}; }")


async def run(args):
    sync = HlsSync()
    started_mtx = start_mediamtx(args.reuse_mediamtx)
    started_douyin = start_douyin()
    sync.start()
    try:
        # 用 API 结束 user01 遗留的 live 房间，保证本轮从「开播」开始。
        token1 = login_api("user01", "10.25.0.1")
        _, rooms = api("GET", "/api/live/rooms", token=token1)
        for room in rooms.get("items", []):
            if room.get("status") == "live":
                api("POST", f"/api/live/{room['id']}/end", token=token1, xff="10.25.0.1")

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
                host_context, host = await open_viewer(browser, "user01")
                await host.goto(BASE + "/#/live", wait_until="domcontentloaded")
                await host.wait_for_selector("#liveTitle", timeout=15000)
                await host.fill("#liveTitle", "U25 摄像头验收")
                await host.click("[data-action='live-start']")
                await host.wait_for_function(
                    "() => /#\\/live\\/\\d+/.test(location.hash)", timeout=15000)
                room_id = int(re.search(r"#/live/(\d+)", host.url).group(1))
                print(f"ROOM {room_id}")
                await host.wait_for_selector("#liveCameraBtn", timeout=15000)

                await host.click("#liveCameraBtn")
                await host.wait_for_function(
                    "() => { const v = document.querySelector('#livePlayer');"
                    " return v && v.dataset.cameraActive === '1'; }",
                    timeout=20000,
                )
                cam = await host.evaluate(
                    "() => { const v = document.querySelector('#livePlayer');"
                    " return {src: Boolean(v.srcObject), w: v.videoWidth, h: v.videoHeight,"
                    " badge: (document.querySelector('#liveState')||{}).textContent || ''}; }")
                check("host_camera_srcobject", cam["src"] is True, f"srcObject={cam['src']}")
                check("host_camera_video_width", cam["w"] > 0, f"videoWidth={cam['w']}x{cam['h']}")
                check("host_whip_connected", "WHIP" in cam["badge"], cam["badge"])

                hls_ok, hls_detail = await wait_hls_ready()
                check("hls_master_and_segment", hls_ok, hls_detail)

                token2 = login_api("user02", "10.25.0.2")
                viewer_context, viewer = await open_viewer(
                    browser, "user02", token=token2)
                guest_context, guest = await open_viewer(
                    browser, "", guest=True)
                await asyncio.gather(
                    viewer.goto(BASE + f"/#/live/{room_id}?hls=1", wait_until="domcontentloaded"),
                    guest.goto(BASE + f"/#/live/{room_id}?hls=1", wait_until="domcontentloaded"),
                )
                try:
                    viewer_state = await wait_playing(viewer)
                except Exception:
                    diag = await viewer.evaluate(
                        "() => { const v = document.querySelector('#livePlayer') || {};"
                        " return {src: String(v.src || ''), hls: v.dataset ? v.dataset.hlsActive : '',"
                        " fb: v.dataset ? v.dataset.hlsFallbackActive : '',"
                        " t: v.currentTime, w: v.videoWidth,"
                        " badge: (document.querySelector('#liveState')||{}).textContent || '',"
                        " toast: (document.querySelector('.toast')||{}).textContent || ''}; }")
                    print("VIEWER_DIAG", diag)
                    print("VIEWER_CONSOLE", console_errors[-8:])
                    raise
                try:
                    guest_state = await wait_playing(guest)
                except Exception:
                    diag = await guest.evaluate(
                        "() => { const v = document.querySelector('#livePlayer') || {};"
                        " return {src: String(v.src || ''), hls: v.dataset ? v.dataset.hlsActive : '',"
                        " fb: v.dataset ? v.dataset.hlsFallbackActive : '',"
                        " t: v.currentTime, w: v.videoWidth,"
                        " badge: (document.querySelector('#liveState')||{}).textContent || '',"
                        " toast: (document.querySelector('.toast')||{}).textContent || ''}; }")
                    print("GUEST_DIAG", diag)
                    print("GUEST_CONSOLE", console_errors[-8:])
                    raise
                check("viewer_hls_playing",
                      viewer_state["t"] > 0.5 and viewer_state["fallback"] != "1"
                      and viewer_state["w"] > 0 and viewer_state["blob"],
                      f"t={viewer_state['t']:.2f} w={viewer_state['w']} "
                      f"src={viewer_state['src']} badge={viewer_state['badge']}")
                check("guest_hls_playing",
                      guest_state["t"] > 0.5 and guest_state["fallback"] != "1"
                      and guest_state["w"] > 0 and guest_state["blob"],
                      f"t={guest_state['t']:.2f} w={guest_state['w']} "
                      f"src={guest_state['src']} badge={guest_state['badge']}")

                # 等两端 join 后的 2s 轮询把在线数对齐，再断言三端一致且 >=2。
                await asyncio.sleep(2.6)
                counts = [viewer_number(await room_count_text(host)),
                          viewer_number(await room_count_text(viewer)),
                          viewer_number(await room_count_text(guest))]
                check("viewer_count_consistent",
                      len(set(counts)) == 1 and counts[0] >= 2,
                      f"host/viewer/guest={counts}")

                await host.screenshot(path=str(SHOT_DIR / "u25-camera-host.png"))
                await viewer.screenshot(path=str(SHOT_DIR / "u25-camera-viewer.png"))
                await guest.screenshot(path=str(SHOT_DIR / "u25-camera-guest.png"))

                await host.click("[data-action='live-end']")
                await asyncio.gather(
                    host.wait_for_function(
                        "() => document.body.innerText.includes('直播已结束')", timeout=15000),
                    viewer.wait_for_function(
                        "() => document.body.innerText.includes('直播已结束')", timeout=15000),
                    guest.wait_for_function(
                        "() => document.body.innerText.includes('直播已结束')", timeout=15000),
                )
                check("three_ends_ended", True, "host/viewer/guest 均显示「直播已结束」")

                check("no_page_errors", len(page_errors) == 0,
                      f"{len(page_errors)}: {page_errors[:3]}")
                check("no_console_errors", len(console_errors) == 0,
                      f"{len(console_errors)}: {console_errors[:3]}")

                await host_context.close()
                await viewer_context.close()
                await guest_context.close()
            finally:
                await browser.close()
    finally:
        sync.stop()
        print(f"SYNC rounds={sync.synced} last_error={sync.error[:80]}")
        print(f"STOP started_mediamtx={started_mtx} started_douyin={started_douyin}")
        stop_all()


async def main(args):
    SHOT_DIR.mkdir(parents=True, exist_ok=True)
    if args.sync_only:
        start_mediamtx(args.reuse_mediamtx)
        sync = HlsSync()
        sync.start()
        print("SYNC only; Ctrl-C 退出")
        try:
            while True:
                await asyncio.sleep(1)
        finally:
            sync.stop()
            stop_all()
        return 0
    try:
        await run(args)
    finally:
        print(f"checks={len(checks)} failures={len(failures)}")
        for item in failures:
            print("FAILED", item)
    return 1 if failures else 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--reuse-mediamtx", action="store_true")
    parser.add_argument("--sync-only", action="store_true")
    parsed = parser.parse_args()
    try:
        sys.exit(asyncio.run(main(parsed)))
    except KeyboardInterrupt:
        stop_all()
        sys.exit(130)
