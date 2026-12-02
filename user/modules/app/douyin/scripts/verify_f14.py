# -*- coding: utf-8 -*-
"""F14（真实用户 B 测试 P2/P3）headless Playwright 验收。

覆盖：
  A. 发布新视频 → 消息页首条审核通知带新作品 id（data-video-id/「作品 #N」）→
     点击跳 #/video/<新 id>（不是历史 #87），并直接校验通知 API 的 video_id。
  B. 未存草稿时「发布到 Feed」按钮旁有常驻可见提示（非 title），文案含两步操作。
  C. 直播结束后 #/live/<id> 不再出现「举报直播」按钮（直播中仍存在）。
  D. 视频页显示转码状态文案（后端 transcode_status；旧接口按 published 兜底）。
  E. 游客进直播间：弹幕输入框前置 disabled + placeholder 含「登录」+「去登录」，
     无发送按钮，点击不会出现「请先登录」toast（390×844 视口）。
  F. 非安全上下文（HTTP 公网）点「摄像头开播」：提示 HTTPS 或 127.0.0.1，
     不说「未检测到摄像头或权限被拒」。

用法：python3 scripts/verify_f14.py
前置：无。脚本自起隔离服务：端口 30098、DB 副本 /var/tmp/douyin-f14/douyin.db、
      二进制副本 /var/tmp/douyin-f14/douyin-f14（改名避免被并行的 douyin 误杀；
      /tmp 会被并行 agent 清理，故放 /var/tmp）。
      停止时只认 pid 文件 + /proc/<pid>/cmdline 里的 douyin-f14 与 config.ini 路径，
      禁止 pkill。可用 F14_PORT / F14_BASE 覆盖。
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
"""
import asyncio
import contextlib
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
WORK = Path(os.environ.get("F14_WORK", "/var/tmp/douyin-f14"))
PORT = int(os.environ.get("F14_PORT", "30098"))
EXTERNAL_BASE = os.environ.get("F14_BASE", "").rstrip("/")
BASE = EXTERNAL_BASE or f"http://127.0.0.1:{PORT}"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_DIR = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = ROOT.parents[3] / ".build-f14-douyin/user/modules/app/douyin/douyin"
VIDEO = ROOT / "data/media/videos/v001.mp4"
PASSWORD = "Passw0rd!"
OLD_VIDEO_ID = 87  # 用户报告里被错跳到的历史 R3 UI 闭环视频

checks = []
js_errors = []


def check(name, ok, detail=""):
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))


def health():
    try:
        with urllib.request.urlopen(BASE + "/healthz", timeout=2) as resp:
            return resp.status == 200
    except Exception:
        return False


def port_free():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.settimeout(0.5)
        return sock.connect_ex(("127.0.0.1", PORT)) != 0


def stop_previous():
    """只停本脚本上一次留下的 douyin-f14（cmdline + config 路径双重校验）。"""
    pid_file = WORK / "server.pid"
    if not pid_file.exists():
        return
    try:
        pid = int(pid_file.read_text().strip())
    except ValueError:
        pid_file.unlink(missing_ok=True)
        return
    cmdline = Path(f"/proc/{pid}/cmdline")
    if not cmdline.exists():
        pid_file.unlink(missing_ok=True)
        return
    raw = cmdline.read_bytes()
    expected_config = str(WORK / "config.ini").encode()
    if b"douyin-f14" in raw and expected_config in raw:
        with contextlib.suppress(ProcessLookupError):
            os.kill(pid, signal.SIGTERM)
        for _ in range(30):
            if not cmdline.exists():
                break
            time.sleep(0.1)
        if cmdline.exists():
            with contextlib.suppress(ProcessLookupError):
                os.kill(pid, signal.SIGKILL)
    else:
        print(f"WARN pid {pid} 的 cmdline 不是 douyin-f14 + {WORK / 'config.ini'}，跳过不杀")
    pid_file.unlink(missing_ok=True)


def prepare():
    WORK.mkdir(parents=True, exist_ok=True)
    shutil.copy2(DB_SRC, WORK / "douyin.db")
    media = WORK / "media"
    if media.is_symlink() or media.is_file():
        media.unlink()
    elif media.exists():
        shutil.rmtree(media)
    media.symlink_to(MEDIA_SRC)
    (WORK / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {SCHEMA}\n"
        f"static_dir = {STATIC_DIR}\n"
        "workers = 8\n",
        encoding="utf-8",
    )
    binary = WORK / "douyin-f14"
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
    for _ in range(80):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-f14 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-f14 15s 内未就绪，见 {WORK / 'server.log'}")


def stop_service(proc):
    if proc is None:
        return
    with contextlib.suppress(ProcessLookupError):
        os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
    try:
        proc.wait(timeout=6)
    except subprocess.TimeoutExpired:
        with contextlib.suppress(ProcessLookupError):
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
    (WORK / "server.pid").unlink(missing_ok=True)


async def login(page):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=20000)
    await page.fill("#authAccount", "user01")
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function("() => location.hash.indexOf('/feed') >= 0", timeout=20000)
    await page.wait_for_timeout(500)


def hash_id(hash_value, prefix="#/video/"):
    value = str(hash_value or "")
    if not value.startswith(prefix):
        return 0
    tail = value[len(prefix):].split("?")[0]
    try:
        return int(tail)
    except ValueError:
        return 0


async def publish_one(page):
    """A 前半：上传 → 存草稿 → 发布，返回新视频 id。"""
    title = "F14 审核通知验证 " + str(os.getpid())
    await page.goto(BASE + "/#/publish", wait_until="domcontentloaded")
    await page.wait_for_selector("#fileInput", state="attached", timeout=20000)
    await page.set_input_files("#fileInput", str(VIDEO))
    await page.fill("#titleInput", title)
    await page.locator("#tagPicker input[type=checkbox]").first.check()
    await page.wait_for_function(
        "() => { const b = document.querySelector('#publishSubmit'); return !!b && !b.disabled; }",
        timeout=20000,
    )
    await page.click("#publishSubmit")
    # 上传 + ffmpeg 转码/抽帧：给足 90s。
    await page.wait_for_function(
        "() => { const b = document.querySelector('#publishToFeed'); return !!b && !b.disabled; }",
        timeout=90000,
    )
    draft_id = int(await page.locator("#publishToFeed").get_attribute("data-id") or 0)
    hint = await page.locator("#publishFeedHint").inner_text() if await page.locator("#publishFeedHint").count() else ""
    await page.click("#publishToFeed")
    await page.wait_for_function(
        "() => location.hash.startsWith('#/video/')", timeout=30000
    )
    await page.wait_for_timeout(600)
    new_id = hash_id(await page.evaluate("location.hash"))
    return draft_id, new_id, hint


async def check_a(page, draft_id, new_id, hint_before_publish):
    check("A0 草稿 id 与发布后视频 id 一致", draft_id == new_id and new_id > 0,
          f"draft={draft_id} published={new_id}")
    check("A1 发布后跳转 #/video/<新 id>", new_id > 0 and new_id != OLD_VIDEO_ID,
          f"id={new_id}")
    check("A2 草稿就绪后可见提示变为「已就绪」", "就绪" in hint_before_publish,
          f"hint={hint_before_publish!r}")

    await page.goto(BASE + "/#/messages", wait_until="domcontentloaded")
    await page.wait_for_selector("[data-action=read-notification]", timeout=20000)
    await page.wait_for_timeout(600)
    first = page.locator("[data-action=read-notification]").first
    first_video = int(await first.get_attribute("data-video-id") or 0)
    first_text = (await first.inner_text()).replace("\n", " ")
    check("A3 首条审核通知 data-video-id 指向新作品", first_video == new_id,
          f"data-video-id={first_video} expected={new_id}")
    check("A4 通知条显示「作品 #新 id」（同类通知可区分）",
          f"作品 #{new_id}" in first_text, f"text={first_text[:80]!r}")

    # 通知 API 契约：video_id 必须是数字而非 null。
    api_video = await page.evaluate(
        """async () => {
            const token = localStorage.getItem('douyin_token') || '';
            const resp = await fetch('/api/notifications?limit=5', {
                headers: token ? { Authorization: 'Bearer ' + token } : {},
            });
            const data = await resp.json();
            const first = (data.items || [])[0] || {};
            return { video_id: first.video_id, content: first.content || '' };
        }"""
    )
    check("A5 通知 API 首条 video_id 为新作品",
          int(api_video.get("video_id") or 0) == new_id,
          json.dumps(api_video, ensure_ascii=False))

    await first.click()
    jumped = True
    try:
        await page.wait_for_function(
            "(expected) => location.hash === '#/video/' + expected", arg=new_id, timeout=8000
        )
    except Exception:
        jumped = False
    final_hash = await page.evaluate("location.hash")
    check("A6 点击通知跳到新作品而不是 #87",
          jumped and final_hash == f"#/video/{new_id}" and f"#/video/{OLD_VIDEO_ID}" != final_hash,
          final_hash)


async def check_b(page):
    # 同源 hash 变化不会重载文档，state 里的 publishVideoId 会残留；
    # reload 才是「用户刚打开发布页、还没存草稿」的真实首屏。
    await page.goto(BASE + "/#/publish", wait_until="domcontentloaded")
    await page.reload(wait_until="domcontentloaded")
    await page.wait_for_selector("#publishToFeed", state="attached", timeout=20000)
    hint = page.locator("#publishFeedHint")
    check("B1 未存草稿时发布按钮 disabled",
          await page.locator("#publishToFeed").is_disabled())
    visible = await hint.is_visible()
    text = (await hint.inner_text()) if visible else ""
    check("B2 按钮旁有可见提示（非 title）",
          visible and bool(text.strip()) and await hint.get_attribute("id") == "publishFeedHint",
          f"visible={visible} text={text!r}")
    check("B3 提示说明「先上传并保存草稿，再发布到 Feed」",
          "上传并保存草稿" in text and "发布到 Feed" in text, f"text={text!r}")


async def start_live(page):
    await page.goto(BASE + "/#/live", wait_until="domcontentloaded")
    await page.wait_for_selector("#liveTitle", timeout=20000)
    await page.fill("#liveTitle", "F14 结束举报验证 " + str(os.getpid()))
    await page.click("[data-action=live-start]")
    await page.wait_for_function(
        "() => location.hash.startsWith('#/live/')", timeout=20000
    )
    await page.wait_for_timeout(800)
    return hash_id(await page.evaluate("location.hash"), "#/live/")


async def check_e(browser, live_id):
    guest = await browser.new_context(viewport={"width": 390, "height": 844})
    page = await guest.new_page()
    try:
        await page.goto(BASE + f"/#/live/{live_id}", wait_until="domcontentloaded")
        await page.wait_for_selector("#liveInput", timeout=20000)
        await page.wait_for_timeout(500)
        disabled = await page.locator("#liveInput").is_disabled()
        placeholder = (await page.locator("#liveInput").get_attribute("placeholder")) or ""
        check("E1 游客弹幕输入框前置 disabled（390×844）", disabled, f"disabled={disabled}")
        check("E2 游客输入框 placeholder 含「登录」", "登录" in placeholder,
              f"placeholder={placeholder!r}")
        send_count = await page.locator("[data-action=live-send]").count()
        login_link = page.locator(".live-input-guest a[href='#/login']")
        check("E3 游客无发送按钮但有「去登录」入口",
              send_count == 0 and await login_link.count() == 1 and await login_link.is_visible(),
              f"send={send_count} login_link={await login_link.count()}")
        # 点击输入区域不应弹「请先登录」toast。
        await page.locator("#liveInput").click(force=True)
        await page.wait_for_timeout(400)
        toast_text = await page.locator("#toast").inner_text()
        check("E4 游客点击不会出现「请先登录」toast", "请先登录" not in toast_text,
              f"toast={toast_text!r}")
    finally:
        await guest.close()


async def check_f(page, live_id):
    """F：非安全上下文（HTTP 公网）点「摄像头开播」，提示必须指向 HTTPS/localhost。

    公网 HTTP 的真实状态是 `navigator.mediaDevices === undefined`（Secure Context 限制）；
    这里直接抹掉 mediaDevices，比覆盖只读的 isSecureContext 更贴近真实环境。
    """
    await page.add_init_script(
        "Object.defineProperty(navigator, 'mediaDevices',"
        " { value: undefined, configurable: true });"
        "Object.defineProperty(window, 'isSecureContext',"
        " { value: false, configurable: true });"
    )
    # add_init_script 只对后续新文档生效；同 hash 的 goto 不会重载，必须 reload。
    await page.goto(BASE + f"/#/live/{live_id}", wait_until="domcontentloaded")
    await page.reload(wait_until="domcontentloaded")
    await page.wait_for_selector("[data-action=live-camera]", timeout=20000)
    md_type = await page.evaluate("() => typeof navigator.mediaDevices")
    check("F0 已模拟非安全上下文（mediaDevices 缺失）", md_type == "undefined",
          f"typeof navigator.mediaDevices={md_type}")
    await page.click("[data-action=live-camera]")
    await page.wait_for_timeout(1000)
    toast_text = await page.locator("#toast").inner_text()
    check("F1 非安全上下文提示 HTTPS/127.0.0.1，而非「未检测到摄像头」",
          ("HTTPS" in toast_text or "127.0.0.1" in toast_text)
          and "未检测到摄像头" not in toast_text,
          f"toast={toast_text!r}")


async def check_c(page, live_id):
    check("C0 直播中仍显示「举报直播」",
          await page.locator("[data-action=report][data-type=live_session]").count() == 1,
          f"live_id={live_id}")
    await page.click("[data-action=live-end]")
    await page.wait_for_function(
        "() => document.body.innerText.includes('直播已结束')", timeout=15000
    )
    await page.reload(wait_until="domcontentloaded")
    await page.wait_for_function(
        "() => document.body.innerText.includes('直播已结束')", timeout=15000
    )
    await page.wait_for_timeout(500)
    count = await page.locator("[data-action=report][data-type=live_session]").count()
    check("C1 已结束直播页无「举报直播」按钮", count == 0, f"count={count}")


async def check_d(page, new_id):
    await page.goto(BASE + f"/#/video/{new_id}", wait_until="domcontentloaded")
    await page.wait_for_selector("[data-transcode-status]", timeout=20000)
    value = await page.locator("[data-transcode-status]").get_attribute("data-transcode-status")
    text = await page.locator("[data-transcode-status]").inner_text()
    check("D1 视频页显示转码状态文案", "转码" in text, f"text={text!r}")
    check("D2 转码状态取值合法（done/pending/failed）",
          value in {"done", "pending", "failed"}, f"value={value!r}")


async def main():
    proc = None
    try:
        if not EXTERNAL_BASE:
            stop_previous()
            if not port_free():
                print(f"FAIL 端口 {PORT} 被占用且不是本脚本的 douyin-f14；请设置 F14_PORT 或先释放端口")
                return 1
            if not BIN_SRC.exists():
                print(f"FAIL 未找到构建产物：{BIN_SRC}（先构建 douyin 到 .build-f14-douyin）")
                return 2
            proc = start_service()
            print(f"INFO 测试服务 {BASE}（DB 副本 {WORK / 'douyin.db'}）")
        elif not health():
            print(f"FAIL 外部服务 {BASE} 不健康，请检查 F14_BASE")
            return 1

        async with async_playwright() as pw:
            browser = await pw.chromium.launch(headless=True, args=["--no-sandbox"])
            ctx = await browser.new_context(viewport={"width": 1280, "height": 900})
            page = await ctx.new_page()

            def on_pageerror(error):
                js_errors.append("pageerror: " + str(error))
                print(f"JS-ERROR {error}")

            def on_console(message):
                text = message.text
                ignored = ("favicon", "/media/", "net::ERR_ABORTED", "Failed to load resource")
                if message.type == "error" and not any(part in text for part in ignored):
                    js_errors.append("console: " + text)

            page.on("pageerror", on_pageerror)
            page.on("console", on_console)

            await login(page)
            draft_id, new_id, hint_before_publish = await publish_one(page)
            await check_a(page, draft_id, new_id, hint_before_publish)
            await check_d(page, new_id)
            await check_b(page)
            live_id = await start_live(page)
            await check_e(browser, live_id)
            await check_f(page, live_id)
            await check_c(page, live_id)
            check("X1 无页面 JS 异常", not js_errors, "; ".join(js_errors[:3]))
            await browser.close()
    except Exception as error:
        check("X2 验收流程未抛异常", False, f"{type(error).__name__}: {error}")
        raise
    finally:
        if proc is not None:
            stop_service(proc)

    failed = [name for name, ok, _ in checks if not ok]
    print(f"checks={len(checks)} failures={len(failed)}")
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
