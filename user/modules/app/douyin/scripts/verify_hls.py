# -*- coding: utf-8 -*-
"""U13：HLS 本地演示链路 headless 验收。

流程：DB 副本 + media 软链 → 起 30097 隔离服务 → ffmpeg 循环生成 HLS 切片
→ Playwright 开播并打开 #/live/<id>?hls=1 → 断言 video 真在播 HLS、无 pageerror。
结束（含异常）删除 data/media/live/ 与临时服务，绝不 pkill 其他 douyin 进程。

用法（模块根目录）：
  python3 scripts/verify_hls.py
期望：checks>=4 failures=0，exit 0，截图 .dsh_tmp/u13-shots/live-hls.png
"""
import json
import os
import re
import shutil
import signal
import socket
import sqlite3
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

MODULE = Path(__file__).resolve().parents[1]
REPO = MODULE.parents[3]
MEDIA = MODULE / "data" / "media"
LIVE_DIR = MEDIA / "live"
DB_SRC = MODULE / "data" / "douyin.db"
STATIC = MODULE / "static"
SCHEMA = MODULE / "store" / "schema.sql"
TMP = Path("/var/tmp/douyin-u13")
SHOTS = REPO / ".dsh_tmp" / "u13-shots" / "live-hls.png"
BASE = "http://127.0.0.1:30097"
PORT = 30097
XFF = "203.0.113.13"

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


def wait_hls(timeout=20.0):
    playlist = LIVE_DIR / "demo.m3u8"
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            text = playlist.read_text(encoding="utf-8", errors="replace")
        except OSError:
            time.sleep(0.25)
            continue
        segments = list(LIVE_DIR.glob("*.ts"))
        if "#EXTINF" in text and segments and "#EXT-X-ENDLIST" not in text:
            return True, f"segments={len(segments)}"
        time.sleep(0.25)
    return False, "playlist/segments 未就绪"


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


def prepare():
    if port_busy(PORT):
        raise RuntimeError(f"端口 {PORT} 已被占用，拒绝启动（避免误杀他人进程）")
    if not DB_SRC.is_file():
        raise RuntimeError(f"缺少 DB: {DB_SRC}")
    if not (MEDIA / "videos" / "v001.mp4").is_file():
        raise RuntimeError("缺少 data/media/videos/v001.mp4")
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
    shutil.rmtree(LIVE_DIR, ignore_errors=True)
    LIVE_DIR.mkdir(parents=True)


async def run_browser():
    console_errors = []
    page_errors = []
    http_errors = []
    poll_hits = {"messages": 0, "viewers": 0}
    shot_ok = False
    async with async_playwright() as pw:
        browser = await pw.chromium.launch(headless=True, args=["--no-sandbox", "--hide-scrollbars"])
        context = await browser.new_context(
            viewport={"width": 390, "height": 844},
            device_scale_factor=1,
            extra_http_headers={"X-Forwarded-For": XFF},
        )
        page = await context.new_page()
        page.on("console", lambda msg: console_errors.append(f"[{msg.type}] {msg.text}")
                if msg.type == "error" else None)
        page.on("pageerror", lambda exc: page_errors.append(str(exc)))
        page.on("response", lambda res: http_errors.append(f"{res.status} {res.url}")
                if res.status >= 400 else None)
        page.on("response", lambda res: poll_hits.__setitem__(
            "messages", poll_hits["messages"] + 1)
            if re.search(r"/api/live/\d+/messages", res.url) else None)
        page.on("response", lambda res: poll_hits.__setitem__(
            "viewers", poll_hits["viewers"] + 1)
            if re.search(r"/api/live/\d+/viewers", res.url) else None)

        stamp = str(int(time.time()))[-6:]
        email = f"u13hls{stamp}@example.com"
        nickname = f"U13HLS{stamp}"
        password = "U13HlsPass123!"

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
        await page.fill("#liveTitle", f"U13 HLS 演示 {stamp}")
        await page.click("[data-action='live-start']")
        await page.wait_for_url(re.compile(r"#/live/\d+"), timeout=15000)
        room_id = int(page.url.split("?")[0].rsplit("/", 1)[-1])
        print(f"LIVE_ROOM {room_id}")

        await page.goto(BASE + f"/#/live/{room_id}?hls=1", wait_until="domcontentloaded")
        await page.wait_for_selector("#livePlayer", timeout=15000)
        try:
            await page.wait_for_function(
                """() => {
                  const v = document.querySelector('#livePlayer');
                  return !!v && v.dataset.hlsActive === '1'
                    && v.currentTime > 0.5 && v.readyState >= 2;
                }""",
                timeout=20000,
            )
        except Exception as exc:
            print(f"PLAYBACK_WAIT {type(exc).__name__}")

        # 让 2s 轮询至少再跑一拍，同时保留 HLS 播放稳定后的截图。
        await page.wait_for_timeout(2600)
        state = await page.evaluate(
            """() => {
              const v = document.querySelector('#livePlayer');
              return v ? {
                count: document.querySelectorAll('#livePlayer').length,
                src: v.src || '',
                currentSrc: v.currentSrc || '',
                currentTime: v.currentTime || 0,
                readyState: v.readyState,
                hlsActive: v.dataset.hlsActive || '',
                hlsSrc: v.dataset.hlsSrc || '',
                hlsLoaded: typeof window.Hls === 'function',
                badge: (document.querySelector('#liveState') || {}).textContent || '',
              } : null;
            }"""
        )
        print("VIDEO_STATE " + json.dumps(state, ensure_ascii=False))
        print(f"POLL_HITS messages={poll_hits['messages']} viewers={poll_hits['viewers']}")

        check("video 元素存在且唯一", bool(state) and state["count"] == 1)
        check("currentTime > 0.5", bool(state) and state["currentTime"] > 0.5,
              f"currentTime={(state or {}).get('currentTime', 0):.2f}")
        check("readyState >= 2", bool(state) and state["readyState"] >= 2,
              f"readyState={(state or {}).get('readyState', 0)}")
        check("HLS 分支已激活且播放列表为 demo.m3u8",
              bool(state) and state["hlsActive"] == "1" and "demo.m3u8" in state["hlsSrc"],
              f"hlsActive={state and state['hlsActive']} hlsSrc={state and state['hlsSrc']}")
        check("hls.js 已加载", bool(state) and state["hlsLoaded"])
        check("页面标注 HLS 演示流（本地切片）",
              bool(state) and "HLS 演示流（本地切片）" in state["badge"],
              state and state["badge"])
        check("video.src 为 MSE blob（hls.js 接管证据）",
              bool(state) and state["src"].startswith("blob:"),
              (state and state["src"][:48]) or "")
        check("无 pageerror", not page_errors, f"page_errors={len(page_errors)}")
        check("2s 弹幕/在线数轮询仍在跑",
              poll_hits["messages"] >= 2 and poll_hits["viewers"] >= 2,
              f"messages={poll_hits['messages']} viewers={poll_hits['viewers']}")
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


def main():
    ffmpeg = None
    server = None
    shot_ok = False
    try:
        prepare()
        binary = find_binary()
        print(f"BINARY {binary}")
        server = subprocess.Popen(
            [str(binary), "--config", str(TMP / "config.ini"), "--serve"],
            cwd=str(MODULE), stdout=subprocess.DEVNULL,
            stderr=(TMP / "server.log").open("wb"), start_new_session=True,
        )
        if not wait_http():
            raise RuntimeError("30097 服务未在 25s 内就绪")
        print("SERVER ready " + BASE)

        ffmpeg = subprocess.Popen(
            ["ffmpeg", "-y", "-re", "-stream_loop", "-1",
             "-i", "data/media/videos/v001.mp4", "-c", "copy", "-f", "hls",
             "-hls_time", "2", "-hls_list_size", "8",
             "-hls_flags", "delete_segments", "data/media/live/demo.m3u8"],
            cwd=str(MODULE), stdout=subprocess.DEVNULL,
            stderr=(TMP / "ffmpeg.log").open("wb"), start_new_session=True,
        )
        ok, detail = wait_hls()
        check("ffmpeg 已产出可播放的 HLS 直播列表", ok, detail)

        # MIME 只做记录：hls.js 按字节解析，Content-Type 不影响 MSE 播放。
        with urllib.request.urlopen(BASE + "/media/live/demo.m3u8", timeout=5) as resp:
            print(f"M3U8_MIME {resp.headers.get('Content-Type')} status={resp.status}")

        import asyncio
        shot_ok = asyncio.run(run_browser())
        check("截图已生成", shot_ok and SHOTS.is_file(), str(SHOTS))
    except Exception as exc:
        failures.append(f"异常: {exc}")
        print(f"ERROR {type(exc).__name__}: {exc}")
        for name in ("server.log", "ffmpeg.log"):
            log = TMP / name
            if log.is_file():
                print(f"--- {name} tail ---")
                print("\n".join(log.read_text(encoding="utf-8", errors="replace").splitlines()[-15:]))
    finally:
        stop_proc(ffmpeg, "ffmpeg")
        stop_proc(server, "douyin --serve")
        shutil.rmtree(LIVE_DIR, ignore_errors=True)
        print(f"CLEANUP live_exists={LIVE_DIR.exists()} path={LIVE_DIR}")

    print(f"checks={checks} failures={len(failures)}")
    if failures:
        print("FAILURES " + "; ".join(failures))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
