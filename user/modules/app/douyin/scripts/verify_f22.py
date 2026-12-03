#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""F22：摄像头错误分类 + 屏幕共享 fallback 验收（Playwright headless）。

A：假摄像头点「摄像头开播」→ WHIP 连接 + 本地 video 有画面（回归 U25）；
B：「屏幕共享开播」按钮存在，点击后必须有反馈（进入共享 / 明确 toast），不能静默；
C：注入 NotFoundError 的 getUserMedia → 提示「未检测到摄像头」且引导「屏幕共享」；
D：页面无 JS 异常 / 无 console error。

用法（cwd = user/modules/app/douyin）：
  python3 scripts/verify_f22.py                   # 8889 已在跑时自动复用
  python3 scripts/verify_f22.py --reuse-mediamtx  # 兼容参数（行为同上）

约束：只连 127.0.0.1；不 pkill；退出时只停本脚本启动的进程。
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
import time
import urllib.error
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]          # user/modules/app/douyin
REPO = ROOT.parents[3]                              # Go2cpp
SHOT_DIR = Path("/tmp/f22")
MTX_DIR = Path("/tmp/mediamtx")
MTX_BIN = MTX_DIR / "mediamtx"
MTX_CFG = MTX_DIR / "mediamtx.f22.yml"
MTX_LOG = MTX_DIR / "f22.log"
FALLBACK_BIN = Path("/var/tmp/u17/mediamtx.bin")
BASE = os.environ.get("BASE", "http://127.0.0.1:30080")
WHIP = os.environ.get("WHIP", "http://127.0.0.1:8889/live/demo/whip")
PASSWORD = "Passw0rd!"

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


def api(method, path, token=None, body=None, timeout=8.0, xff="10.22.0.1"):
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


def write_mediamtx_config():
    MTX_DIR.mkdir(parents=True, exist_ok=True)
    cfg = """logLevel: info
api: no
rtsp: no
srt: no
rtmp: no
hls: no
webrtc: yes
webrtcAddress: 127.0.0.1:8889
webrtcAllowOrigins: ['*']
paths:
  all_others:
"""
    MTX_CFG.write_text(cfg, encoding="utf-8")


def start_mediamtx():
    """8889 已在跑就复用（常驻实例不动）；否则起一个只开 WHIP 的临时实例。"""
    if port_open(8889):
        print("MEDIAMTX reuse 127.0.0.1:8889")
        return False
    if not MTX_BIN.exists():
        if FALLBACK_BIN.exists():
            MTX_DIR.mkdir(parents=True, exist_ok=True)
            shutil.copy2(FALLBACK_BIN, MTX_BIN)
            MTX_BIN.chmod(0o755)
        else:
            raise SystemExit(f"缺少 MediaMTX 二进制: {MTX_BIN}")
    write_mediamtx_config()
    log = open(MTX_LOG, "wb")
    procs.append(subprocess.Popen([str(MTX_BIN), str(MTX_CFG)], cwd=str(MTX_DIR),
                                  stdout=log, stderr=subprocess.STDOUT))
    for _ in range(60):
        if port_open(8889):
            print("MEDIAMTX started 127.0.0.1:8889")
            return True
        time.sleep(0.1)
    raise SystemExit("MediaMTX 启动超时，见 " + str(MTX_LOG))


def start_douyin():
    if port_open(30080):
        print("DOUYIN reuse 127.0.0.1:30080")
        return False
    binary = REPO / ".build-p204" / "user" / "modules" / "app" / "douyin" / "douyin"
    if not binary.exists():
        raise SystemExit(f"30080 未启动且找不到 douyin 二进制: {binary}")
    procs.append(subprocess.Popen(
        [str(binary), "--serve", "--config", "user/modules/app/douyin/config.ini"],
        cwd=str(REPO)))
    for _ in range(100):
        if port_open(30080):
            print("DOUYIN started 127.0.0.1:30080")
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


async def do_login(page, account):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authForm", timeout=15000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function(
        "() => location.hash.indexOf('#/login') < 0", timeout=20000)


async def toast_text(page):
    return await page.evaluate(
        "() => ((document.querySelector('#toast') || {}).textContent || '').trim()")


async def publish_state(page):
    return await page.evaluate(
        """() => {
          const v = document.querySelector('#livePlayer');
          const cam = document.querySelector('#liveCameraBtn');
          const scr = document.querySelector('#liveScreenBtn');
          return {
            video: v ? {srcObject: Boolean(v.srcObject), w: v.videoWidth,
                        h: v.videoHeight, active: v.dataset.cameraActive || ''} : null,
            camera: cam ? {text: cam.textContent.trim(), disabled: cam.disabled} : null,
            screen: scr ? {text: scr.textContent.trim(), disabled: scr.disabled} : null,
            badge: (document.querySelector('#liveState') || {}).textContent || '',
            toast: ((document.querySelector('#toast') || {}).textContent || '').trim(),
          };
        }""")


async def run(args):
    start_mediamtx()
    start_douyin()
    try:
        # 清掉 user01 遗留的 live 房间，保证本轮的「开播」从干净状态开始。
        token1 = login_api("user01", "10.22.0.1")
        _, rooms = api("GET", "/api/live/rooms", token=token1)
        for room in rooms.get("items", []):
            if room.get("status") == "live":
                api("POST", f"/api/live/{room['id']}/end", token=token1, xff="10.22.0.1")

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
                context = await browser.new_context(
                    viewport={"width": 390, "height": 844},
                    permissions=["camera", "microphone"],
                )
                page = await context.new_page()
                page.on("console", lambda msg: console_errors.append(
                    f"[{msg.type}] {msg.text}") if msg.type == "error" else None)
                page.on("pageerror", lambda exc: page_errors.append(str(exc)))

                await do_login(page, "user01")
                await page.goto(BASE + "/#/live", wait_until="domcontentloaded")
                await page.wait_for_selector("#liveTitle", timeout=15000)
                await page.fill("#liveTitle", "F22 屏幕共享验收")
                await page.click("[data-action='live-start']")
                await page.wait_for_function(
                    "() => /#\\/live\\/\\d+/.test(location.hash)", timeout=15000)
                room_id = int(re.search(r"#/live/(\d+)", page.url).group(1))
                print(f"ROOM {room_id}")
                await page.wait_for_selector("#liveCameraBtn", timeout=15000)

                # ---------- A：假摄像头 → WHIP（回归 U25） ----------
                await page.click("#liveCameraBtn")
                await page.wait_for_function(
                    "() => { const v = document.querySelector('#livePlayer');"
                    " return v && v.dataset.cameraActive === '1'; }", timeout=20000)
                try:
                    await page.wait_for_function(
                        "() => { const v = document.querySelector('#livePlayer');"
                        " return v && v.videoWidth > 0; }", timeout=8000)
                except Exception as exc:
                    print("A_VIDEO_WIDTH_TIMEOUT", exc)
                state = await publish_state(page)
                video = state["video"] or {}
                check("A_camera_srcobject", video.get("srcObject") is True,
                      f"srcObject={video.get('srcObject')}")
                check("A_camera_video_width", (video.get("w") or 0) > 0,
                      f"videoWidth={video.get('w')}x{video.get('h')}")
                check("A_camera_whip_connected", "WHIP" in state["badge"], state["badge"])

                # 停掉摄像头，给 B/C 留干净状态。
                await page.click("#liveCameraBtn")
                await page.wait_for_function(
                    "() => (document.querySelector('#liveCameraBtn') || {}).textContent"
                    " === '摄像头开播'", timeout=8000)

                # ---------- B：屏幕共享按钮存在 + 点击有反馈 ----------
                state = await publish_state(page)
                screen_btn = state["screen"] or {}
                check("B_screen_button_exists",
                      bool(state["screen"]) and "屏幕共享" in screen_btn.get("text", ""),
                      f"{screen_btn}")

                await page.click("#liveScreenBtn")
                # headless 下 getDisplayMedia 可能拒绝、也可能停在系统选择器；
                # 等 4s 收集 UI 反馈（进入共享 / toast / 按钮进入选择中）。
                await asyncio.sleep(4.0)
                state = await publish_state(page)
                screen_btn = state["screen"] or {}
                shared = (state["video"] or {}).get("active") == "1" \
                    and screen_btn.get("text") == "停止共享"
                pending = screen_btn.get("text") in ("选择中…",)
                feedback = shared or bool(state["toast"])
                check("B_screen_click_feedback", feedback,
                      f"shared={shared} pending={pending} toast={state['toast']!r} "
                      f"button={screen_btn.get('text')!r}")
                if shared:
                    # 进入共享后必须走同一条 WHIP 链路（H264、只推视频）。
                    try:
                        await page.wait_for_function(
                            "() => { const v = document.querySelector('#livePlayer');"
                            " return v && v.videoWidth > 0; }", timeout=8000)
                    except Exception as exc:
                        print("B_VIDEO_WIDTH_TIMEOUT", exc)
                    state = await publish_state(page)
                    video = state["video"] or {}
                    check("B_screen_whip_connected", "WHIP" in state["badge"],
                          state["badge"])
                    check("B_screen_video_width", (video.get("w") or 0) > 0,
                          f"videoWidth={video.get('w')}x{video.get('h')}")
                    # 再点一次停止，验证按钮与等待文案能恢复。
                    await page.click("#liveScreenBtn")
                    await page.wait_for_function(
                        "() => (document.querySelector('#liveScreenBtn') || {}).textContent"
                        " === '屏幕共享开播'", timeout=8000)
                    state = await publish_state(page)
                    check("B_screen_stop_restores_badge", "等待主播画面" in state["badge"],
                          state["badge"])
                await page.screenshot(path=str(SHOT_DIR / "f22-screen-button.png"))

                # ---------- C：NotFoundError → 分类提示 + 引导屏幕共享 ----------
                await page.evaluate(
                    """() => {
                      navigator.mediaDevices.getUserMedia = () =>
                        Promise.reject(new DOMException('x', 'NotFoundError'));
                    }""")
                await page.click("#liveCameraBtn")
                try:
                    await page.wait_for_function(
                        "() => { const t = document.querySelector('#toast');"
                        " return t && t.textContent.includes('未检测到摄像头'); }",
                        timeout=6000)
                except Exception as exc:
                    print("C_TOAST_TIMEOUT", exc)
                toast = await toast_text(page)
                check("C_notfound_toast", "未检测到摄像头" in toast, repr(toast))
                check("C_notfound_mentions_screen", "屏幕共享" in toast, repr(toast))
                await page.screenshot(path=str(SHOT_DIR / "f22-camera-error.png"))

                # ---------- D：无页面 JS 异常 ----------
                check("D_no_page_errors", len(page_errors) == 0,
                      f"{len(page_errors)}: {page_errors[:3]}")
                check("D_no_console_errors", len(console_errors) == 0,
                      f"{len(console_errors)}: {console_errors[:3]}")

                await page.click("[data-action='live-end']")
                await page.wait_for_function(
                    "() => document.body.innerText.includes('直播已结束')", timeout=15000)
                await context.close()
            finally:
                await browser.close()
    finally:
        print(f"STOP procs={len(procs)}")
        stop_all()


async def main(args):
    SHOT_DIR.mkdir(parents=True, exist_ok=True)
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
    parsed = parser.parse_args()
    try:
        sys.exit(asyncio.run(main(parsed)))
    except KeyboardInterrupt:
        stop_all()
        sys.exit(130)
