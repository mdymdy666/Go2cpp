#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H42 直播推流「断流检测 + 自动恢复」验收（headless Chrome + fake camera）。

背景
  用户报「直播一段时间自己断开」：主播 UI 仍显示 LIVE，MediaMTX 已无 publisher，
  日志 `[WebRTC] session closed: peer connection closed`。根因是
  `startWhipPublish` 的 connectionstatechange 在 connected（settled=true）后
  直接 return，后续 disconnected/failed 被忽略。

本脚本验证
  1. 主播 fake camera 推流到 MediaMTX（独立 path `live/h42`）→ publishState=live；
  2. 断流（__forcePcFail 遮蔽 connectionState=failed 并派发事件）后自动恢复：
     3 次内回到 publishState=live、badge 回 LIVE；
  3. 推流恢复后观众端 WHEP 能重新连上（MediaMTX `live/h42`）；
  4. 事件丢失兜底：不派发事件时，10s 心跳仍能发起恢复；
  5. 3 次恢复全失败（断网）→ publishState=failed、badge「推流已断开」、不假装 LIVE。

隔离
  端口 30196；DB 副本 /var/tmp/douyin-h42/douyin.db；media 软链；推流 path
  live/h42（不碰用户正在直播的 live/demo）；只复用已就绪的 MediaMTX 8888/8889，
  不重启、不碰 30080 生产实例。

用法（仓库根目录）
  python3 scripts/verify_publish_recovery.py
  python3 scripts/verify_publish_recovery.py --timeout 45
输出
  checks=N failures=0；退出码 0 全过 / 1 有失败。
"""
import argparse
import asyncio
import json
import os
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

REPO = Path(__file__).resolve().parents[1]
MODULE = REPO / "user/modules/app/douyin"
WORK = Path("/var/tmp/douyin-h42")
PORT = int(os.environ.get("H42_PORT", "30196"))
BASE = f"http://127.0.0.1:{PORT}"
DB_SRC = MODULE / "data/douyin.db"
MEDIA_SRC = MODULE / "data/media"
SCHEMA = MODULE / "store/schema.sql"
STATIC = MODULE / "static"
BIN = REPO / ".build-gmp/user/modules/app/douyin/douyin"
PASSWORD = "Passw0rd!"
PATH_CANDIDATES = ["live/h42", "live/h42b"]
MTX_HLS = "http://127.0.0.1:8888"
MTX_WHEP = "http://127.0.0.1:8889"

checks = 0
failures = []
page_errors = []
console_errors = []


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


def pick_path():
    for path in PATH_CANDIDATES:
        if http_status(f"{MTX_HLS}/{path}/index.m3u8") != 200:
            return path
    return PATH_CANDIDATES[-1]


def prepare():
    if port_busy(PORT):
        raise RuntimeError(f"端口 {PORT} 已被占用，拒绝启动")
    for port in (8888, 8889):
        if not port_busy(port):
            raise RuntimeError(f"MediaMTX 端口 {port} 未监听，本脚本只复用已就绪的基础设施")
    if not BIN.is_file():
        raise RuntimeError(f"缺少 douyin 二进制: {BIN}")
    if not DB_SRC.is_file():
        raise RuntimeError(f"缺少 DB: {DB_SRC}")
    shutil.rmtree(WORK, ignore_errors=True)
    WORK.mkdir(parents=True)
    src = sqlite3.connect(f"file:{DB_SRC}?mode=ro", uri=True)
    dst = sqlite3.connect(str(WORK / "douyin.db"))
    with dst:
        src.backup(dst)
    src.close()
    dst.close()
    (WORK / "media").symlink_to(MEDIA_SRC)
    (WORK / "config.ini").write_text(
        f"host = 127.0.0.1\nport = {PORT}\n"
        f"data_dir = {WORK}\nschema_path = {SCHEMA}\n"
        f"static_dir = {STATIC}\nworkers = 64\n",
        encoding="utf-8",
    )
    print(f"PREPARE db={WORK / 'douyin.db'} port={PORT}")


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


def cleanup_path(path):
    """只删本脚本自己的 HLS 落盘目录（live/h42*），绝不碰 live/demo。"""
    target = (MEDIA_SRC / "live" / path.split("/", 1)[1]).resolve()
    allowed = (MEDIA_SRC / "live").resolve()
    if target.parent != allowed or not target.name.startswith("h42"):
        print(f"CLEANUP skip {target}")
        return
    shutil.rmtree(target, ignore_errors=True)
    print(f"CLEANUP {target}")


INIT_JS = r"""
(() => {
  window.__gumCalls = 0;
  try {
    const md = navigator.mediaDevices;
    if (md && md.getUserMedia) {
      const orig = md.getUserMedia.bind(md);
      md.getUserMedia = (...args) => {
        window.__gumCalls += 1;
        return orig(...args);
      };
    }
  } catch (e) { window.__gumPatchError = String(e); }
  try {
    const Orig = window.RTCPeerConnection;
    window.__pcs = [];
    window.RTCPeerConnection = new Proxy(Orig, {
      construct(target, args) {
        const pc = new target(...args);
        window.__pcs.push(pc);
        window.__lastPc = pc;
        return pc;
      },
    });
  } catch (e) { window.__pcPatchError = String(e); }
})();
"""

HOST_STATE_JS = r"""
() => {
  const b = document.querySelector('#liveState');
  const v = document.querySelector('#livePlayer');
  const d = window.__liveDiag ? window.__liveDiag() : {};
  return {
    badge: b ? b.textContent : '',
    publishState: d.publishState,
    pcState: d.pcState,
    hasCamera: d.hasCamera,
    recoverAttempt: d.recoverAttempt,
    recovery: window.__liveRecovery || null,
    cameraActive: v ? v.dataset.cameraActive : null,
    videoTime: v ? v.currentTime : -1,
    toast: (document.querySelector('#toast') || {}).textContent || '',
    gum: window.__gumCalls || 0,
    pcs: (window.__pcs || []).length,
  };
}
"""

VIEWER_STATE_JS = r"""
() => {
  const v = document.querySelector('#livePlayer');
  const b = document.querySelector('#liveState');
  return {
    whep: window.__whepState || null,
    whepFallback: v ? v.dataset.whepFallback : null,
    whepActive: v ? v.dataset.whepActive : null,
    hlsActive: v ? v.dataset.hlsActive : null,
    currentTime: v ? v.currentTime : -1,
    paused: v ? v.paused : null,
    readyState: v ? v.readyState : -1,
    badge: b ? b.textContent : '',
  };
}
"""


async def wait_state(page, expr, timeout):
    """轮询 HOST_STATE_JS，返回最后一次快照。"""
    deadline = time.time() + timeout
    snap = None
    while time.time() < deadline:
        try:
            snap = await page.evaluate(HOST_STATE_JS)
        except Exception:
            snap = None
        if snap and expr(snap):
            return snap
        await page.wait_for_timeout(120)
    return snap


async def run(room_id, token, path, timeout):
    url = f"{BASE}/#/live/{room_id}"
    whip = f"{MTX_WHEP}/{path}/whip"
    whep = f"{MTX_WHEP}/{path}/whep"
    hls = f"{MTX_HLS}/{path}/index.m3u8"
    host_url = f"{url}?whip_url={urllib.parse.quote(whip, safe='')}"
    print(f"WHIP_URL {whip}")

    async with async_playwright() as pw:
        browser = await pw.chromium.launch(
            headless=True,
            args=[
                "--use-fake-device-for-media-stream",
                "--use-fake-ui-for-media-stream",
                "--autoplay-policy=no-user-gesture-required",
                "--no-sandbox",
                "--disable-dev-shm-usage",
            ],
        )
        host_ctx = await browser.new_context()
        await host_ctx.add_init_script(script=INIT_JS)
        await host_ctx.add_init_script(
            "try { sessionStorage.setItem('douyin_token', %s); } catch (e) {}"
            % json.dumps(token))
        page = await host_ctx.new_page()
        page.on("pageerror", lambda exc: page_errors.append(str(exc)))
        page.on("console", lambda msg: console_errors.append(msg.text)
                if msg.type == "error" else None)

        await page.goto(host_url, wait_until="domcontentloaded")
        await page.wait_for_selector("#liveCameraBtn", state="visible", timeout=20000)
        await page.click("#liveCameraBtn")
        snap = await wait_state(page, lambda s: s["publishState"] == "live", 25)
        print("HOST_LIVE " + json.dumps(snap, ensure_ascii=False))
        check("初始推流 publishState=live", bool(snap) and snap["publishState"] == "live",
              snap and snap["publishState"])
        check("初始推流 pcState=connected", bool(snap) and snap["pcState"] == "connected",
              snap and snap["pcState"])
        check("badge 含 LIVE", bool(snap) and "LIVE" in snap["badge"],
              snap and snap["badge"])
        check("getUserMedia 恰好 1 次", bool(snap) and snap["gum"] == 1,
              snap and snap["gum"])

        # MediaMTX 证据：HLS 200 说明 WHIP 推流已进 muxer。
        hls_ready = False
        for _ in range(24):
            if http_status(hls) == 200:
                hls_ready = True
                break
            await page.wait_for_timeout(500)
        check("MediaMTX HLS 200（推流真实到达 MediaMTX）", hls_ready, hls)

        # ---------- 用例 A：failed 事件 → 自动恢复 ----------
        forced = await page.evaluate("() => window.__forcePcFail()")
        started = time.time()
        snap = await wait_state(
            page,
            lambda s: bool(s["recovery"]) and s["recovery"].get("state") in ("recovered", "failed"),
            30)
        elapsed = round(time.time() - started, 2)
        rec = (snap or {}).get("recovery") or {}
        print(f"RECOVERY_A {json.dumps(rec, ensure_ascii=False)} elapsed={elapsed}s")
        check("__forcePcFail 触发断流", forced is True, forced)
        check("断流后自动恢复（__liveRecovery=recovered）",
              rec.get("state") == "recovered", rec)
        check("恢复后 publishState=live", bool(snap) and snap["publishState"] == "live",
              snap and snap["publishState"])
        check("恢复后 badge 回 LIVE", bool(snap) and "LIVE" in snap["badge"],
              snap and snap["badge"])
        check("恢复尝试次数 <= 3", 0 < int(rec.get("attempts") or 0) <= 3,
              rec.get("attempts"))
        check("恢复耗时 < 15s", elapsed < 15, f"{elapsed}s")
        # 事件驱动必须在几秒内完成；只有 10s 心跳兜底才会 >6s——变异删掉
        # connectionstatechange 后半段时这条会红，证明检测路径真的在起作用。
        check("断流后 6s 内自动恢复（事件驱动，非心跳兜底）", elapsed < 6, f"{elapsed}s")
        check("恢复后 toast=推流已自动恢复",
              bool(snap) and "推流已自动恢复" in (snap.get("toast") or ""),
              snap and snap.get("toast"))

        # ---------- 用例 B：推流恢复后观众端重新连上 WHEP ----------
        viewer_ctx = await browser.new_context()
        viewer = await viewer_ctx.new_page()
        viewer.on("pageerror", lambda exc: page_errors.append("viewer:" + str(exc)))
        viewer_url = f"{url}?whep_url={urllib.parse.quote(whep, safe='')}"
        await viewer.goto(viewer_url, wait_until="domcontentloaded")
        await viewer.wait_for_selector("#livePlayer", timeout=15000)
        vsnap = None
        for _ in range(50):
            vsnap = await viewer.evaluate(VIEWER_STATE_JS)
            if vsnap and vsnap.get("whep") and vsnap["whep"].get("state") in ("connected", "failed"):
                break
            await viewer.wait_for_timeout(200)
        print("VIEWER " + json.dumps(vsnap, ensure_ascii=False))
        check("推流恢复后观众 WHEP 连接成功",
              bool(vsnap) and (vsnap.get("whep") or {}).get("state") == "connected",
              vsnap and vsnap.get("whep"))
        played = None
        for _ in range(50):
            played = await viewer.evaluate(VIEWER_STATE_JS)
            if played and played["currentTime"] > 1.0:
                break
            await viewer.wait_for_timeout(200)
        check("观众端 video 播放中（currentTime>1）",
              bool(played) and played["currentTime"] > 1.0,
              played and f"t={played['currentTime']:.2f}s")
        await viewer_ctx.close()

        # ---------- 用例 C：事件丢失 → 10s 心跳兜底 ----------
        await page.evaluate("() => window.__forcePcFail(false)")
        snap = await wait_state(
            page,
            lambda s: bool(s["recovery"]) and s["recovery"].get("state") == "recovering",
            20)
        rec = (snap or {}).get("recovery") or {}
        print(f"HEARTBEAT_TRIGGER {json.dumps(rec, ensure_ascii=False)}")
        check("事件丢失时 10s 心跳仍能发起恢复",
              bool(rec) and str(rec.get("reason", "")).startswith("heartbeat"),
              rec)
        snap = await wait_state(
            page,
            lambda s: bool(s["recovery"]) and s["recovery"].get("state") in ("recovered", "failed"),
            30)
        check("心跳路径恢复成功", bool(snap) and (snap.get("recovery") or {}).get("state") == "recovered",
              snap and snap.get("recovery"))

        # ---------- 用例 D：3 次恢复全失败 → 明确降级 ----------
        await host_ctx.set_offline(True)
        await page.evaluate("() => window.__forcePcFail()")
        snap = await wait_state(
            page,
            lambda s: bool(s["recovery"]) and s["recovery"].get("state") == "failed",
            timeout)
        rec = (snap or {}).get("recovery") or {}
        print(f"DEGRADE {json.dumps(rec, ensure_ascii=False)}")
        check("3 次恢复失败后 __liveRecovery=failed", rec.get("state") == "failed", rec)
        check("降级后 publishState=failed", bool(snap) and snap["publishState"] == "failed",
              snap and snap["publishState"])
        check("降级后 badge 明确「推流已断开」",
              bool(snap) and "推流已断开" in snap["badge"], snap and snap["badge"])
        check("降级后 liveCamera 已释放（UI 不假装 LIVE）",
              bool(snap) and not snap["hasCamera"], snap and snap["hasCamera"])
        check("降级前用满 3 次尝试", int(rec.get("attempts") or 0) == 3, rec.get("attempts"))
        await host_ctx.set_offline(False)
        await page.screenshot(path=str(WORK / "degraded.png"), full_page=True)

        check("无 pageerror", not page_errors, f"{len(page_errors)}")
        for item in page_errors[:5]:
            print("  PAGEERROR", item)
        print(f"CONSOLE_ERRORS {len(console_errors)}")
        for item in console_errors[:6]:
            print("  CONSOLE", item)
        await host_ctx.close()
        await browser.close()


def main() -> int:
    parser = argparse.ArgumentParser(description="H42 推流断流检测与自动恢复验收")
    parser.add_argument("--timeout", type=float, default=45.0,
                        help="3 次恢复全失败的等待上限（秒）")
    args = parser.parse_args()

    server = None
    path = PATH_CANDIDATES[0]
    try:
        prepare()
        path = pick_path()
        print(f"STREAM_PATH {path}")
        server = subprocess.Popen(
            [str(BIN), "--serve", "--config", str(WORK / "config.ini")],
            cwd=str(MODULE), stdout=subprocess.DEVNULL,
            stderr=(WORK / "server.log").open("wb"), start_new_session=True,
        )
        if not wait_http(BASE + "/healthz"):
            raise RuntimeError("隔离 douyin 未在 25s 内就绪")
        print(f"SERVER ready {BASE}")
        host = api("/api/auth/login", method="POST",
                   body={"account": "user01", "password": PASSWORD})
        room = api("/api/live/rooms", token=host["token"], method="POST",
                   body={"title": "H42 断流恢复验收"})
        room_id = int(room["session"]["id"])
        print(f"LIVE_ROOM {room_id}")
        asyncio.run(run(room_id, host["token"], path, args.timeout))
        head = subprocess.run(["git", "-C", str(REPO), "log", "-1", "--oneline"],
                              capture_output=True, text=True).stdout.strip()
        print(f"HEAD {head}")
    except Exception as exc:  # noqa: BLE001
        failures.append(f"异常: {exc}")
        print(f"ERROR {type(exc).__name__}: {exc}")
        log = WORK / "server.log"
        if log.is_file():
            print("--- server.log tail ---")
            print("\n".join(log.read_text(encoding="utf-8", errors="replace").splitlines()[-15:]))
    finally:
        stop_proc(server, "douyin --serve")
        cleanup_path(path)
    print(f"checks={checks} failures={len(failures)}")
    if failures:
        print("FAILED:", "; ".join(failures))
    return 0 if not failures else 1


if __name__ == "__main__":
    raise SystemExit(main())
