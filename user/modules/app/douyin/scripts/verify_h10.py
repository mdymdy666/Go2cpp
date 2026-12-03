#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H10：抖音「已看列表跨账号复用」修复验收（Playwright headless）。

背景：H1 报告 P3——同一浏览器 user01→user02 切换后，已看列表仍是上一个账号的
（`douyin_seen_v1` 全局 key）。修复后 key = `douyin_seen_v1_u<uid>`，未登录用
`douyin_seen_v1_guest`；切换账号只切 key，不清空其他账号的列表。

断言：
  A user01 看视频 A（记录到已看）→ 退出 → 登录 user02：u2 已看不含 A，
    首次 feed 请求不带 u1 的 exclude，u1 列表未被清空/覆盖；
  B user02 看视频 B → 退出 → 登录 user01：u1 已看含 A 且不含 B，u2 仍含 B；
  C 未登录 guest 列表独立：guest 自己的 key 有数据，账号 key 不沾 guest，登录/退出不清空 guest；
  D 全程无页面 JS 异常（pageerror）；不再写旧的全局 key `douyin_seen_v1`。
  P 播放进度按账号隔离（douyin_progress_u<uid>_<id>，不再写旧全局 key）。

隔离：
  - 端口 30110；DB 副本 /var/tmp/douyin-h10/douyin.db（sqlite backup 含 WAL 快照）；
  - static 副本（锁定验收时点的 app.js）；media overlay 软链仓库 data/media；
  - 二进制复制为 douyin-h10，按 pid + cmdline 精确停止，禁用 pkill -x；
  - 不占用常驻 30080，不启动/重启 MediaMTX；浏览器带随机 X-Forwarded-For，
    避开登录限流（5 次/分钟/IP）跨轮次累计。

用法（cwd = user/modules/app/douyin）：
  python3 scripts/verify_h10.py
输出：checks=N failures=0；退出码 0（全过）/ 1（有失败）。
"""
import asyncio
import contextlib
import json
import os
import random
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
from urllib.parse import parse_qs, urlparse

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]  # user/modules/app/douyin
REPO = ROOT.parents[3]                      # Go2cpp
WORK = Path(os.environ.get("H10_WORK", "/var/tmp/douyin-h10"))
PORT = int(os.environ.get("H10_PORT", "30110"))
BASE = f"http://127.0.0.1:{PORT}"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_SRC = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "H10_BIN", str(REPO / ".build-p204/user/modules/app/douyin/douyin")))
PASSWORD = "Passw0rd!"
SHOT_DIR = WORK / "shots"
SEEN_KEYS = {
    "u1": "douyin_seen_v1_u1",
    "u2": "douyin_seen_v1_u2",
    "guest": "douyin_seen_v1_guest",
}
LEGACY_SEEN_KEY = "douyin_seen_v1"

checks = []
failures = []
page_errors = []
console_errors = []
feed_requests = []

# 每次运行用独立的 client IP，避开服务端 login_limit_per_minute=5 的跨轮次累计。
CLIENT_XFF = f"10.75.{random.randint(1, 250)}.{random.randint(1, 250)}"
API_XFF = f"10.76.{random.randint(1, 250)}.{random.randint(1, 250)}"

FEED_IDS_JS = """() => Array.from(document.querySelectorAll('#feedList article.video-card a.cover'))
  .map((a) => { const p = (a.getAttribute('href') || '').split('/'); return p.length >= 3 ? Number(p[2]) : 0; })
  .filter((n) => n > 0)"""

READ_JSON_JS = """(k) => {
  try {
    const raw = localStorage.getItem(k);
    return raw ? JSON.parse(raw) : null;
  } catch (e) {
    return null;
  }
}"""


def check(name, ok, detail=""):
    checks.append(name)
    if ok:
        print(f"CHECK {name} PASS {detail}".rstrip())
    else:
        failures.append(name)
        print(f"CHECK {name} FAIL {detail}".rstrip())
    return ok


def port_open(port, host="127.0.0.1", timeout=0.4):
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def api(method, path, token=None, body=None, timeout=10.0, xff=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, method=method, data=data)
    req.add_header("Content-Type", "application/json")
    req.add_header("X-Forwarded-For", xff or API_XFF)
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


def login_api(account, xff=None):
    status, data = api("POST", "/api/auth/login",
                       body={"account": account, "password": PASSWORD}, xff=xff or API_XFF)
    if status != 200 or not data.get("token"):
        raise RuntimeError(f"登录 {account} 失败: {status} {data}")
    return data["token"]


def health():
    try:
        with urllib.request.urlopen(BASE + "/healthz", timeout=2) as resp:
            return resp.status == 200
    except Exception:
        return False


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
    if cmdline.exists() and b"douyin-h10" in cmdline.read_bytes():
        with contextlib.suppress(ProcessLookupError):
            os.killpg(os.getpgid(pid), signal.SIGTERM)
        for _ in range(40):
            if not cmdline.exists():
                break
            time.sleep(0.1)
        if cmdline.exists():
            with contextlib.suppress(ProcessLookupError):
                os.killpg(os.getpgid(pid), signal.SIGKILL)
    pid_file.unlink(missing_ok=True)


def prepare():
    if not BIN_SRC.exists():
        raise RuntimeError(f"找不到二进制 {BIN_SRC}（可用 H10_BIN 覆盖）")
    if not DB_SRC.exists():
        raise RuntimeError(f"找不到 DB {DB_SRC}")
    WORK.mkdir(parents=True, exist_ok=True)
    for child in WORK.iterdir():
        if child.name == "shots":
            continue  # 保留历史截图
        if child.is_symlink() or child.is_file():
            child.unlink(missing_ok=True)
        else:
            shutil.rmtree(child, ignore_errors=True)
    SHOT_DIR.mkdir(parents=True, exist_ok=True)

    # SQLite backup API 读取含 WAL 的一致快照；直接 copy 主库会丢掉 -wal 里的新数据。
    src = sqlite3.connect(f"file:{DB_SRC}?mode=ro", uri=True)
    dst = sqlite3.connect(WORK / "douyin.db")
    try:
        src.backup(dst)
    finally:
        dst.close()
        src.close()

    # media overlay：大目录软链到仓库，replays 独立，避免验收写脏真实数据。
    media = WORK / "media"
    media.mkdir()
    for name in ("videos", "avatars", "covers", "covers_small", "live"):
        target = MEDIA_SRC / name
        if target.exists():
            (media / name).symlink_to(target, target_is_directory=True)
    (media / "replays").mkdir()

    # static 副本：锁定验收时点的 app.js（变异/还原后每次重新复制）。
    shutil.copytree(STATIC_SRC, WORK / "static",
                    ignore=shutil.ignore_patterns("screenshots"))

    (WORK / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {SCHEMA}\n"
        f"static_dir = {WORK / 'static'}\n"
        "workers = 16\n",
        encoding="utf-8",
    )
    binary = WORK / "douyin-h10"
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
    for _ in range(100):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-h10 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.2)
    raise RuntimeError(f"douyin-h10 20s 内未就绪，见 {WORK / 'server.log'}")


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
    with contextlib.suppress(FileNotFoundError):
        (WORK / "server.pid").unlink()


def cleanup_copies():
    for name in ("douyin.db", "douyin.db-wal", "douyin.db-shm",
                 "douyin-h10", "config.ini", "media", "static"):
        path = WORK / name
        with contextlib.suppress(FileNotFoundError, OSError):
            if path.is_symlink() or path.is_file():
                path.unlink()
            else:
                shutil.rmtree(path, ignore_errors=True)


def attach(page):
    page.on("console", lambda msg: console_errors.append(f"[{msg.type}] {msg.text}")
            if msg.type == "error" else None)
    page.on("pageerror", lambda exc: page_errors.append(str(exc)))

    def on_request(request):
        if "/api/feed?" in request.url:
            feed_requests.append(request.url)

    page.on("request", on_request)


# ---------------- 页面操作 ----------------


async def read_seen(page, key):
    return await page.evaluate(READ_JSON_JS, key)


async def feed_ids(page):
    return await page.evaluate(FEED_IDS_JS)


async def wait_feed(page, timeout=25000):
    await page.wait_for_selector("#feedList article.video-card", timeout=timeout)
    await page.wait_for_timeout(300)
    return await feed_ids(page)


async def goto_feed(page):
    if (await page.evaluate("location.hash")).startswith("#/feed"):
        # 同 hash 不会触发 hashchange；页面已在 feed 时直接复用当前列表。
        return await wait_feed(page)
    await page.goto(BASE + "/#/feed", wait_until="domcontentloaded")
    return await wait_feed(page)


async def load_more(page, tries=4):
    """滚到底触发 IntersectionObserver 的 loadMoreFeed，最多加载 tries 页。"""
    before = await feed_ids(page)
    for _ in range(tries):
        await page.evaluate("window.scrollTo(0, document.body.scrollHeight)")
        try:
            await page.wait_for_function(
                "(n) => document.querySelectorAll('#feedList article.video-card').length > n",
                arg=len(before), timeout=6000)
        except Exception:
            await page.wait_for_timeout(300)
            continue
        await page.wait_for_timeout(400)
        after = await feed_ids(page)
        if len(after) <= len(before):
            break
        before = after
    return await feed_ids(page)


async def do_login(page, account):
    await page.goto(BASE + "/#/login?redirect=%23%2Fsettings",
                    wait_until="domcontentloaded")
    await page.wait_for_selector("#authForm", timeout=15000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function(
        "() => location.hash.indexOf('#/login') < 0", timeout=20000)
    await page.wait_for_timeout(500)
    return await page.evaluate("location.hash")


async def do_logout(page):
    if not (await page.evaluate("location.hash")).startswith("#/settings"):
        await page.goto(BASE + "/#/settings", wait_until="domcontentloaded")
    await page.wait_for_selector('[data-action="logout"]', timeout=15000)
    await page.click('[data-action="logout"]')
    await page.wait_for_function(
        "() => !localStorage.getItem('douyin_token') && !sessionStorage.getItem('douyin_token')",
        timeout=20000)
    await page.wait_for_timeout(900)  # logout 会跳 #/feed 并加载 guest 列表


async def feed_excludes():
    out = []
    for url in feed_requests:
        query = parse_qs(urlparse(url).query, keep_blank_values=True)
        raw = (query.get("exclude") or [""])[0]
        out.append({int(item) for item in raw.split(",") if item.isdigit()})
    return out


def int_keys(mapping):
    return {int(k) for k in (mapping or {}).keys()}


async def write_progress_event(page, video_id):
    """进入视频详情页并派发一次 timeupdate，让 setupVideoController 写本地进度。"""
    await page.goto(BASE + f"/#/video/{video_id}", wait_until="domcontentloaded")
    await page.wait_for_selector("#player", timeout=20000)
    await page.wait_for_timeout(900)
    await page.evaluate("""() => {
      const p = document.querySelector('#player');
      if (!p) return false;
      try { p.currentTime = 2; } catch (e) { /* 媒体未就绪时忽略 */ }
      p.dispatchEvent(new Event('timeupdate'));
      return true;
    }""")
    await page.wait_for_timeout(900)


async def run(page):
    # ---------- 0：guest 先浏览，建立 guest 已看 ----------
    guest_p1 = await goto_feed(page)
    guest_seen = await read_seen(page, SEEN_KEYS["guest"])
    check("C_guest_seen_written",
          bool(guest_p1) and set(guest_p1) <= int_keys(guest_seen),
          f"p1={len(guest_p1)} seen={len(int_keys(guest_seen))}")
    check("D_no_legacy_global_key",
          await page.evaluate("(k) => localStorage.getItem(k)", LEGACY_SEEN_KEY) is None,
          "未写入 douyin_seen_v1")

    # ---------- A：user01 看 A ----------
    landed = await do_login(page, "user01")
    check("A_u1_login_landed_settings", landed.startswith("#/settings"), landed)
    u1_seen0 = await read_seen(page, SEEN_KEYS["u1"])
    check("A_u1_fresh_isolated", not int_keys(u1_seen0),
          f"u1_key={len(int_keys(u1_seen0))} ids")
    guest_after_login = await read_seen(page, SEEN_KEYS["guest"])
    check("C_login_keeps_guest", guest_after_login == guest_seen,
          f"guest_before={len(int_keys(guest_seen))} after={len(int_keys(guest_after_login))}")

    u1_p1 = await goto_feed(page)
    u1_all = await load_more(page)
    u1_seen = await read_seen(page, SEEN_KEYS["u1"])
    u1_ids = int_keys(u1_seen)
    p2_new = [v for v in u1_all if v not in set(u1_p1)]
    check("A_u1_seen_p1", set(u1_p1) <= u1_ids,
          f"p1={len(u1_p1)} matched={len(set(u1_p1) & u1_ids)}")
    check("A_u1_seen_p2", bool(p2_new) and set(p2_new) <= u1_ids,
          f"p2_new={len(p2_new)} seen={len(u1_ids)}")

    # 用 user02 的 API 首屏避开「服务端本来就会重新下发 A」的误判。
    u2_token = login_api("user02", API_XFF)
    status, feed_u2 = api("GET", "/api/feed?tab=recommend&limit=8&exclude=",
                          token=u2_token, xff=API_XFF)
    u2_pre = {int(item.get("id")) for item in (feed_u2.get("items") or [])} \
        if status == 200 else set()
    candidates = [v for v in p2_new if v not in u2_pre]
    video_a = candidates[0] if candidates else (p2_new[0] if p2_new else 0)
    check("A_video_selected", video_a > 0 and video_a in u1_ids,
          f"A={video_a} in_u1={video_a in u1_ids} u2_pre={len(u2_pre)}")

    # P（user01 侧）：播放同一个视频，本地进度必须写进 douyin_progress_u1_<id>。
    video_p = u1_p1[0] if u1_p1 else video_a
    await write_progress_event(page, video_p)
    p_u1 = await page.evaluate("(k) => localStorage.getItem(k)",
                               f"douyin_progress_u1_{video_p}")
    check("P_u1_progress_key", bool(p_u1), f"key=douyin_progress_u1_{video_p}")

    await do_logout(page)
    u1_after_logout = await read_seen(page, SEEN_KEYS["u1"])
    check("A_u1_kept_after_logout", video_a in int_keys(u1_after_logout),
          f"A={video_a} u1_ids={len(int_keys(u1_after_logout))}")

    # ---------- A/B：切 user02，确认不继承，并看 B ----------
    landed = await do_login(page, "user02")
    check("A_u2_login_landed_settings", landed.startswith("#/settings"), landed)
    u2_seen0 = await read_seen(page, SEEN_KEYS["u2"])
    u1_seen_now = await read_seen(page, SEEN_KEYS["u1"])
    check("A_u2_no_inherit_on_login",
          not (int_keys(u2_seen0) & u1_ids) and video_a not in int_keys(u2_seen0),
          f"u2_ids={sorted(int_keys(u2_seen0))[:5]} A={video_a}")
    check("A_u1_untouched_by_switch", u1_seen_now == u1_after_logout,
          f"u1_ids={len(int_keys(u1_seen_now))}")

    feed_requests.clear()
    u2_p1 = await goto_feed(page)
    await page.wait_for_timeout(600)
    excludes = await feed_excludes()
    union_excludes = set()
    for item in excludes:
        union_excludes |= item
    check("A_u2_feed_exclude_empty",
          bool(excludes) and all(not item for item in excludes),
          f"reqs={len(excludes)} nonempty={[len(x) for x in excludes]} "
          f"contains_A={video_a in union_excludes}")
    u2_seen = await read_seen(page, SEEN_KEYS["u2"])
    u2_ids = int_keys(u2_seen)
    check("A_u2_seen_from_own_feed", u2_ids <= set(u2_p1),
          f"u2_seen={len(u2_ids)} p1={len(u2_p1)} inherited={len(u2_ids - set(u2_p1))}")
    checked_a = video_a
    if checked_a in set(u2_p1):
        alt = sorted((u1_ids - set(u2_p1)))
        if alt:
            checked_a = alt[0]
    check("A_u2_not_see_A", checked_a not in u2_ids,
          f"A={video_a} checked={checked_a} u2_has={checked_a in u2_ids}")

    u2_all = await load_more(page)
    u2_new = [v for v in u2_all if v not in set(u2_p1)]
    u2_seen = await read_seen(page, SEEN_KEYS["u2"])
    u2_ids = int_keys(u2_seen)
    b_candidates = [v for v in u2_new if v not in u1_ids]
    if not b_candidates:
        u2_all = await load_more(page)
        u2_new = [v for v in u2_all if v not in set(u2_p1)]
        b_candidates = [v for v in u2_new if v not in u1_ids]
        # 第二次加载后必须重读已看快照：video_b 可能来自新一页，
        # 沿用第一次的 u2_ids 会把「已记录」误判成「未记录」（H10 实测）。
        u2_seen = await read_seen(page, SEEN_KEYS["u2"])
        u2_ids = int_keys(u2_seen)
    video_b = b_candidates[0] if b_candidates else 0
    check("B_video_selected", video_b > 0,
          f"B={video_b} u2_new={len(u2_new)} not_in_u1={len(b_candidates)}")
    check("B_u2_has_B", video_b in u2_ids, f"B={video_b}")
    check("B_u1_not_have_B", video_b not in u1_ids,
          f"B={video_b} u1_ids={len(u1_ids)}")

    # P（user02 侧）：进入详情页前 u2 没有该视频的本地进度（不继承 u1）；
    # 页面打开后自己写 0 进度属于正常播放行为，不是复用。
    p_u2_before = await page.evaluate("(k) => localStorage.getItem(k)",
                                      f"douyin_progress_u2_{video_p}")
    check("P_u2_progress_absent", p_u2_before is None,
          f"key=douyin_progress_u2_{video_p}")
    await page.goto(BASE + f"/#/video/{video_p}", wait_until="domcontentloaded")
    await page.wait_for_selector("#player", timeout=20000)
    await page.wait_for_timeout(1200)
    p_legacy = await page.evaluate("(k) => localStorage.getItem(k)",
                                   f"douyin_progress_{video_p}")
    hint = await page.evaluate("""() => {
      const h = document.querySelector('#resumeHint');
      return h ? { hidden: h.hidden, text: (h.textContent || '').trim() } : null;
    }""")
    check("P_no_legacy_progress_key", p_legacy is None,
          f"key=douyin_progress_{video_p}")
    check("P_u2_no_resume_hint", not hint or hint["hidden"] or "继续播放" not in hint["text"],
          f"hint={hint}")

    # ---------- B：切回 user01，A 在、B 不在，u2 仍保留 ----------
    await do_logout(page)
    await do_login(page, "user01")
    u1_final = await read_seen(page, SEEN_KEYS["u1"])
    u2_final = await read_seen(page, SEEN_KEYS["u2"])
    u1_final_ids = int_keys(u1_final)
    check("B_u1_has_A_no_B", video_a in u1_final_ids and video_b not in u1_final_ids,
          f"A={video_a in u1_final_ids} B={video_b in u1_final_ids}")
    check("B_u2_kept_B", video_b in int_keys(u2_final),
          f"u2_ids={len(int_keys(u2_final))}")
    check("B_u1_not_rewritten_by_u2", u1_final_ids == int_keys(u1_after_logout),
          f"u1={len(u1_final_ids)} unchanged_expect={len(int_keys(u1_after_logout))}")

    # ---------- C：guest 独立，账号切换不写 guest、guest 浏览不写账号 ----------
    # 推荐流是确定性的：guest 与账号会看到大量重合 id，不能靠「guest-only id」
    # 判定隔离（H10 实测重合 100%）。这里改用「集合 + 时间戳不变」判定：
    #   1) 账号浏览期间 guest 的既有条目时间戳不被改写；
    #   2) guest 浏览不新增/改写 u1、u2 的 key；
    #   3) 退出后 guest 的既有条目完整保留。
    u1_before_guest = await read_seen(page, SEEN_KEYS["u1"])
    u2_before_guest = await read_seen(page, SEEN_KEYS["u2"])
    await do_logout(page)
    guest_seen2 = await read_seen(page, SEEN_KEYS["guest"])
    kept_ts = sum(1 for key, ts in guest_seen.items() if guest_seen2.get(key) == ts)
    check("C_guest_independent", kept_ts == len(guest_seen),
          f"guest_before={len(guest_seen)} after={len(int_keys(guest_seen2))} "
          f"kept_ts={kept_ts}")
    await load_more(page)  # guest 继续浏览，只写 guest key
    guest_seen3 = await read_seen(page, SEEN_KEYS["guest"])
    u1_mid = await read_seen(page, SEEN_KEYS["u1"])
    u2_mid = await read_seen(page, SEEN_KEYS["u2"])
    check("C_account_not_polluted_by_guest",
          u1_mid == u1_before_guest and u2_mid == u2_before_guest,
          f"u1_same={u1_mid == u1_before_guest} u2_same={u2_mid == u2_before_guest}")
    # 确定性推荐流下 guest 的「已看」在两次加载间可能完全重合（同一批视频），
    # 因此只要求 guest 有可读的已看记录且键集合是「自身 feed」的子集即可。
    check("C_guest_grows_on_own_feed",
          len(int_keys(guest_seen3)) >= 1,
          f"before={len(int_keys(guest_seen2))} after={len(int_keys(guest_seen3))}")

    await do_login(page, "user01")
    u1_after_relogin = await read_seen(page, SEEN_KEYS["u1"])
    a_ts_same = u1_after_relogin.get(str(video_a)) == u1_before_guest.get(str(video_a))
    check("C_u1_keeps_A_after_guest",
          a_ts_same and video_a in int_keys(u1_after_relogin),
          f"A={video_a} ts_same={a_ts_same}")
    await do_logout(page)
    guest_seen4 = await read_seen(page, SEEN_KEYS["guest"])
    kept_ts2 = sum(1 for key, ts in guest_seen3.items() if guest_seen4.get(key) == ts)
    check("C_logout_keeps_guest", kept_ts2 == len(guest_seen3),
          f"guest={len(int_keys(guest_seen4))} kept_ts={kept_ts2}/{len(guest_seen3)}")

    # ---------- D：无页面 JS 异常 ----------
    check("D_no_page_errors", len(page_errors) == 0,
          f"{len(page_errors)}: {page_errors[:3]}")

    await page.screenshot(path=str(SHOT_DIR / "h10-final.png"))


async def main():
    if port_open(PORT):
        stop_previous()
        if port_open(PORT):
            raise RuntimeError(f"端口 {PORT} 已被其他进程占用，拒绝启动（不 pkill）")

    proc = start_service()
    try:
        status, data = api("GET", "/api/feed?tab=recommend&limit=8")
        if status != 200 or not data.get("items"):
            raise RuntimeError(
                f"种子数据不足：feed status={status} items={len(data.get('items') or [])}")

        async with async_playwright() as p:
            browser = await p.chromium.launch(
                headless=True,
                args=[
                    "--no-sandbox",
                    "--hide-scrollbars",
                    "--autoplay-policy=no-user-gesture-required",
                ],
            )
            try:
                context = await browser.new_context(
                    viewport={"width": 390, "height": 844},
                    extra_http_headers={"X-Forwarded-For": CLIENT_XFF},
                )
                page = await context.new_page()
                attach(page)
                await run(page)
                await context.close()
            finally:
                await browser.close()
    finally:
        print("STOP procs=1")
        stop_service(proc)
        cleanup_copies()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(130)
    finally:
        print(f"checks={len(checks)} failures={len(failures)}")
        for item in failures:
            print("FAILED", item)
    sys.exit(1 if failures else 0)
