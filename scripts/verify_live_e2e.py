#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H7 端到端可见性验收：公网 HTTPS 页面 + Playwright headless 全流程。

流程：
  1. 主播 user01 登录 → 「直播」→ 填标题 → 「开始直播」（断言不触发 getUserMedia）
     → 进直播间 → 「摄像头开播」→ 等 12s；断言 __gumCalls 0→1、badge 变
     「LIVE · 摄像头推流中」、video.srcObject/videoWidth、pc.connectionState=connected；
  2. MediaMTX 证据：/tmp/mediamtx.log 新增 [WebRTC] 会话且 path='live/demo'；
     MediaMTX HLS master 200 且子 playlist 含 #EXTINF；公网 /hls 同源代理 200；
  3. 观众 ×3（独立 context、不登录）8s 内 currentTime>2、paused=false、
     readyState>=2、badge 含 LIVE，且无 pageerror；
  4. 规则：主播切首页再回直播间，推流仍在（无新会话、画面恢复）；点「结束直播」
     → 主播侧 ended，观众端 5s 内「直播已结束」。

隔离与环境：
  - 只读产品代码；不改 30080 常驻服务，不启停 MediaMTX；
  - 默认复用公网 https://8.148.80.173:30001（TLS 代理 → 30080/8888/8889）；
  - 可用 LIVE_E2E_PATH 等环境变量指定隔离 path 做冒烟（默认 live/demo）。

用法（仓库根目录）：
  python3 scripts/verify_live_e2e.py
输出：checks=N failures=0；退出码 0（全过）/ 1（有失败）。
"""

import asyncio
import json
import os
import re
import ssl
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

REPO = Path(__file__).resolve().parents[1]
BASE = os.environ.get("LIVE_E2E_BASE", "https://8.148.80.173:30001").rstrip("/")
PATH_NAME = os.environ.get("LIVE_E2E_PATH", "live/demo").strip("/")
WHIP_URL_OVERRIDE = os.environ.get("LIVE_E2E_WHIP_URL", "").strip()
VIEWER_HLS_OVERRIDE = os.environ.get("LIVE_E2E_VIEWER_HLS_URL", "").strip()
WAIT_FREE = float(os.environ.get("LIVE_E2E_WAIT_FREE", "0"))
PASSWORD = "Passw0rd!"
MTX_LOG = Path(os.environ.get("LIVE_E2E_MTX_LOG", "/tmp/mediamtx.log"))
MTX_HLS = os.environ.get("LIVE_E2E_MTX_HLS", "http://127.0.0.1:8888").rstrip("/")

checks = []
failures = []
evidence = {}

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
  const v = document.querySelector('#livePlayer');
  const b = document.querySelector('#liveState');
  const pc = window.__lastPc || null;
  return {
    gum: window.__gumCalls || 0,
    pcs: (window.__pcs || []).length,
    badge: b ? b.textContent : '',
    srcObject: !!(v && v.srcObject),
    videoWidth: v ? v.videoWidth : 0,
    videoHeight: v ? v.videoHeight : 0,
    readyState: v ? v.readyState : -1,
    paused: v ? v.paused : null,
    currentTime: v ? v.currentTime : -1,
    cameraActive: v ? v.dataset.cameraActive : null,
    pcState: pc ? pc.connectionState : null,
    pcIce: pc ? pc.iceConnectionState : null,
    senders: pc ? pc.getSenders().map((s) => (s.track ? s.track.kind + ':' + s.track.readyState : 'none')) : [],
    whipUrl: window.__whipUrl || '',
    cameraBtn: (document.querySelector('#liveCameraBtn') || {}).textContent || '',
    bodyEnded: document.body.innerText.indexOf('直播已结束') >= 0,
  };
}
"""

VIEWER_STATE_JS = r"""
() => {
  const v = document.querySelector('#livePlayer');
  const b = document.querySelector('#liveState');
  return {
    currentTime: v ? v.currentTime : -1,
    paused: v ? v.paused : null,
    readyState: v ? v.readyState : -1,
    videoWidth: v ? v.videoWidth : 0,
    badge: b ? b.textContent : '',
    hlsActive: v ? v.dataset.hlsActive : null,
    ended: document.body.innerText.indexOf('直播已结束') >= 0,
  };
}
"""

VIEWER_OK_JS = r"""
() => {
  const v = document.querySelector('#livePlayer');
  return !!(v && v.currentTime > 2 && v.paused === false && v.readyState >= 2);
}
"""


def check(name, ok, detail=""):
    checks.append(name)
    if ok:
        print(f"CHECK {name} PASS {detail}".rstrip())
    else:
        failures.append(name)
        print(f"CHECK {name} FAIL {detail}".rstrip())
    return ok


def http_get(url, timeout=10):
    ctx = ssl._create_unverified_context()
    try:
        with urllib.request.urlopen(url, timeout=timeout, context=ctx) as resp:
            return resp.status, resp.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read().decode("utf-8", "replace")
    except Exception as exc:  # noqa: BLE001
        return 0, str(exc)


def http_post(path, token=None, timeout=10):
    data = b"{}"
    req = urllib.request.Request(BASE + path, data=data, method="POST")
    req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("Authorization", "Bearer " + token)
    ctx = ssl._create_unverified_context()
    try:
        with urllib.request.urlopen(req, timeout=timeout, context=ctx) as resp:
            return resp.status, resp.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read().decode("utf-8", "replace")
    except Exception as exc:  # noqa: BLE001
        return 0, str(exc)


def log_lines():
    try:
        return MTX_LOG.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return []


def hls_variant(master):
    for line in master.splitlines():
        line = line.strip()
        if line and not line.startswith("#"):
            return line
    return ""


def live_hash(room_id, extra):
    value = f"#/live/{room_id}"
    if extra:
        value += "?" + extra
    return value


async def wait_path_free(seconds):
    if seconds <= 0:
        return False
    url = f"{MTX_HLS}/{PATH_NAME}/index.m3u8"
    started = time.monotonic()
    while time.monotonic() - started < seconds:
        status, _ = http_get(url)
        if status == 404:
            print(f"[path-free] {PATH_NAME} 空闲，用时 {time.monotonic() - started:.1f}s")
            return True
        print(f"[path-free] {PATH_NAME} 仍被占用（HLS {status}），等待 5s…")
        await asyncio.sleep(5)
    print(f"[path-free] 等待 {seconds:.0f}s 后仍被占用，继续执行（MediaMTX 会按 overridePublisher 接管）")
    return False


async def main() -> int:
    head = subprocess.run(
        ["git", "rev-parse", "--short", "HEAD"], cwd=str(REPO),
        capture_output=True, text=True, encoding="utf-8", errors="replace",
    ).stdout.strip()
    evidence["head"] = head
    evidence["base"] = BASE
    evidence["path"] = PATH_NAME
    evidence["title"] = "H7 端到端验收"

    master_url = f"{MTX_HLS}/{PATH_NAME}/index.m3u8"
    pre_status, pre_master = http_get(master_url)
    pre_res = re.search(r"RESOLUTION=(\d+x\d+)", pre_master)
    evidence["pre_hls"] = {"status": pre_status, "resolution": pre_res.group(1) if pre_res else ""}

    await wait_path_free(WAIT_FREE)

    host_token = ""
    room_id = 0
    ended = False
    host = None
    browser = None
    host_ctx = None
    viewer_ctxs = []
    viewer_pages = []
    viewer_errors = []
    host_errors = []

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
        host_ctx = await browser.new_context(ignore_https_errors=True)
        await host_ctx.add_init_script(script=INIT_JS)
        host = await host_ctx.new_page()
        host.on("pageerror", lambda exc: host_errors.append(str(exc)))

        try:
            # ---------- 1. 主播登录 + 开始直播（不触发摄像头） ----------
            await host.goto(BASE + "/#/login", wait_until="domcontentloaded", timeout=30000)
            await host.wait_for_selector("#authAccount", timeout=15000)
            await host.fill("#authAccount", "user01")
            await host.fill("#authPassword", PASSWORD)
            await host.click("#authSubmit")
            await host.wait_for_function(
                "() => !!localStorage.getItem('douyin_token') && !location.hash.includes('login')",
                timeout=20000,
            )
            host_token = await host.evaluate("localStorage.getItem('douyin_token')") or ""
            check("主播登录成功", bool(host_token), f"token_len={len(host_token)}")

            await host.evaluate("location.hash = '#/live'")
            await host.wait_for_selector("#liveTitle", timeout=15000)
            await host.fill("#liveTitle", evidence["title"])
            gum_before_start = await host.evaluate("window.__gumCalls")
            marker = len(log_lines())

            await host.click('[data-action="live-start"]')
            await host.wait_for_function(
                "() => /#\\/live\\/\\d+/.test(location.hash)", timeout=20000
            )
            room_id = int(await host.evaluate("Number((location.hash.match(/#\\/live\\/(\\d+)/) || [])[1])"))
            await host.wait_for_selector("#liveCameraBtn", state="visible", timeout=15000)
            await asyncio.sleep(1.0)

            host_extra = ""
            if WHIP_URL_OVERRIDE:
                host_extra = "whip_url=" + urllib.parse.quote(WHIP_URL_OVERRIDE, safe="")
                await host.evaluate(f"location.hash = {json.dumps(live_hash(room_id, host_extra))}")
                await host.wait_for_selector("#liveCameraBtn", state="visible", timeout=15000)

            gum_before_camera = await host.evaluate("window.__gumCalls")
            check(
                "开始直播不触发 getUserMedia",
                gum_before_start == 0 and gum_before_camera == 0,
                f"before_start={gum_before_start} before_camera={gum_before_camera}",
            )
            evidence["room_id"] = room_id

            # ---------- 2. 摄像头开播 + WHIP ----------
            await host.click("#liveCameraBtn")
            await host.wait_for_function("() => window.__gumCalls >= 1", timeout=12000)
            try:
                await host.wait_for_function(
                    "() => { const b = document.querySelector('#liveState');"
                    " return !!b && b.textContent.indexOf('LIVE · 摄像头推流中') >= 0; }",
                    timeout=15000,
                )
            except Exception:  # noqa: BLE001
                pass
            try:
                await host.wait_for_function(
                    "() => !!window.__lastPc && window.__lastPc.connectionState === 'connected'",
                    timeout=15000,
                )
            except Exception:  # noqa: BLE001
                pass
            await asyncio.sleep(12)

            host_state = await host.evaluate(HOST_STATE_JS)
            evidence["host"] = host_state
            check("getUserMedia 调用次数 0→1", host_state["gum"] == 1, f"gum={host_state['gum']}")
            check(
                "主播 badge = LIVE · 摄像头推流中",
                "LIVE · 摄像头推流中" in host_state["badge"],
                f"badge={host_state['badge']!r}",
            )
            check("主播 video.srcObject 存在", host_state["srcObject"], "")
            check("主播 videoWidth > 0", host_state["videoWidth"] > 0, f"{host_state['videoWidth']}x{host_state['videoHeight']}")
            check(
                "WHIP PeerConnection connected",
                host_state["pcState"] == "connected",
                f"pc={host_state['pcState']} ice={host_state['pcIce']} senders={host_state['senders']}",
            )
            check(
                "主播页 WHIP URL 正确",
                host_state["whipUrl"] == (WHIP_URL_OVERRIDE or f"{BASE}/whip/{PATH_NAME}/whip"),
                host_state["whipUrl"],
            )

            # ---------- 3. MediaMTX 服务端证据 ----------
            publish = None
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline and publish is None:
                for line in log_lines()[marker:]:
                    match = re.search(
                        r"\[session ([0-9a-f]+)\] is publishing to path '" + re.escape(PATH_NAME) + r"'(.*)",
                        line,
                    )
                    if match:
                        publish = (match.group(1), line)
                        break
                if publish is None:
                    await asyncio.sleep(0.5)
            check(
                "MediaMTX 新增 WebRTC 发布会话",
                publish is not None,
                publish[1] if publish else "10s 内无 is publishing 日志",
            )
            if publish:
                sid = publish[0]
                evidence["mtx_session"] = sid
                check("MediaMTX 会话路径 = " + PATH_NAME, True, f"session={sid}")
                check("MediaMTX 会话轨道含 H264", "H264" in publish[1], publish[1].split("]")[-1].strip())
                cand = ""
                for line in log_lines()[marker:]:
                    if f"[session {sid}]" in line and "peer connection established" in line:
                        cand = line
                        break
                evidence["mtx_candidate"] = cand
                check("MediaMTX 会话建立（ICE 候选）", bool(cand), cand.split("INF ")[-1].strip() if cand else "")

            hls_status, hls_master = 0, ""
            for _ in range(30):
                hls_status, hls_master = http_get(master_url)
                if hls_status == 200 and "#EXTM3U" in hls_master:
                    break
                await asyncio.sleep(0.5)
            check("MediaMTX HLS master 200", hls_status == 200, f"status={hls_status}")
            variant = hls_variant(hls_master) or "video1_stream.m3u8"
            child_status, child = http_get(urllib.parse.urljoin(master_url, variant))
            check(
                "HLS 子 playlist 含 #EXTINF",
                child_status == 200 and "#EXTINF" in child,
                f"variant={variant} status={child_status}",
            )
            pub_status, pub_master = http_get(f"{BASE}/hls/{PATH_NAME}/index.m3u8")
            check("公网 /hls 同源代理 200", pub_status == 200, f"status={pub_status}")
            post_res = re.search(r"RESOLUTION=(\d+x\d+)", hls_master)
            post_res_text = post_res.group(1) if post_res else ""
            evidence["hls"] = {
                "status": hls_status,
                "variant": variant,
                "child_status": child_status,
                "public_status": pub_status,
                "master_resolution": post_res_text,
            }
            changed = pre_res is None or not post_res_text or post_res_text != pre_res.group(1)
            check(
                "HLS 已切到本次推流",
                changed,
                f"pre={pre_res.group(1) if pre_res else '-'} post={post_res_text or '-'}",
            )

            # ---------- 4. 观众 ×3 ----------
            viewer_extra = ""
            if VIEWER_HLS_OVERRIDE:
                viewer_extra = "hls_url=" + urllib.parse.quote(VIEWER_HLS_OVERRIDE, safe="")
            for _ in range(3):
                ctx = await browser.new_context(ignore_https_errors=True)
                await ctx.add_init_script(script=INIT_JS)
                page = await ctx.new_page()
                errs = []
                page.on("pageerror", lambda exc, bucket=errs: bucket.append(str(exc)))
                viewer_ctxs.append(ctx)
                viewer_pages.append(page)
                viewer_errors.append(errs)
                await page.goto(
                    f"{BASE}/{live_hash(room_id, viewer_extra)}",
                    wait_until="domcontentloaded",
                    timeout=30000,
                )

            async def wait_viewer(page):
                started = time.monotonic()
                try:
                    await page.wait_for_function(VIEWER_OK_JS, timeout=8000, polling=100)
                    return True, time.monotonic() - started
                except Exception:  # noqa: BLE001
                    return False, time.monotonic() - started

            results = await asyncio.gather(*[wait_viewer(page) for page in viewer_pages])
            viewer_states = []
            for index, page in enumerate(viewer_pages):
                state = await page.evaluate(VIEWER_STATE_JS)
                viewer_states.append(state)
                ok, elapsed = results[index]
                check(
                    f"观众{index + 1} 8s 内起播",
                    ok and state["currentTime"] > 2 and state["paused"] is False and state["readyState"] >= 2,
                    f"currentTime={state['currentTime']:.2f} paused={state['paused']} "
                    f"readyState={state['readyState']} elapsed={elapsed:.2f}s",
                )
                check(f"观众{index + 1} badge 含 LIVE", "LIVE" in state["badge"], f"badge={state['badge']!r}")
                check(f"观众{index + 1} 无 pageerror", not viewer_errors[index], str(viewer_errors[index])[:200])
            evidence["viewers"] = [
                {"state": viewer_states[i], "elapsed": round(results[i][1], 2), "errors": viewer_errors[i]}
                for i in range(len(viewer_pages))
            ]

            # ---------- 5. 切首页再回直播间：推流仍在 ----------
            publish_count_before = sum(
                1 for line in log_lines()[marker:]
                if f"is publishing to path '{PATH_NAME}'" in line
            )
            await host.evaluate("location.hash = '#/feed'")
            await asyncio.sleep(1.2)
            feed_state = await host.evaluate(
                "() => ({ pc: window.__lastPc ? window.__lastPc.connectionState : null,"
                " gum: window.__gumCalls || 0 })"
            )
            check(
                "切首页后推流未断",
                feed_state["pc"] == "connected" and feed_state["gum"] == 1,
                f"pc={feed_state['pc']} gum={feed_state['gum']}",
            )

            await host.evaluate(f"location.hash = {json.dumps(live_hash(room_id, host_extra))}")
            await host.wait_for_selector("#liveCameraBtn", state="visible", timeout=15000)
            try:
                await host.wait_for_function(
                    "() => { const b = document.querySelector('#liveState');"
                    " return !!b && b.textContent.indexOf('LIVE · 摄像头推流中') >= 0; }",
                    timeout=8000,
                )
                await host.wait_for_function(
                    "() => { const v = document.querySelector('#livePlayer'); return !!v && v.videoWidth > 0; }",
                    timeout=8000,
                )
            except Exception:  # noqa: BLE001
                pass
            back_state = await host.evaluate(HOST_STATE_JS)
            evidence["host_back"] = back_state
            publish_count_after = sum(
                1 for line in log_lines()[marker:]
                if f"is publishing to path '{PATH_NAME}'" in line
            )
            check(
                "返回直播间画面恢复",
                back_state["srcObject"] and back_state["videoWidth"] > 0 and "LIVE · 摄像头推流中" in back_state["badge"],
                f"badge={back_state['badge']!r} width={back_state['videoWidth']} btn={back_state['cameraBtn']!r}",
            )
            check(
                "切页无新建 MediaMTX 会话",
                publish_count_after == publish_count_before,
                f"publish_lines={publish_count_before}->{publish_count_after}",
            )
            check(
                "切页无新建 PeerConnection",
                back_state["pcs"] == 1 and back_state["pcState"] == "connected",
                f"pcs={back_state['pcs']} pc={back_state['pcState']}",
            )

            # ---------- 6. 结束直播 + 观众端收口 ----------
            end_click = time.monotonic()
            await host.click('[data-action="live-end"]')
            host_ended = False
            try:
                await host.wait_for_function(
                    "() => document.body.innerText.indexOf('直播已结束') >= 0", timeout=5000
                )
                host_ended = True
            except Exception:  # noqa: BLE001
                pass
            host_elapsed = time.monotonic() - end_click
            room_status = ""
            try:
                room = await host.evaluate(
                    "async (id) => (await fetch('/api/live/' + id)).json()", room_id
                )
                room_status = room.get("status", "")
            except Exception:  # noqa: BLE001
                pass
            check("主播点结束直播后立即 ended", host_ended and room_status == "ended",
                  f"elapsed={host_elapsed:.2f}s api_status={room_status}")

            async def wait_viewer_ended(page):
                try:
                    await page.wait_for_function(
                        "() => document.body.innerText.indexOf('直播已结束') >= 0",
                        timeout=5000, polling=100,
                    )
                    return True
                except Exception:  # noqa: BLE001
                    return False

            ended_results = await asyncio.gather(*[wait_viewer_ended(page) for page in viewer_pages])
            viewer_end_elapsed = time.monotonic() - end_click
            evidence["end"] = {
                "host_elapsed": round(host_elapsed, 2),
                "api_status": room_status,
                "viewer_ended": ended_results,
                "viewer_elapsed_total": round(viewer_end_elapsed, 2),
            }
            for index, ok in enumerate(ended_results):
                check(f"观众{index + 1} 5s 内显示直播已结束", ok,
                      f"elapsed_total={viewer_end_elapsed:.2f}s")
            ended = room_status == "ended"

            close_seen = False
            for _ in range(10):
                if evidence.get("mtx_session") and any(
                    f"[session {evidence['mtx_session']}] closed" in line for line in log_lines()
                ):
                    close_seen = True
                    break
                await asyncio.sleep(0.5)
            check("结束直播后 MediaMTX 会话关闭", close_seen, f"session={evidence.get('mtx_session')}")

            check("主播页无 pageerror", not host_errors, str(host_errors)[:200])
        finally:
            if room_id and not ended:
                status, body = http_post(f"/api/live/{room_id}/end", host_token)
                print(f"[cleanup] 兜底结束直播 room={room_id} status={status} body={body[:120]}")
            for ctx in viewer_ctxs:
                try:
                    await ctx.close()
                except Exception:  # noqa: BLE001
                    pass
            if host_ctx:
                try:
                    await host_ctx.close()
                except Exception:  # noqa: BLE001
                    pass

    evidence["checks"] = len(checks)
    evidence["failures"] = failures
    print("EVIDENCE " + json.dumps(evidence, ensure_ascii=False))
    print(f"RESULT checks={len(checks)} failures={len(failures)}")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
