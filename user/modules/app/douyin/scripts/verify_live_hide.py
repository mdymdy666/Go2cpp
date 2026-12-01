# -*- coding: utf-8 -*-
"""L6 直播弹幕「下架即隐藏」闭环验证（headless + HTTP 混合，自起隔离服务）。

覆盖：
  A. user01 开播 + 连发两条弹幕 m1/m2（页面拿到 id，HTTP 列表含两条）；
  B. user02 HTTP 举报 m1（target_type=live_message）→ 201 + 回执 R-；
  C. user01（DOUYIN_ADMIN_USERS 白名单为管理员）在审核后台点「下架内容」
     → toast「直播弹幕已隐藏」→ 待处理列表该回执消失；
     再次 HTTP handle 同一举报 → 409 already_handled（幂等）；
     DB hidden_live_messages 中 m1 恰好 1 行（UNIQUE + INSERT OR IGNORE）；
  D. GET /api/live/:id/messages 不再返回 m1、仍返回 m2；
     刷新房间页后 DOM 无 m1、有 m2，可见弹幕数=1；
  E. 全程无 pageerror / 控制台 JS 错误；
  F. 隐藏后仍可 POST 新弹幕（下架只影响展示，不影响发送）。

用法：python3 scripts/verify_live_hide.py
前置：无。脚本自起隔离服务：端口 30090、DB 副本 /var/tmp/douyin-l6/douyin.db、
      二进制副本 /var/tmp/douyin-l6/douyin-l6（改名避免被并行的 `pkill -x douyin` 误杀；
      /tmp 会被并行 agent 清理，故放 /var/tmp）。不占用 30080/30089。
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
import sqlite3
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
WORK = Path(os.environ.get("L6_WORK", "/var/tmp/douyin-l6"))
PORT = int(os.environ.get("L6_PORT", "30090"))
BASE = os.environ.get("L6_BASE", f"http://127.0.0.1:{PORT}").rstrip("/")
DB_SRC = APP / "data/douyin.db"
MEDIA_SRC = APP / "data/media"
STATIC_DIR = APP / "static"
SCHEMA = APP / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "L6_BIN", str(ROOT.parents[3] / ".build-p204/user/modules/app/douyin/douyin")))
CONFIG = WORK / "config.ini"
PASSWORD = "Passw0rd!"
SUFFIX = str(int(time.time()))[-6:]
MSG1 = f"L6 待隐藏弹幕 {SUFFIX}"
MSG2 = f"L6 保留弹幕 {SUFFIX}"
MSG3 = f"L6 隐藏后新弹幕 {SUFFIX}"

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
        if b"douyin-l6" in raw and str(CONFIG).encode() in raw:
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
        raise RuntimeError(f"找不到二进制 {BIN_SRC}（可用 L6_BIN 覆盖）")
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
    binary = WORK / "douyin-l6"
    shutil.copy2(BIN_SRC, binary)
    binary.chmod(0o755)
    return binary


def start_service():
    binary = prepare()
    log = (WORK / "server.log").open("wb")
    # user01 设为管理员，供 C 段在审核后台下架直播弹幕。
    env = dict(os.environ, DOUYIN_ADMIN_USERS="user01")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(CONFIG)],
        cwd=str(APP), env=env, stdout=log, stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(80):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-l6 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-l6 15s 内未就绪，见 {WORK / 'server.log'}")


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


def fetch_messages(session_id):
    status, body = http_json("GET", f"/api/live/{session_id}/messages?after_id=0&limit=50")
    return status, body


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
    # 后台「下架内容」会弹 window.confirm；验证脚本自动确认。
    page.on("dialog", lambda dialog: asyncio.ensure_future(dialog.accept()))


async def login(page, account):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=20000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function(
        "() => location.hash.indexOf('/feed') >= 0", timeout=20000)
    await page.wait_for_timeout(300)


async def send_live_message(page, text):
    await page.fill("#liveInput", text)
    await page.click("[data-action=live-send]")
    await page.wait_for_function(
        """(text) => {
          const chat = document.querySelector('#liveChat');
          return !!chat && chat.textContent.includes(text);
        }""",
        arg=text, timeout=10000)


async def live_message_id(page, text):
    return await page.evaluate(
        """(text) => {
          const rows = [...document.querySelectorAll('#liveChat .live-msg')];
          const row = rows.find((item) => item.textContent.includes(text));
          if (!row) return 0;
          const btn = row.querySelector('[data-action="report"][data-type="live_message"]');
          return btn ? Number(btn.dataset.id) || 0 : 0;
        }""",
        text)


def db_hidden_rows(message_id):
    db = WORK / "douyin.db"
    connection = sqlite3.connect(str(db))
    try:
        connection.execute("PRAGMA busy_timeout=3000")
        hidden = connection.execute(
            "SELECT hidden_by, session_id FROM hidden_live_messages WHERE message_id = ?",
            (message_id,)).fetchall()
        return hidden
    finally:
        connection.close()


async def run_checks(pw):
    browser = await pw.chromium.launch(headless=True, args=["--no-sandbox"])
    context = await browser.new_context(viewport={"width": 1280, "height": 860})
    page = await context.new_page()
    track_page(page, "user01")
    await login(page, "user01")

    # ---------- A 开播 + 发两条弹幕 ----------
    title = f"L6 隐藏验证 {SUFFIX}"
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
    if session_id <= 0:
        await browser.close()
        return

    await page.wait_for_selector("#liveInput", timeout=20000)
    await send_live_message(page, MSG1)
    await send_live_message(page, MSG2)
    await page.wait_for_timeout(300)
    m1 = await live_message_id(page, MSG1)
    m2 = await live_message_id(page, MSG2)
    check("A2 两条弹幕均出现在房间页", m1 > 0 and m2 > 0, f"m1={m1} m2={m2}")
    check("A3 两条弹幕 id 不同", m1 > 0 and m2 > 0 and m1 != m2)

    status, body = fetch_messages(session_id)
    ids = [item.get("id") for item in (body.get("items") or [])]
    check("A4 HTTP 列表含 m1/m2", status == 200 and m1 in ids and m2 in ids,
          f"status={status} ids={ids[-4:]}")

    # ---------- B user02 HTTP 举报 m1 ----------
    token_u02 = http_login("user02")
    status, body = http_json(
        "POST", "/api/reports", token_u02,
        {"target_type": "live_message", "target_id": m1,
         "reason": "spam", "detail": "L6 下架隐藏闭环验证"})
    report = body.get("report") or {}
    report_id = int(report.get("id") or 0)
    check("B1 HTTP 举报 m1 返回 201", status == 201, f"status={status}")
    check("B2 target_type=live_message 且有回执",
          report.get("target_type") == "live_message"
          and str(body.get("receipt")) == f"R-{report_id}" and report_id > 0,
          f"type={report.get('target_type')} receipt={body.get('receipt')!r}")

    # ---------- C 管理员在审核后台下架 ----------
    await page.goto(BASE + "/#/admin/review", wait_until="domcontentloaded")
    await page.wait_for_selector(
        '[data-action="admin-tab"][data-tab="reports"]', timeout=15000)
    await page.click('[data-action="admin-tab"][data-tab="reports"]')
    row_selector = f'article[data-report-id="{report_id}"]'
    try:
        await page.wait_for_selector(row_selector, timeout=10000)
        row_visible = True
    except Exception:
        row_visible = False
    check("C1 后台待处理列表出现该举报", row_visible, f"report_id={report_id}")

    toast_ok = False
    row_gone = False
    if row_visible:
        await page.click(row_selector + ' [data-action="handle-report"][data-handle="remove"]')
        try:
            await page.wait_for_function(
                """() => {
                  const el = document.querySelector('#toast');
                  return !!el && (el.textContent || '').includes('直播弹幕已隐藏');
                }""",
                timeout=8000)
            toast_ok = True
        except Exception:
            toast_ok = False
        toast_text = await page.evaluate(
            "() => (document.querySelector('#toast') || {}).textContent || ''")
        check("C2 下架成功文案为「直播弹幕已隐藏」", toast_ok, f"toast={toast_text!r}")
        try:
            await page.wait_for_function(
                """(id) => !document.querySelector('article[data-report-id="' + id + '"]')""",
                arg=report_id, timeout=8000)
            row_gone = True
        except Exception:
            row_gone = False
        check("C3 处置后该举报从待处理列表消失", row_gone)

    token_u01 = http_login("user01")
    status, body = http_json(
        "POST", f"/api/admin/reports/{report_id}/handle", token_u01,
        {"action": "remove"})
    check("C4 重复处置返回 409 already_handled",
          status == 409 and body.get("error") == "already_handled",
          f"status={status} error={body.get('error')!r}")

    hidden_rows = db_hidden_rows(m1)
    check("C5 hidden_live_messages 中 m1 恰好 1 行",
          len(hidden_rows) == 1, f"rows={hidden_rows}")
    if hidden_rows:
        hidden_by, hidden_session = hidden_rows[0]
        check("C6 隐藏记录归属正确（admin + session）",
              int(hidden_by) > 0 and int(hidden_session) == session_id,
              f"hidden_by={hidden_by} session={hidden_session}")

    # ---------- D 列表过滤 + 刷新后消失 ----------
    status, body = fetch_messages(session_id)
    ids = [item.get("id") for item in (body.get("items") or [])]
    check("D1 GET messages 不再返回 m1", status == 200 and m1 not in ids,
          f"contains_m1={m1 in ids} ids={ids[-4:]}")
    check("D2 GET messages 仍返回 m2（只隐藏目标）", m2 in ids, f"contains_m2={m2 in ids}")

    await page.goto(BASE + f"/#/live/{session_id}", wait_until="domcontentloaded")
    await page.wait_for_selector("#liveChat", timeout=20000)
    await page.wait_for_timeout(800)
    chat_text = await page.locator("#liveChat").inner_text()
    visible = await page.evaluate(
        "() => document.querySelectorAll('#liveChat .live-msg:not(.live-sys)').length")
    check("D3 刷新房间页后 m1 不再展示", MSG1 not in chat_text,
          f"chat={chat_text[-80:]!r}")
    check("D4 刷新后 m2 仍展示", MSG2 in chat_text)
    check("D5 刷新后可见弹幕数=1", visible == 1, f"visible={visible}")

    # ---------- F 隐藏后发送不受影响 ----------
    status, body = http_json(
        "POST", f"/api/live/{session_id}/messages", token_u02,
        {"content": MSG3})
    check("F1 隐藏后仍可发送新弹幕（201）", status == 201, f"status={status}")
    status, body = fetch_messages(session_id)
    ids = [item.get("id") for item in (body.get("items") or [])]
    contents = [item.get("content") for item in (body.get("items") or [])]
    check("F2 新弹幕出现在列表且 m1 仍隐藏",
          MSG3 in contents and m1 not in ids, f"contains_m3={MSG3 in contents}")

    # ---------- E 页面 JS 异常 ----------
    await page.wait_for_timeout(500)
    check("E1 无 pageerror", len(page_errors) == 0, f"errors={page_errors[:2]}")
    check("E2 无控制台 JS 错误", len(console_errors) == 0,
          f"errors={console_errors[:2]}")

    await browser.close()
    print(f"INFO session={session_id} m1={m1} m2={m2} report={report_id}")


async def main():
    proc = None
    try:
        stop_previous()
        if not port_free():
            print(f"FAIL 端口 {PORT} 被占用且不是本脚本的 douyin-l6，请先释放端口")
            return 1
        proc = start_service()
        print(f"INFO 测试服务 {BASE}（DB 副本 {WORK / 'douyin.db'}）")
        async with async_playwright() as pw:
            await run_checks(pw)
    except Exception as exc:  # 环境/启动失败也算失败，不能静默退出 0
        print(f"FAIL 运行异常：{exc}")
        checks.append(("Z 运行异常", False, str(exc)))
    finally:
        stop_service(proc)

    failed = [name for name, ok, _ in checks if not ok]
    print(f"checks={len(checks)} failures={len(failed)}")
    if failed:
        print("FAILED: " + ", ".join(failed))
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
