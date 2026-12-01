# -*- coding: utf-8 -*-
"""L5 直播弹幕举报闭环验证（headless + HTTP 混合，自起隔离服务）。

覆盖：
  A. user01 开播 + 发一条弹幕（页面拿到弹幕 id）；
  B. 点该弹幕的举报按钮 → 弹窗出现（标题「举报直播弹幕」）→ 选原因 → 提交
     → toast 含「回执 R-」→ 弹窗关闭；
  C. HTTP POST /api/reports（target_type=live_message，target_id=该弹幕 id）
     → 201 且 report.target_type=live_message；
  D. HTTP POST 非法 target_type=foo → 400 error=invalid_target_type（回归）；
  E. 全程无页面 JS 异常（pageerror + 控制台 error，忽略 favicon/media）；
  F. 审核后台（DOUYIN_ADMIN_USERS=user01）举报列表显示「直播弹幕 #id」，
     且不直出英文枚举 live_message。

用法：python3 scripts/verify_live_report.py
前置：无。脚本自起隔离服务：端口 30089、DB 副本 /var/tmp/douyin-l5/douyin.db、
      二进制副本 /var/tmp/douyin-l5/douyin-l5（改名避免被并行的 `pkill -x douyin` 误杀；
      /tmp 会被并行 agent 清理，故放 /var/tmp）。不占用 30080，不碰仓库 data/douyin.db。
清理：只按本脚本 config.ini 路径 + 改名二进制校验后 kill，绝不 `pkill -x douyin`。
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
"""
import asyncio
import contextlib
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT
WORK = Path(os.environ.get("L5_WORK", "/var/tmp/douyin-l5"))
PORT = int(os.environ.get("L5_PORT", "30089"))
BASE = os.environ.get("L5_BASE", f"http://127.0.0.1:{PORT}").rstrip("/")
DB_SRC = APP / "data/douyin.db"
MEDIA_SRC = APP / "data/media"
STATIC_DIR = APP / "static"
SCHEMA = APP / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "L5_BIN", str(ROOT.parents[3] / ".build-p204/user/modules/app/douyin/douyin")))
CONFIG = WORK / "config.ini"
PASSWORD = "Passw0rd!"
MSG_TEXT = "L5 举报测试弹幕"

checks = []
page_errors = []
console_errors = []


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
    """只杀「改名二进制 + 本脚本 config 路径」同时匹配的进程，防误杀并行实例。"""
    pid_file = WORK / "server.pid"
    if not pid_file.exists():
        return
    try:
        pid = int(pid_file.read_text().strip())
    except ValueError:
        pid_file.unlink(missing_ok=True)
        return
    cmdline = Path(f"/proc/{pid}/cmdline")
    if cmdline.exists():
        raw = cmdline.read_bytes()
        if b"douyin-l5" in raw and str(CONFIG).encode() in raw:
            with contextlib.suppress(ProcessLookupError):
                os.kill(pid, signal.SIGTERM)
            for _ in range(30):
                if not cmdline.exists():
                    break
                time.sleep(0.1)
            if cmdline.exists():
                with contextlib.suppress(ProcessLookupError):
                    os.kill(pid, signal.SIGKILL)
    pid_file.unlink(missing_ok=True)


def prepare():
    if not BIN_SRC.exists():
        raise RuntimeError(f"找不到二进制 {BIN_SRC}（可用 L5_BIN 覆盖）")
    WORK.mkdir(parents=True, exist_ok=True)
    # DB 副本：连 WAL/SHM 一起复制，保证副本是仓库库的一致快照。
    for suffix in ("", "-wal", "-shm"):
        src = Path(str(DB_SRC) + suffix)
        dst = WORK / ("douyin.db" + suffix)
        if src.exists():
            shutil.copy2(src, dst)
        elif dst.exists():
            dst.unlink()
    media = WORK / "media"
    if media.is_symlink() or media.is_file():
        media.unlink()
    elif media.exists():
        shutil.rmtree(media)
    media.symlink_to(MEDIA_SRC)
    CONFIG.write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {SCHEMA}\n"
        f"static_dir = {STATIC_DIR}\n"
        "workers = 8\n",
        encoding="utf-8",
    )
    binary = WORK / "douyin-l5"
    shutil.copy2(BIN_SRC, binary)
    binary.chmod(0o755)
    return binary


def start_service():
    binary = prepare()
    log = (WORK / "server.log").open("wb")
    # user01 设为管理员，供 F 段验证审核后台能展示 live_message 举报。
    env = dict(os.environ, DOUYIN_ADMIN_USERS="user01")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(CONFIG)],
        cwd=str(APP), env=env, stdout=log, stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(80):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-l5 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-l5 15s 内未就绪，见 {WORK / 'server.log'}")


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


def http_json(method, path, token=None, payload=None):
    data = json.dumps(payload).encode("utf-8") if payload is not None else None
    request = urllib.request.Request(BASE + path, data=data, method=method)
    request.add_header("Content-Type", "application/json")
    if token:
        request.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(request, timeout=8) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as err:
        body = err.read().decode("utf-8", errors="replace")
        try:
            return err.code, json.loads(body)
        except json.JSONDecodeError:
            return err.code, {"raw": body}


def http_login(account):
    status, body = http_json(
        "POST", "/api/auth/login",
        payload={"account": account, "password": PASSWORD})
    if status != 200 or not body.get("token"):
        raise RuntimeError(f"{account} HTTP 登录失败：status={status} body={body}")
    return body["token"]


def track_page(page, label):
    page.on("pageerror", lambda exc, label=label: page_errors.append(f"{label}: {exc}"))
    page.on(
        "console",
        lambda msg, label=label: console_errors.append(f"{label}: {msg.text}")
        if msg.type == "error"
        and "favicon" not in msg.text
        and "/media/" not in msg.text
        else None,
    )


async def login(page, account):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=20000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function(
        "() => location.hash.indexOf('/feed') >= 0", timeout=20000)
    await page.wait_for_timeout(300)


async def run_checks(pw):
    browser = await pw.chromium.launch(headless=True, args=["--no-sandbox"])
    context = await browser.new_context(viewport={"width": 1280, "height": 860})
    page = await context.new_page()
    track_page(page, "user01")
    await login(page, "user01")

    # ---------- A 开播 + 发弹幕 ----------
    title = f"L5 举报验证 {str(int(time.time()))[-6:]}"
    await page.goto(BASE + "/#/live", wait_until="domcontentloaded")
    await page.wait_for_selector("#liveTitle", timeout=20000)
    await page.fill("#liveTitle", title)
    await page.click("[data-action=live-start]")
    await page.wait_for_function(
        "() => /^#\\/live\\/\\d+$/.test(location.hash)", timeout=15000)
    hash_value = await page.evaluate("() => location.hash")
    matched = re.search(r"/live/(\d+)", hash_value)
    session_id = int(matched.group(1)) if matched else 0
    check("A1 开播并进入房间页", session_id > 0, f"hash={hash_value}")

    await page.wait_for_selector("#liveInput", timeout=20000)
    await page.fill("#liveInput", MSG_TEXT)
    await page.click("[data-action=live-send]")
    try:
        await page.wait_for_function(
            """(text) => {
              const chat = document.querySelector('#liveChat');
              return !!chat && chat.textContent.includes(text);
            }""",
            arg=MSG_TEXT, timeout=10000)
        message_visible = True
    except Exception:
        message_visible = False
    check("A2 发送后本地出现弹幕", message_visible)

    msg_id = 0
    msg_btn = 0
    if message_visible:
        counts = await page.evaluate(
            """(text) => {
              const rows = [...document.querySelectorAll('#liveChat .live-msg')];
              const row = rows.find((item) => item.textContent.includes(text));
              if (!row) return [0, 0];
              const buttons = row.querySelectorAll('[data-action="report"]');
              const btn = buttons.length ? buttons[0] : null;
              return [btn ? Number(btn.dataset.id) || 0 : 0, buttons.length];
            }""",
            MSG_TEXT)
        msg_id = counts[0]
        msg_btn = counts[1]
    check("A3 弹幕行有举报按钮", msg_btn == 1, f"buttons={msg_btn} msg_id={msg_id}")

    # ---------- B 点击举报 → 弹窗 → 选原因 → 提交 ----------
    if msg_btn == 1:
        await page.click(
            f'#liveChat [data-action="report"][data-type="live_message"]'
            f'[data-id="{msg_id}"]')
        try:
            await page.wait_for_selector("#reportModal", state="visible", timeout=6000)
            modal_visible = True
        except Exception:
            modal_visible = False
        check("B1 举报弹窗出现", modal_visible)

        modal_text = ""
        if modal_visible:
            modal_text = await page.locator("#reportModal").inner_text()
            check("B2 文案为「举报直播弹幕」", "举报直播弹幕" in modal_text,
                  f"text={modal_text.splitlines()[0] if modal_text else ''!r}")
            await page.check('#reportModal input[name="reason"][value="spam"]')
            await page.click('#reportForm button[type="submit"]')
            try:
                await page.wait_for_function(
                    """() => {
                      const el = document.querySelector('#toast');
                      return !!el && /回执\\s*R-\\d+/.test(el.textContent || '');
                    }""",
                    timeout=8000)
                toast_ok = True
            except Exception:
                toast_ok = False
            toast_text = await page.evaluate(
                "() => (document.querySelector('#toast') || {}).textContent || ''")
            check("B3 提交后 toast 含「回执 R-」", toast_ok, f"toast={toast_text!r}")
            try:
                await page.wait_for_function(
                    "() => !document.querySelector('#reportModal')", timeout=5000)
                closed = True
            except Exception:
                closed = False
            check("B4 提交后弹窗关闭", closed)

    # ---------- C HTTP 举报 live_message → 201 ----------
    token = http_login("user02")
    status, body = http_json(
        "POST", "/api/reports", token,
        {"target_type": "live_message", "target_id": msg_id,
         "reason": "spam", "detail": "L5 HTTP 闭环验证"})
    check("C1 HTTP 举报 live_message 返回 201", status == 201, f"status={status}")
    report = body.get("report") or {}
    check("C2 report.target_type=live_message",
          report.get("target_type") == "live_message", f"type={report.get('target_type')}")
    check("C3 返回回执 R-", str(body.get("receipt", "")).startswith("R-"),
          f"receipt={body.get('receipt')!r}")
    check("C4 回执与 report.id 一致",
          str(body.get("receipt")) == f"R-{report.get('id')}",
          f"receipt={body.get('receipt')!r} id={report.get('id')}")

    # ---------- D 非法 target_type → 400 ----------
    status, body = http_json(
        "POST", "/api/reports", token,
        {"target_type": "foo", "target_id": msg_id, "reason": "spam"})
    check("D1 非法 target_type 返回 400", status == 400, f"status={status}")
    check("D2 error=invalid_target_type", body.get("error") == "invalid_target_type",
          f"error={body.get('error')!r}")

    # ---------- F 审核后台展示 live_message 举报 ----------
    await page.goto(BASE + "/#/admin/review", wait_until="domcontentloaded")
    try:
        await page.wait_for_selector(
            '[data-action="admin-tab"][data-tab="reports"]', timeout=15000)
        await page.click('[data-action="admin-tab"][data-tab="reports"]')
        await page.wait_for_function(
            """(id) => {
              const body = document.querySelector('#adminBody');
              return !!body && body.textContent.includes('直播弹幕 #' + id);
            }""",
            arg=msg_id, timeout=10000)
        admin_ok = True
    except Exception:
        admin_ok = False
    check("F1 审核后台举报列表显示「直播弹幕 #id」", admin_ok)
    admin_text = ""
    if admin_ok:
        admin_text = await page.locator("#adminBody").inner_text()
    check("F2 后台不直出英文枚举 live_message", "live_message" not in admin_text,
          f"contains_live_message={'live_message' in admin_text}")

    # ---------- E 页面 JS 异常 ----------
    await page.wait_for_timeout(500)
    check("E1 无 pageerror", len(page_errors) == 0, f"errors={page_errors[:2]}")
    check("E2 无控制台 JS 错误", len(console_errors) == 0,
          f"errors={console_errors[:2]}")

    await browser.close()
    print(f"INFO session={session_id} msg_id={msg_id} title={title!r}")


async def main():
    proc = None
    try:
        stop_previous()
        if not port_free():
            print(f"FAIL 端口 {PORT} 被占用且不是本脚本的 douyin-l5，请先释放端口")
            return 1
        proc = start_service()
        print(f"INFO 测试服务 {BASE}（DB 副本 {WORK / 'douyin.db'}）")
        async with async_playwright() as pw:
            await run_checks(pw)
    except Exception as exc:  # 环境/启动失败也算失败，不能静默退出 0
        print(f"FAIL 运行异常：{exc}")
        checks.append(("F 运行异常", False, str(exc)))
    finally:
        stop_service(proc)

    failed = [name for name, ok, _ in checks if not ok]
    print(f"checks={len(checks)} failures={len(failed)}")
    if failed:
        print("FAILED: " + ", ".join(failed))
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
