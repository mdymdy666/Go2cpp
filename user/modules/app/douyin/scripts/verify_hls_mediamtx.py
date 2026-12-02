# -*- coding: utf-8 -*-
"""U16：MediaMTX 真实推流 → HLS → 前端 hls.js 播放 headless 验收。

链路：ffmpeg 循环推 v001.mp4 → MediaMTX(RTMP 1935) → HLS(8888)
      前端 #/live/<id>?hls=1&hls_url=<encoded master playlist> → hls.js(MSE)

前置：/tmp/mediamtx/mediamtx（v1.15.5 linux_amd64）已就位；脚本自动生成
mediamtx.yml（rtmp 1935 / hls 8888 / mpegts / all_others），并在收尾删除
/tmp/mediamtx（传 --keep-mediamtx 可保留）。
依赖：python3 + playwright chromium、支持 --serve 的 douyin 二进制（同 verify_hls.py）。

用法（模块根目录）：
  python3 scripts/verify_hls_mediamtx.py
期望：checks>=6 failures=0，exit 0，截图 .dsh_tmp/u16-shots/live-hls-mediamtx.png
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
TMP = Path("/var/tmp/douyin-u16")
SHOTS = REPO / ".dsh_tmp" / "u16-shots" / "live-hls-mediamtx.png"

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
hlsVariant: mpegts
hlsSegmentDuration: 1s
hlsAlwaysRemux: yes
webrtc: no
srt: no
paths:
  all_others:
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


def wait_mediamtx_hls(timeout=45.0):
    """等 master → 子 playlist（含 #EXTINF）→ 首个分片可 GET。"""
    deadline = time.time() + timeout
    last = "未开始"
    while time.time() < deadline:
        try:
            status, master = http_get(HLS_MASTER)
            text = master.decode("utf-8", errors="replace")
            if status == 200 and "#EXTM3U" in text:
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
                segs = [line.strip() for line in sub_text.splitlines()
                        if line.strip() and not line.startswith("#")]
                if not segs:
                    last = "子 playlist 无分片"
                    time.sleep(0.3)
                    continue
                seg_url = urllib.parse.urljoin(sub_url, segs[0])
                seg_status, seg_data = http_get(seg_url)
                return True, {
                    "master_bytes": len(master),
                    "sub": urllib.parse.urlsplit(sub_url).path,
                    "segment": urllib.parse.urlsplit(seg_url).path,
                    "segment_status": seg_status,
                    "segment_bytes": len(seg_data),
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


async def run_browser(mediamtx_state):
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
        page = await context.new_page()
        page.on("console", lambda msg: console_errors.append(f"[{msg.type}] {msg.text}")
                if msg.type == "error" else None)
        page.on("pageerror", lambda exc: page_errors.append(str(exc)))
        page.on("response", lambda res: http_errors.append(f"{res.status} {res.url}")
                if res.status >= 400 else None)
        page.on("response", lambda res: mm_hits.__setitem__("master", mm_hits["master"] + 1)
                if "127.0.0.1:8888" in res.url and ".m3u8" in res.url else None)
        page.on("response", lambda res: mm_hits.__setitem__("segments", mm_hits["segments"] + 1)
                if "127.0.0.1:8888" in res.url and ".ts" in res.url else None)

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
        try:
            await page.wait_for_function(
                """() => {
                  const v = document.querySelector('#livePlayer');
                  return !!v && v.dataset.hlsActive === '1'
                    && v.currentTime > 0.5 && v.readyState >= 2;
                }""",
                timeout=60000,
            )
        except Exception as exc:
            print(f"PLAYBACK_WAIT {type(exc).__name__}")
        startup = time.time() - t_open
        print(f"STARTUP_SECONDS {startup:.2f}")

        # 让播放稳定后再取状态与截图；HLS 直播切片持续滚动，此时不重建页面。
        await page.wait_for_timeout(2000)
        state = await page.evaluate(
            """() => {
              const v = document.querySelector('#livePlayer');
              const entries = performance.getEntriesByType('resource').map((e) => e.name);
              const segs = entries.filter((u) => u.includes('127.0.0.1:8888') && u.includes('.ts'));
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
                badge: (document.querySelector('#liveState') || {}).textContent || '',
                note: (document.querySelector('#liveHlsNote') || {}).textContent || '',
                mmSegments: segs.length,
              } : null;
            }"""
        )
        print("VIDEO_STATE " + json.dumps(state, ensure_ascii=False))
        print(f"MEDIAMTX_RESPONSES master={mm_hits['master']} segments={mm_hits['segments']}")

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
              mm_hits["segments"] >= 1 and bool(state) and state["mmSegments"] >= 1,
              f"response_segments={mm_hits['segments']} perf_segments={(state or {}).get('mmSegments', 0)}")
        check("hls.js 已加载", bool(state) and state["hlsLoaded"])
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

        ffmpeg = subprocess.Popen(
            ["ffmpeg", "-y", "-re", "-stream_loop", "-1", "-i", str(VIDEO),
             "-c", "copy", "-f", "flv", RTMP_URL],
            cwd=str(MODULE), stdout=subprocess.DEVNULL,
            stderr=(TMP / "ffmpeg.log").open("wb"), start_new_session=True,
        )
        t_stream = time.time()
        ok, mediamtx_state = wait_mediamtx_hls()
        first_seg = time.time() - t_stream
        print(f"MEDIAMTX_FIRST_SEGMENT_SECONDS {first_seg:.2f}")
        check("MediaMTX HLS master+子播放列表+首片可拉", ok, json.dumps(mediamtx_state, ensure_ascii=False))
        if not ok:
            raise RuntimeError(f"MediaMTX HLS 未就绪: {mediamtx_state}")
        check("首片 HTTP 200 且非空",
              mediamtx_state.get("segment_status") == 200 and mediamtx_state.get("segment_bytes", 0) > 1024,
              f"bytes={mediamtx_state.get('segment_bytes')}")

        import asyncio
        shot_ok = asyncio.run(run_browser(mediamtx_state))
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
