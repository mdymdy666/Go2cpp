#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""U26 抖音直播间多用户并发真实场景验收（headless Playwright，多 context 并发）。

场景（三个 context 同时启动、真实并行，不是串行）：
  - 主播 user01：登录 → 开播（填标题）→ 进入 #/live/<id>；
  - 观众 A user02：登录 → 同一房间 URL → 用 Enter 连发 5 条弹幕；
  - 游客（未登录）：同一房间 URL → 只观看，不发弹幕。

断言（全部真跑）：
  1. 三个 flow 并发启动（起始时间差 <1s），且时间线重叠：主播就绪 < 游客进入 < 观众发首条；
  2. 三端「在线 N 人」最终一致且 >=2（主播 + 观众 A；游客未登录不计入、也不发 join）；
  3. 主播端 5s 内看到观众 A 的 5 条弹幕，且按发送顺序；
  4. 观众 A 端看到自己的 5 条，并看到主播端后续 1 条（双向）；
  5. 游客端看到双方弹幕（证明只观看路径真实可用）；
  6. 并发期间三端无 pageerror / console error；
  7. 主播结束直播 → 5s 内三端都显示「直播已结束」；
  8. 结束后三端刷新重进 → 仍显示已结束，且无在线数/无弹幕输入框；
  9. 截图 3 张（主播/观众/游客，结束态）。

隔离：
  - 端口 30097；DB 副本 /var/tmp/douyin-u26/douyin.db（sqlite backup，含 WAL 一致快照）；
  - media 软链到仓库 data/media；二进制改名 douyin-u26，按 config 路径 kill（禁用 pkill -x douyin）；
  - 不占用 30080，不碰仓库 data/douyin.db；测后删除 DB/二进制/配置/软链副本，保留截图与日志。
  - 本轮不启用 HLS：默认 MP4 占位流已覆盖直播页全部交互；不覆盖 data/media/live 现有切片。

变异（可复跑）：
  U26_MUTATE=no_end_broadcast python3 scripts/verify_live_concurrency.py
  用 Playwright route 把观众/游客页的 GET /api/live/<id> 永久伪造成 status=live，
  模拟「结束广播缺失」；预期结束态断言变红、退出码 1。正常模式必须 checks>=10 failures=0。

用法：python3 scripts/verify_live_concurrency.py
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
import traceback
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]  # user/modules/app/douyin
WORK = Path(os.environ.get("U26_WORK", "/var/tmp/douyin-u26"))
PORT = int(os.environ.get("U26_PORT", "30097"))
BASE = f"http://127.0.0.1:{PORT}"
MUTATE = os.environ.get("U26_MUTATE", "").strip()
SHOT_DIR = WORK / ("shots-" + MUTATE if MUTATE else "shots")
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_DIR = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "U26_BIN", str(ROOT.parents[3] / ".build-p204/user/modules/app/douyin/douyin")))
PASSWORD = "Passw0rd!"

checks = []
page_errors = []
console_errors = []
join_counts = {"host": 0, "viewer": 0, "guest": 0}
message_posts = {"host": 0, "viewer": 0, "guest": 0}
timeline = {}


def check(name, ok, detail=""):
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + str(detail)[:220]) if detail else ""))


def mark(key, value=None):
    timeline[key] = time.monotonic() if value is None else value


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
    pid_file = WORK / "server.pid"
    if not pid_file.exists():
        return
    try:
        pid = int(pid_file.read_text().strip())
    except ValueError:
        pid_file.unlink(missing_ok=True)
        return
    cmdline = Path(f"/proc/{pid}/cmdline")
    # 只杀自己的改名副本，绝不碰并行 agent 的 douyin / douyin-l3。
    if cmdline.exists() and b"douyin-u26" in cmdline.read_bytes():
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
        raise RuntimeError(f"找不到二进制 {BIN_SRC}（可用 U26_BIN 覆盖）")
    if not DB_SRC.exists():
        raise RuntimeError(f"找不到 DB {DB_SRC}")
    if WORK.exists():
        for child in WORK.iterdir():
            if child.name == SHOT_DIR.name:
                shutil.rmtree(child, ignore_errors=True)
            elif child.name.startswith("shots"):
                continue  # 保留另一模式（正常/变异）的截图，便于两次输出对照
            elif child.is_symlink() or child.is_file():
                child.unlink(missing_ok=True)
            else:
                shutil.rmtree(child, ignore_errors=True)
    WORK.mkdir(parents=True, exist_ok=True)
    SHOT_DIR.mkdir(parents=True, exist_ok=True)

    # SQLite backup API 读取含 WAL 的一致快照；直接 copy 主库会丢掉 -wal 里的新数据。
    src = sqlite3.connect(f"file:{DB_SRC}?mode=ro", uri=True)
    dst = sqlite3.connect(WORK / "douyin.db")
    try:
        src.backup(dst)
    finally:
        dst.close()
        src.close()

    media = WORK / "media"
    media.symlink_to(MEDIA_SRC, target_is_directory=True)
    (WORK / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {SCHEMA}\n"
        f"static_dir = {STATIC_DIR}\n"
        "workers = 16\n",
        encoding="utf-8",
    )
    binary = WORK / "douyin-u26"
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
            raise RuntimeError(f"douyin-u26 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-u26 15s 内未就绪，见 {WORK / 'server.log'}")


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
    (WORK / "server.pid").unlink(missing_ok=True)


def cleanup_copies():
    """测后清理 DB/二进制/配置/软链副本；保留截图与 server.log 供复查。"""
    for name in ("douyin.db", "douyin.db-wal", "douyin.db-shm",
                 "douyin-u26", "config.ini", "media"):
        path = WORK / name
        with contextlib.suppress(FileNotFoundError, OSError):
            if path.is_symlink() or path.is_file():
                path.unlink()
            elif path.is_dir():
                shutil.rmtree(path)
    print(f"INFO 清理副本: {WORK}（保留 {SHOT_DIR}、server.log）")


def track_page(page, label):
    page.on("pageerror", lambda exc, label=label: page_errors.append(f"{label}: {exc}"))

    def _track_console(msg, label=label):
        if msg.type != "error":
            return
        text = msg.text or ""
        location = getattr(msg, "location", None) or {}
        url = location.get("url", "") if isinstance(location, dict) else ""
        # 2026-12-03 开播不再自动推流（用户明确要求）：观众端 autoHls 探测会请求
        # 主播未开启的 /media/... HLS 分片并得到 404（页面已降级为「暂无画面」）。
        # 这是预期的资源探测，不是 JS 异常；只过滤这一形态，其它 console error
        # 仍计入 C27。主播手动推流时该 404 自然消失。
        # 隔离 path 下前端仍请求 /hls/live/demo/...，8888 无该路 → 404 属测试环境预期，
        # 与 /media/ 同理不计入 C27（真实 live/demo 有流时不会 404）。
        if "Failed to load resource" in text and (
                "/media/" in (url or text) or "/hls/" in (url or text)):
            return
        console_errors.append(f"{label}: {text}")

    page.on("console", _track_console)
    page.on(
        "request",
        lambda req, label=label: join_counts.__setitem__(
            label, join_counts[label] + 1)
        if req.method == "POST" and req.url.endswith("/join")
        else None,
    )
    page.on(
        "request",
        lambda req, label=label: message_posts.__setitem__(
            label, message_posts[label] + 1)
        if req.method == "POST" and re.search(r"/api/live/\d+/messages$", req.url)
        else None,
    )
    page.set_default_timeout(20000)


async def login(page, account):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=20000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function("() => location.hash.indexOf('/feed') >= 0", timeout=20000)
    await page.wait_for_timeout(250)


async def viewer_count(page):
    try:
        return await page.evaluate(
            """() => {
              const el = document.querySelector('#liveViewers');
              if (!el) return -1;
              const m = (el.textContent || '').match(/在线\\s*(\\d+)/);
              return m ? Number(m[1]) : -1;
            }"""
        )
    except Exception:
        return -1


async def chat_lines(page):
    try:
        return await page.eval_on_selector_all(
            "#liveChat .live-msg", "els => els.map(e => e.textContent || '')")
    except Exception:
        return []


async def wait_chat_all(page, contents, timeout):
    """等待 #liveChat 同时包含全部 contents（子串匹配）。"""
    await page.wait_for_function(
        """(contents) => {
          const text = Array.from(document.querySelectorAll('#liveChat .live-msg'))
            .map(n => n.textContent || '');
          return contents.every(c => text.some(t => t.includes(c)));
        }""",
        arg=contents,
        timeout=timeout,
    )


async def wait_ended(page, timeout):
    await page.wait_for_function(
        """() => {
          const el = document.querySelector('.live-state');
          return !!el && el.textContent.includes('直播已结束');
        }""",
        timeout=timeout,
    )


async def wait_count(page, minimum, timeout=10000):
    try:
        await page.wait_for_function(
            """(minimum) => {
              const el = document.querySelector('#liveViewers');
              if (!el) return false;
              const m = (el.textContent || '').match(/在线\\s*(\\d+)/);
              return !!m && Number(m[1]) >= minimum;
            }""",
            arg=minimum,
            timeout=timeout,
        )
        return True
    except Exception:
        return False


async def snapshot_counts(pages):
    return [await viewer_count(p) for p in pages]


async def wait_counts_consistent(pages, timeout=12000):
    deadline = time.monotonic() + timeout / 1000.0
    last = []
    while time.monotonic() < deadline:
        last = await snapshot_counts(pages)
        if len(last) == 3 and len(set(last)) == 1 and last[0] >= 2:
            return True, last
        await asyncio.sleep(0.5)
    return False, last


async def wait_event(event, timeout):
    try:
        await asyncio.wait_for(event.wait(), timeout=timeout)
        return True
    except asyncio.TimeoutError:
        return False


async def send_live_message(page, content):
    """在 #liveInput 填入并用 Enter 发送；等输入框清空（发送成功）且目标文本出现。"""
    await page.fill("#liveInput", content)
    await page.press("#liveInput", "Enter")
    for _ in range(40):
        try:
            value = await page.input_value("#liveInput", timeout=1000)
        except Exception:
            value = None
        if value == "":
            break
        await asyncio.sleep(0.1)
    await wait_chat_all(page, [content], timeout=6000)


async def install_no_end_broadcast(page):
    """变异：让该页轮询的 GET /api/live/<id> 永远返回 status=live。"""
    async def handler(route):
        request = route.request
        if request.method == "GET" and re.search(r"/api/live/\d+$", request.url):
            response = await route.fetch()
            data = json.loads(await response.text())
            data["status"] = "live"
            await route.fulfill(
                status=200, content_type="application/json",
                body=json.dumps(data))
            return
        await route.continue_()

    await page.route("**/api/live/*", handler)


async def host_flow(ctx, state):
    state["host_start"] = time.monotonic()
    page = await ctx.new_page()
    track_page(page, "host")
    title = f"U26 并发验收 {int(time.time()) % 100000}"
    state["title"] = title
    try:
        await login(page, "user01")
        await page.goto(BASE + "/#/live", wait_until="domcontentloaded")
        await page.wait_for_selector("#liveTitle", timeout=20000)
        await page.fill("#liveTitle", title)
        await page.click("[data-action=live-start]")
        await page.wait_for_function(
            "() => /^#\\/live\\/\\d+$/.test(location.hash)", timeout=15000)
        hash_value = await page.evaluate("() => location.hash")
        matched = re.search(r"/live/(\d+)", hash_value)
        session_id = int(matched.group(1)) if matched else 0
        state["session_id"] = session_id
        check("C02 主播 user01 开播并进入 #/live/<id>", session_id > 0,
              f"id={session_id} title={title!r}")
        await page.wait_for_selector("#liveViewers", timeout=20000)
        mark("host_ready")
        state["host_ready"].set()

        joined = await wait_count(page, 2, timeout=15000)
        check("C03 主播端在线数 >=2（观众 A 已 join）", joined,
              f"count={await viewer_count(page)} joins={join_counts['host']}")

        # 观众 A 发完 5 条后广播；5s 窗口从最后一条发送完成起算。
        got_done = await wait_event(state["viewer_done"], timeout=30000)
        contents = state["viewer_contents"]
        t0 = state.get("viewer_done_ts", time.monotonic())
        seen_5 = False
        if got_done:
            try:
                await wait_chat_all(page, contents, timeout=5000)
                seen_5 = True
            except Exception:
                seen_5 = False
        elapsed = time.monotonic() - t0
        check("C04 主播端 5s 内看到观众 A 的 5 条弹幕", seen_5,
              f"elapsed={elapsed:.2f}s done={got_done}")
        lines = await chat_lines(page)
        order = [re.search(r"U26A-(\d+)-", line).group(1)
                 for line in lines if re.search(r"U26A-(\d+)-", line)]
        check("C05 主播端弹幕顺序与发送顺序一致", order == ["1", "2", "3", "4", "5"],
              f"order={order}")

        host_msg = f"U26H-{state['suffix']}"
        state["host_msg"] = host_msg
        await send_live_message(page, host_msg)
        state["host_sent"].set()
        check("C06 主播端发出后续 1 条弹幕", True, host_msg)

        guest_page = state.get("guest_page")
        viewer_page = state.get("viewer_page")
        if guest_page is not None and viewer_page is not None:
            await wait_event(state["guest_entered"], timeout=12000)
            consistent, counts = await wait_counts_consistent(
                [page, viewer_page, guest_page], timeout=15000)
        else:
            consistent, counts = False, []
        check("C07 三端「在线 N 人」最终一致且 >=2", consistent, f"counts={counts}")
        if consistent:
            check("C08 游客未登录不计入在线数（三端均为 2）", counts[0] == 2,
                  f"counts={counts} guest_joins={join_counts['guest']}")

        # 等观众 A 与游客都确认收到双向消息，再结束直播。
        viewer_ok = await wait_event(state["viewer_verified"], timeout=25000)
        state["viewer_ok_before_end"] = viewer_ok
        guest_ok = await wait_event(state["guest_verified"], timeout=25000)
        state["guest_ok_before_end"] = guest_ok
        state["end_click_ts"] = time.monotonic()
        state["end_clicked"].set()
        try:
            await page.click("[data-action=live-end]", timeout=10000)
            await wait_ended(page, timeout=5000)
            host_elapsed = time.monotonic() - state["end_click_ts"]
            state["host_end_checked"] = True
            check("C09 主播端结束直播后 5s 内显示「直播已结束」", host_elapsed <= 5.0,
                  f"elapsed={host_elapsed:.2f}s")
        except Exception as exc:
            state["host_end_checked"] = True
            check("C09 主播端结束直播后 5s 内显示「直播已结束」", False, str(exc)[:160])
        await page.wait_for_timeout(400)
        await page.screenshot(path=str(SHOT_DIR / "u26_host_ended.png"), full_page=True)

        await page.reload(wait_until="domcontentloaded")
        await page.wait_for_selector(".live-state", timeout=20000)
        text = await page.locator(".live-state").inner_text()
        no_input = await page.locator("#liveInput").count() == 0
        no_viewers = await page.locator("#liveViewers").count() == 0
        check("C10 主播端刷新重进仍显示「直播已结束」且无在线数/输入框",
              "直播已结束" in text and no_input and no_viewers,
              f"text={text!r} input={not no_input} viewers={not no_viewers}")
    except Exception:
        traceback.print_exc()
        check("C02-C10 主播流程无异常", False, "见 traceback")
    finally:
        state["host_done"].set()


async def viewer_flow(ctx, state):
    state["viewer_start"] = time.monotonic()
    page = await ctx.new_page()
    state["viewer_page"] = page
    track_page(page, "viewer")
    await state["host_ready"].wait()
    try:
        await login(page, "user02")
        room_url = f"{BASE}/#/live/{state['session_id']}"
        if MUTATE == "no_end_broadcast":
            await install_no_end_broadcast(page)
        await page.goto(room_url, wait_until="domcontentloaded")
        await page.wait_for_selector("#liveInput", timeout=20000)
        mark("viewer_enter")
        check("C11 观众 user02 登录并进入同一房间",
              f"/live/{state['session_id']}" in await page.evaluate("() => location.hash"),
              f"hash={await page.evaluate('() => location.hash')} joins={join_counts['viewer']}")
        joined = await wait_count(page, 2, timeout=15000)
        check("C12 观众端在线数 >=2", joined, f"count={await viewer_count(page)}")

        # 等游客也进入（保证首条弹幕发出时三端都在房间里，而不是串行完成）。
        await wait_event(state["guest_entered"], timeout=15000)
        contents = state["viewer_contents"]
        for i, content in enumerate(contents, start=1):
            if i == 1:
                mark("viewer_first_send")
            await send_live_message(page, content)
        state["viewer_done_ts"] = time.monotonic()
        state["viewer_done"].set()
        mark("viewer_last_send", state["viewer_done_ts"])

        own = await chat_lines(page)
        ok_own = all(any(c in line for line in own) for c in contents)
        order = [re.search(r"U26A-(\d+)-", line).group(1)
                 for line in own if re.search(r"U26A-(\d+)-", line)]
        check("C13 观众 A 端看到自己的 5 条弹幕", ok_own,
              f"seen={[c in chr(10).join(own) for c in contents]}")
        check("C14 观众 A 端弹幕顺序正确", order == ["1", "2", "3", "4", "5"],
              f"order={order}")

        await wait_event(state["host_sent"], timeout=15000)
        try:
            await wait_chat_all(page, [state["host_msg"]], timeout=10000)
            check("C15 观众 A 端看到主播端后续 1 条（双向）", True, state["host_msg"])
        except Exception:
            check("C15 观众 A 端看到主播端后续 1 条（双向）", False, state["host_msg"])
        state["viewer_verified"].set()

        if not await wait_event(state["end_clicked"], timeout=45000):
            raise RuntimeError("等待主播结束直播超时")
        try:
            await wait_ended(page, timeout=6000)
            elapsed = time.monotonic() - state["end_click_ts"]
            state["viewer_end_checked"] = True
            check("C16 观众端 5s 内显示「直播已结束」", elapsed <= 5.0,
                  f"elapsed={elapsed:.2f}s")
        except Exception as exc:
            state["viewer_end_checked"] = True
            check("C16 观众端 5s 内显示「直播已结束」", False, str(exc)[:160])
        await page.wait_for_timeout(300)
        await page.screenshot(path=str(SHOT_DIR / "u26_viewer_ended.png"), full_page=True)

        await page.reload(wait_until="domcontentloaded")
        await page.wait_for_selector(".live-state", timeout=20000)
        text = await page.locator(".live-state").inner_text()
        no_input = await page.locator("#liveInput").count() == 0
        no_viewers = await page.locator("#liveViewers").count() == 0
        check("C17 观众端刷新重进仍显示「直播已结束」且无在线数/输入框",
              "直播已结束" in text and no_input and no_viewers,
              f"text={text!r} input={not no_input} viewers={not no_viewers}")
    except Exception:
        traceback.print_exc()
        check("C11-C17 观众流程无异常", False, "见 traceback")
    finally:
        state["viewer_done"].set()
        state["viewer_verified"].set()


async def guest_flow(ctx, state):
    state["guest_start"] = time.monotonic()
    page = await ctx.new_page()
    state["guest_page"] = page
    track_page(page, "guest")
    await state["host_ready"].wait()
    try:
        room_url = f"{BASE}/#/live/{state['session_id']}"
        if MUTATE == "no_end_broadcast":
            await install_no_end_broadcast(page)
        await page.goto(room_url, wait_until="domcontentloaded")
        await page.wait_for_selector(".live-state", timeout=20000)
        await page.wait_for_selector("#liveChat", timeout=20000)
        mark("guest_enter")
        no_input = await page.locator("#liveInput").count() == 0
        no_end = await page.locator("[data-action=live-end]").count() == 0
        no_login = await page.locator("#authAccount").count() == 0
        token = await page.evaluate(
            "() => localStorage.getItem('douyin_token') || localStorage.getItem('token')")
        # 产品现状：直播中游客页也渲染 #liveInput（发送时会 401），游客只观看=不发；
        # 因此这里断言「未登录 + 无结束按钮 + 无 join/无弹幕 POST」，不要求隐藏输入框。
        check("C18 游客未登录进入同一房间（无结束按钮/无 token，只观看）",
              no_end and no_login and not token,
              f"end={no_end} token={token!r} input_visible={not no_input}")
        state["guest_entered"].set()

        joined = await wait_count(page, 2, timeout=15000)
        check("C19 游客端在线数 >=2", joined, f"count={await viewer_count(page)}")

        await wait_event(state["host_sent"], timeout=20000)
        all_contents = list(state["viewer_contents"]) + [state["host_msg"]]
        try:
            await wait_chat_all(page, all_contents, timeout=15000)
            check("C20 游客端看到观众 A 的 5 条 + 主播 1 条（只观看）", True,
                  f"items={len(all_contents)}")
        except Exception:
            check("C20 游客端看到观众 A 的 5 条 + 主播 1 条（只观看）", False,
                  f"lines={len(await chat_lines(page))}")
        check("C21 游客全程未发起 join / 未发弹幕",
              join_counts["guest"] == 0 and message_posts["guest"] == 0,
              f"joins={join_counts['guest']} posts={message_posts['guest']}")
        state["guest_verified"].set()

        if not await wait_event(state["end_clicked"], timeout=45000):
            raise RuntimeError("等待主播结束直播超时")
        try:
            await wait_ended(page, timeout=6000)
            elapsed = time.monotonic() - state["end_click_ts"]
            state["guest_end_checked"] = True
            check("C22 游客端 5s 内显示「直播已结束」", elapsed <= 5.0,
                  f"elapsed={elapsed:.2f}s")
        except Exception as exc:
            state["guest_end_checked"] = True
            check("C22 游客端 5s 内显示「直播已结束」", False, str(exc)[:160])
        await page.wait_for_timeout(300)
        await page.screenshot(path=str(SHOT_DIR / "u26_guest_ended.png"), full_page=True)

        await page.reload(wait_until="domcontentloaded")
        await page.wait_for_selector(".live-state", timeout=20000)
        text = await page.locator(".live-state").inner_text()
        no_input2 = await page.locator("#liveInput").count() == 0
        no_viewers = await page.locator("#liveViewers").count() == 0
        check("C23 游客端刷新重进仍显示「直播已结束」且无在线数/输入框",
              "直播已结束" in text and no_input2 and no_viewers,
              f"text={text!r} input={not no_input2} viewers={not no_viewers}")
    except Exception:
        traceback.print_exc()
        check("C18-C23 游客流程无异常", False, "见 traceback")
    finally:
        state["guest_entered"].set()
        state["guest_verified"].set()


async def run(pw):
    browser = await pw.chromium.launch(
        headless=True,
        args=["--no-sandbox", "--autoplay-policy=no-user-gesture-required"],
    )
    suffix = str(int(time.time()))[-6:]
    state = {
        "suffix": suffix,
        "viewer_contents": [f"U26A-{i}-{suffix}" for i in range(1, 6)],
        "host_msg": "",
        "host_ready": asyncio.Event(),
        "guest_entered": asyncio.Event(),
        "viewer_done": asyncio.Event(),
        "viewer_verified": asyncio.Event(),
        "guest_verified": asyncio.Event(),
        "host_sent": asyncio.Event(),
        "end_clicked": asyncio.Event(),
        "host_done": asyncio.Event(),
    }
    # 三个 context 使用不同 XFF，登录限流按客户端 IP 计数（默认 5 次/分钟）。
    xff = {"host": "10.26.0.1", "viewer": "10.26.0.2", "guest": "10.26.0.3"}
    ctx_host = await browser.new_context(
        viewport={"width": 390, "height": 844},
        extra_http_headers={"X-Forwarded-For": xff["host"]})
    ctx_viewer = await browser.new_context(
        viewport={"width": 390, "height": 844},
        extra_http_headers={"X-Forwarded-For": xff["viewer"]})
    ctx_guest = await browser.new_context(
        viewport={"width": 390, "height": 844},
        extra_http_headers={"X-Forwarded-For": xff["guest"]})

    t0 = time.monotonic()
    mark("gather_start", t0)
    results = await asyncio.wait_for(
        asyncio.gather(
            host_flow(ctx_host, state),
            viewer_flow(ctx_viewer, state),
            guest_flow(ctx_guest, state),
            return_exceptions=True,
        ),
        timeout=150,
    )
    for role, result in zip(("主播", "观众 A", "游客"), results):
        if isinstance(result, Exception):
            traceback.print_exception(type(result), result, result.__traceback__)
            check(f"{role}并发流程无异常", False, f"{type(result).__name__}: {result}")

    starts = [state.get("host_start"), state.get("viewer_start"), state.get("guest_start")]
    valid_starts = [s for s in starts if s]
    spread = (max(valid_starts) - min(valid_starts)) if len(valid_starts) == 3 else 99
    check("C01 三个 context 并发启动（起始时间差 <1s）", spread < 1.0,
          f"spread={spread:.3f}s starts={[round(s - t0, 3) for s in valid_starts]}")
    ordered = (
        timeline.get("host_ready", 0) < timeline.get("guest_enter", 0)
        < timeline.get("viewer_first_send", 0))
    check("C24 操作时间线重叠（主播就绪 < 游客进入 < 观众发首条）", ordered,
          f"host={timeline.get('host_ready', 0) - t0:.2f}s "
          f"guest={timeline.get('guest_enter', 0) - t0:.2f}s "
          f"first_send={timeline.get('viewer_first_send', 0) - t0:.2f}s")

    end_checked = all(state.get(k) for k in
                      ("host_end_checked", "viewer_end_checked", "guest_end_checked"))
    check("C25 三端结束态断言均执行（主播/观众/游客）", end_checked,
          f"host={state.get('host_end_checked')} viewer={state.get('viewer_end_checked')} "
          f"guest={state.get('guest_end_checked')}")

    await asyncio.sleep(0.5)
    check("C26 并发期间无 pageerror", len(page_errors) == 0, f"errors={page_errors[:3]}")
    check("C27 并发期间无 console error", len(console_errors) == 0,
          f"errors={console_errors[:3]}")

    shots = [SHOT_DIR / "u26_host_ended.png",
             SHOT_DIR / "u26_viewer_ended.png",
             SHOT_DIR / "u26_guest_ended.png"]
    sizes = [p.stat().st_size if p.exists() else 0 for p in shots]
    check("C28 截图 3 张存在（主播/观众/游客，结束态）",
          all(size > 10_000 for size in sizes), f"sizes={sizes} dir={SHOT_DIR}")

    await asyncio.sleep(0.3)
    await browser.close()
    print(f"INFO session={state.get('session_id')} title={state.get('title')!r} "
          f"shots={SHOT_DIR}")


async def main():
    proc = None
    try:
        if MUTATE:
            print(f"INFO 变异模式 U26_MUTATE={MUTATE}（预期结束态断言变红）")
        if not port_free():
            stop_previous()
        if not port_free():
            print(f"FAIL 端口 {PORT} 被占用且不是本脚本的 douyin-u26；请设置 U26_PORT")
            return 1
        proc = start_service()
        print(f"INFO 测试服务 {BASE}（DB 副本 {WORK / 'douyin.db'}，二进制 douyin-u26）")
        async with async_playwright() as pw:
            await run(pw)
    except Exception as exc:  # noqa: BLE001
        print(f"FAIL 未捕获异常: {exc}")
        traceback.print_exc()
    finally:
        stop_service(proc)
        cleanup_copies()

    failed = [name for name, ok, _ in checks if not ok]
    print(f"checks={len(checks)} failures={len(failed)}")
    if failed:
        print("FAILED: " + "; ".join(failed))
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
